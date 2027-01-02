// Copyright 2026 Mozkey contributors.
#include "dictionary/external_dictionary_manager.h"

#if defined(__linux__)
#include <sys/stat.h>
#endif

#include <algorithm>
#include <chrono>
#include <ios>
#include <memory>
#include <numeric>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/file_stream.h"
#include "base/file_util.h"
#include "base/strings/unicode.h"
#include "dictionary/dictionary_encoding.h"

namespace mozc::dictionary {
namespace {
constexpr size_t kMaxSources = 32;
constexpr size_t kMaxFileBytes = kMaxCandidateBytes;
constexpr size_t kMaxEntries = 200000;
constexpr size_t kMaxValuesPerKey = 64;
constexpr size_t kMaxKeyBytes = 256;
constexpr size_t kMaxValueBytes = 1024;
constexpr size_t kMinPrefixCodePoints = 3;
constexpr size_t kMaxPrefixResults = 10;
constexpr size_t kMaxPrefixValueVisits = 256;
constexpr auto kFullReadInterval = std::chrono::seconds(30);

#if !defined(_WIN32) && !defined(__APPLE__) && \
    (!defined(__linux__) || defined(__ANDROID__) || defined(OS_CHROMEOS))
#if defined(__linux__)
// An atomic replacement can preserve both mtime and size. Match the
// POSIX stamp layout used in local_lexicon_file.cc in a single stat call.
absl::StatusOr<LocalLexiconFile::Stamp> CandidateStamp(const std::string& path) {
  struct stat info {};
  if (::stat(path.c_str(), &info) != 0) {
    return absl::UnavailableError("Cannot stat external TSV");
  }
  return LocalLexiconFile::Stamp{
      static_cast<uint64_t>(info.st_size), static_cast<uint64_t>(info.st_dev),
      static_cast<uint64_t>(info.st_ino),
      static_cast<uint64_t>(info.st_mtim.tv_sec),
      static_cast<uint64_t>(info.st_mtim.tv_nsec),
      static_cast<uint64_t>(info.st_ctim.tv_sec) * 1000000000ULL +
          static_cast<uint64_t>(info.st_ctim.tv_nsec)};
}
#else
auto CandidateStamp(const std::string& path) {
  return FileUtil::GetModificationTime(path);
}
#endif

// Bound the allocation on the same stream we read. A concurrent resize
// must not replace the previous good dictionary with a truncated prefix.
absl::StatusOr<std::string> ReadCandidateFile(const std::string& path) {
  InputFileStream in(path, std::ios::binary);
  in.seekg(0, std::ios::end);
  const std::streamoff length = in.tellg();
  if (!in || length < 0) return absl::UnavailableError("Cannot size external TSV");
  if (length > static_cast<std::streamoff>(kMaxFileBytes))
    return absl::ResourceExhaustedError("External TSV exceeds 16 MiB");
  in.seekg(0, std::ios::beg);
  std::string bytes(static_cast<size_t>(length), '\0');
  if (!in.read(bytes.data(), static_cast<std::streamsize>(length)) ||
      in.peek() != std::char_traits<char>::eof() || in.bad())
    return absl::AbortedError("External TSV changed during read");
  return bytes;
}

#endif

bool IsValidField(absl::string_view field, size_t maximum_bytes) {
  if (field.empty() || field.size() > maximum_bytes ||
      !strings::IsValidUtf8(field)) {
    return false;
  }
  for (unsigned char c : field) {
    if (c < 0x20 || c == 0x7f) return false;
  }
  return true;
}
}  // namespace

ExternalDictionaryManager::ExternalDictionaryManager(
    std::chrono::milliseconds poll_interval, bool start_worker)
    : poll_interval_(std::max(poll_interval, std::chrono::milliseconds(1))),
      snapshot_(std::make_shared<const Snapshot>()) {
  if (start_worker) worker_ = std::thread([this] { WorkerLoop(); });
}

ExternalDictionaryManager::~ExternalDictionaryManager() { Stop(); }

void ExternalDictionaryManager::SetPath(std::string path) {
  if (path.empty()) {
    SetPaths({});
  } else {
    SetPaths({std::move(path)});
  }
}

void ExternalDictionaryManager::SetPaths(std::vector<std::string> paths) {
  std::vector<SourceSpec> sources;
  sources.reserve(paths.size());
  for (std::string& path : paths) {
    sources.push_back({std::move(path), false});
  }
  SetSources(std::move(sources));
}

void ExternalDictionaryManager::SetSources(std::vector<SourceSpec> sources) {
  std::vector<SourceSpec> normalized;
  std::unordered_set<std::string> seen;
  for (SourceSpec& source : sources) {
    if (source.path.empty() || !seen.insert(source.path).second) continue;
    // Refuse excessive input rather than spawning arbitrary file reads from
    // damaged/malicious settings; the UI enforces the same 32-file limit.
    if (normalized.size() >= kMaxSources) break;
    normalized.push_back(std::move(source));
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (stopped_) return;
    bool unchanged = normalized.size() == sources_.size();
    if (unchanged) {
      for (size_t i = 0; i < normalized.size(); ++i) {
        if (sources_[i] != normalized[i]) {
          unchanged = false;
          break;
        }
      }
    }
    if (unchanged) return;
    ++generation_;
    // Preserve verified snapshots for sources that remain enabled. Removed
    // sources disappear immediately, including their previously stale values.
    std::vector<Source> next;
    next.reserve(normalized.size());
    for (const SourceSpec& spec : normalized) {
      auto it = std::find_if(sources_.begin(), sources_.end(),
                             [&spec](const Source& s) {
                               return s.path == spec.path && s.charset == spec.charset;
                             });
      if (it != sources_.end()) {
        next.push_back(std::move(*it));
      } else {
        Source source;
        source.path = spec.path;
        source.charset = spec.charset;
        next.push_back(std::move(source));
      }
      next.back().allow_prefix = spec.allow_prefix;
    }
    sources_ = std::move(next);
    RebuildSnapshotLocked();
    RefreshStatusLocked();
  }
  cv_.notify_all();
}

std::shared_ptr<const ExternalDictionaryManager::Snapshot>
ExternalDictionaryManager::GetSnapshot() const {
  std::lock_guard<std::mutex> lock(snapshot_mu_);
  return snapshot_;
}

std::vector<std::string> ExternalDictionaryManager::LookupExact(
    absl::string_view key) const {
  const auto snapshot = GetSnapshot();
  const auto it = snapshot->entries().find(std::string(key));
  return it == snapshot->entries().end() ? std::vector<std::string>() : it->second;
}

std::vector<std::string> ExternalDictionaryManager::Snapshot::LookupPrefix(
    absl::string_view key, absl::string_view secondary_key) const {
  if (prefix_entries.empty()) return {};
  std::vector<std::string> result;
  const auto& table = entries();
  const auto exact = table.find(std::string(key));
  const auto secondary_exact = table.find(std::string(secondary_key));
  size_t visits = 0;
  const auto contains_exact = [&](const std::string& value) {
    return (exact != table.end() &&
            std::find(exact->second.begin(), exact->second.end(), value) !=
                exact->second.end()) ||
           (secondary_exact != table.end() &&
            std::find(secondary_exact->second.begin(),
                      secondary_exact->second.end(), value) !=
                secondary_exact->second.end());
  };
  const auto append_prefix = [&](absl::string_view query) {
    if (visits == kMaxPrefixValueVisits || result.size() == kMaxPrefixResults ||
        !IsValidField(query, kMaxKeyBytes)) {
      return;
    }
    size_t code_points = 0;
    for (unsigned char c : query) {
      if ((c & 0xc0) != 0x80) ++code_points;
    }
    if (code_points < kMinPrefixCodePoints) return;
    auto it = std::lower_bound(
        prefix_entries.begin(), prefix_entries.end(), query,
        [](const PrefixEntry& entry, absl::string_view prefix) {
          return absl::string_view(entry.key()) < prefix;
        });
    for (; it != prefix_entries.end() &&
           absl::string_view(it->key()).starts_with(query); ++it) {
      if (absl::string_view(it->key()) == query) continue;
      const auto& values = it->values();
      for (size_t index : it->value_indices) {
        if (visits == kMaxPrefixValueVisits) return;
        ++visits;
        const std::string& value = values[index];
        if (contains_exact(value) ||
            std::find(result.begin(), result.end(), value) != result.end()) {
          continue;
        }
        result.push_back(value);
        if (result.size() == kMaxPrefixResults) return;
      }
    }
  };
  append_prefix(key);
  if (!secondary_key.empty() && secondary_key != key) {
    append_prefix(secondary_key);
  }
  return result;
}

ExternalDictionaryManager::Status ExternalDictionaryManager::GetStatus() const {
  std::lock_guard<std::mutex> lock(mu_);
  return status_;
}

std::vector<ExternalDictionaryManager::SourceReport>
ExternalDictionaryManager::GetSourceReports(
    const std::vector<SourceSpec>& expected) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (expected.size() != sources_.size()) return {};
  std::vector<SourceReport> results;
  results.reserve(sources_.size());
  for (size_t i = 0; i < sources_.size(); ++i) {
    if (sources_[i] != expected[i]) return {};
    results.push_back(sources_[i].report);
  }
  return results;
}

std::shared_ptr<const ExternalDictionaryManager::Snapshot>
ExternalDictionaryManager::MergeExactLocked() const {
  // ParseTsv has already checked each source. Keep the first nonempty
  // immutable table until a later source contributes a new, admissible pair.
  // This is also the complete answer when the first table fills the budget.
  std::shared_ptr<const Snapshot> first;
  std::shared_ptr<Snapshot::Entries> table;
  size_t count = 0;
  for (const Source& source : sources_) {
    if (!source.good || source.good->entry_count == 0) continue;
    if (!first) {
      first = source.good;
      count = first->entry_count;
      continue;
    }
    if (count == kMaxEntries) break;
    for (const auto& [key, values] : source.good->entries()) {
      if (count == kMaxEntries) break;
      if (!table) {
        const auto row = first->entries().find(key);
        if (row != first->entries().end()) {
          const auto& existing = row->second;
          if (existing.size() == kMaxValuesPerKey ||
              std::all_of(values.begin(), values.end(), [&](const auto& v) {
                return std::find(existing.begin(), existing.end(), v) !=
                       existing.end();
              })) {
            continue;
          }
        }
        table = std::make_shared<Snapshot::Entries>(first->entries());
      }
      auto& dest = (*table)[key];
      for (const std::string& value : values) {
        if (count == kMaxEntries || dest.size() == kMaxValuesPerKey) break;
        if (std::find(dest.begin(), dest.end(), value) == dest.end()) {
          dest.push_back(value);
          ++count;
        }
      }
    }
  }
  if (!table) return first ? first : std::make_shared<const Snapshot>();
  auto result = std::make_shared<Snapshot>(std::move(table));
  result->entry_count = count;
  return result;
}

void ExternalDictionaryManager::RebuildSnapshotLocked() {
  auto exact = MergeExactLocked();
  size_t prefix_sources = 0;
  size_t prefix_keys = 0;
  bool all_authorized = true;
  for (const Source& source : sources_) {
    if (!source.good || source.good->entry_count == 0) continue;
    if (!source.allow_prefix) {
      all_authorized = false;
      continue;
    }
    ++prefix_sources;
    prefix_keys += source.good->entries().size();
  }
  if (prefix_sources == 0) {
    PublishLocked(std::move(exact));
    return;
  }

  // Completion is a separate permission. Even after the exact budget is
  // exhausted, an opted-in file can authorize an already admitted pair.
  auto merged = std::make_shared<Snapshot>(exact->table_);
  merged->entry_count = exact->entry_count;
  auto& index = merged->prefix_entries;
  index.reserve(std::min(prefix_keys, exact->entries().size()));
  if (all_authorized) {
    // Every admitted value participates, in the same order as exact lookup.
    for (const auto& row : exact->entries()) {
      std::vector<size_t> indices(row.second.size());
      std::iota(indices.begin(), indices.end(), size_t{0});
      index.push_back({std::cref(row), std::move(indices)});
    }
  } else {
    // References remain valid for the lifetime of the immutable exact table.
    // A single prefix source already has unique keys and ordered values.
    using Row = Snapshot::Entries::value_type;
    std::unordered_map<const Row*, size_t> positions;
    for (const Source& source : sources_) {
      if (!source.allow_prefix || !source.good) continue;
      for (const auto& [key, values] : source.good->entries()) {
        const auto row = exact->entries().find(key);
        if (row == exact->entries().end()) continue;
        const auto& admitted = row->second;
        std::vector<size_t>* indices = nullptr;
        for (const std::string& value : values) {
          const auto it = std::find(admitted.begin(), admitted.end(), value);
          if (it == admitted.end()) continue;
          if (!indices) {
            size_t pos = index.size();
            if (prefix_sources > 1) {
              pos = positions.try_emplace(&*row, pos).first->second;
            }
            if (pos == index.size()) index.push_back({std::cref(*row), {}});
            indices = &index[pos].value_indices;
          }
          const size_t n = static_cast<size_t>(it - admitted.begin());
          if (std::find(indices->begin(), indices->end(), n) == indices->end()) {
            indices->push_back(n);
          }
        }
      }
    }
  }
  std::sort(index.begin(), index.end(),
            [](const Snapshot::PrefixEntry& a, const Snapshot::PrefixEntry& b) {
              return a.key() < b.key();
            });
  PublishLocked(std::move(merged));
}

void ExternalDictionaryManager::PublishLocked(
    std::shared_ptr<const Snapshot> next) {
  status_.entry_count = next->entry_count;
  // Re-enabling exact-only lookup may republish a source that is still
  // referenced by old readers. Retiring it twice would keep it alive forever.
  std::erase(retired_snapshots_, next);
  {
    // Publish only a completed snapshot. Never destroy a displaced snapshot
    // while holding the publication lock.
    std::lock_guard<std::mutex> lock(snapshot_mu_);
    if (snapshot_ == next) return;
    snapshot_.swap(next);
  }
  // Keep a writer-owned reference until all conversion readers have released
  // their copies. Reclaim on writer/worker paths, not on conversion paths.
  retired_snapshots_.push_back(std::move(next));
  ReclaimRetiredSnapshotsLocked();
}

void ExternalDictionaryManager::ReclaimRetiredSnapshotsLocked() {
  // No new reader can acquire a retired generation through GetSnapshot().
  // Existing readers hold strong references for the duration of their lookup.
  // A sole owner can therefore release the generation on this thread.
  retired_snapshots_.erase(
      std::remove_if(retired_snapshots_.begin(), retired_snapshots_.end(),
                     [](const std::shared_ptr<const Snapshot>& snapshot) {
                       return snapshot.use_count() == 1;
                     }),
      retired_snapshots_.end());
}

void ExternalDictionaryManager::RefreshStatusLocked() {
  status_.path = sources_.empty() ? "" : sources_.front().path;
  status_.error.clear();
  status_.serving_stale_data = false;
  status_.state = sources_.empty() ? State::kDisabled : State::kReady;
  for (const Source& source : sources_) {
    if (!source.error.empty()) {
      status_.state = State::kError;
      status_.serving_stale_data |= (source.good != nullptr);
      if (!status_.error.empty()) status_.error += "; ";
      status_.error += source.path + ": " + source.error;
    } else if (!source.good && status_.state != State::kError) {
      status_.state = State::kLoading;
    }
  }
}

absl::StatusOr<std::shared_ptr<const ExternalDictionaryManager::Snapshot>>
ExternalDictionaryManager::ParseTsv(absl::string_view contents, size_t* bad_line) {
  *bad_line = 0;
  if (contents.size() > kMaxFileBytes) {
    return absl::ResourceExhaustedError("External TSV exceeds 16 MiB");
  }
  if (contents.starts_with("\xef\xbb\xbf")) contents.remove_prefix(3);
  auto table = std::make_shared<Snapshot::Entries>();
  size_t count = 0;
  size_t line_number = 0;
  while (!contents.empty()) {
    *bad_line = ++line_number;
    const size_t end = contents.find('\n');
    absl::string_view line = contents.substr(
        0, end == absl::string_view::npos ? contents.size() : end);
    if (end == absl::string_view::npos) contents = {};
    else contents.remove_prefix(end + 1);
    if (line.ends_with("\r")) line.remove_suffix(1);
    if (line.empty() || line.starts_with("#")) continue;
    const size_t tab = line.find('\t');
    if (tab == absl::string_view::npos ||
        line.find('\t', tab + 1) != absl::string_view::npos) {
      return absl::InvalidArgumentError(
          absl::StrCat("Invalid TSV column count at line ", line_number));
    }
    const absl::string_view key = line.substr(0, tab);
    const absl::string_view value = line.substr(tab + 1);
    if (!IsValidField(key, kMaxKeyBytes) ||
        !IsValidField(value, kMaxValueBytes)) {
      return absl::InvalidArgumentError(
          absl::StrCat("Invalid TSV field at line ", line_number));
    }
    auto& values = (*table)[std::string(key)];
    if (std::find(values.begin(), values.end(), value) != values.end()) {
      continue;
    }
    if (values.size() == kMaxValuesPerKey) {
      return absl::ResourceExhaustedError(
          absl::StrCat("Too many values for key at line ", line_number));
    }
    if (count == kMaxEntries) {
      return absl::ResourceExhaustedError("Too many external TSV entries");
    }
    values.emplace_back(value);
    ++count;
  }
  *bad_line = 0;
  auto snapshot = std::make_shared<Snapshot>(std::move(table));
  snapshot->entry_count = count;
  return std::shared_ptr<const Snapshot>(std::move(snapshot));
}

absl::Status ExternalDictionaryManager::PollOnceForTesting() {
  return PollOnce(/*force_read=*/true);
}

absl::Status ExternalDictionaryManager::PollOnce(bool force_read) {
  std::lock_guard<std::mutex> probe_lock(poll_mu_);
  uint64_t generation;
  std::vector<Source> next;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (stopped_) return absl::FailedPreconditionError("Manager is stopped");
    ReclaimRetiredSnapshotsLocked();
    if (sources_.empty()) return absl::OkStatus();
    generation = generation_;
    next = sources_;
  }
  absl::Status first_error = absl::OkStatus();
  size_t updated_sources = 0;
  for (Source& source : next) {
    auto& diagnostic = source.report;
    diagnostic.line = 0;
#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS))
    const auto now = std::chrono::steady_clock::now();
    const bool reuse = !force_read && source.error.empty() && source.stamp &&
                       source.has_full_read && now - source.full_read_at < kFullReadInterval;
    // Recheck the same file contract as registration on every poll.
    // A replacement may have changed the type or ownership.
    auto file = ReadDictionaryFile(source.path, reuse ? &*source.stamp : nullptr,
                                   DictionaryFileUse::kCandidate);
    if (file.state == LocalLexiconFile::kUnchanged) continue;
    if (file.state != LocalLexiconFile::kRead) {
      absl::Status status = absl::UnavailableError("Local candidate file unavailable");
      diagnostic.problem = Problem::kFile;
      if (file.state == LocalLexiconFile::kTooLarge) {
        diagnostic.problem = Problem::kLimit;
        status = absl::ResourceExhaustedError("External TSV too large");
      } else if (file.state == LocalLexiconFile::kRetry) {
        diagnostic.problem = Problem::kChanged;
        status = absl::AbortedError("External TSV changed during read");
      }
      source.error = std::string(status.message());
      if (first_error.ok()) first_error = status;
      continue;
    }
    auto* contents = &file.bytes;
    const auto* after_stamp = &file.stamp;
#else
    const auto before_stamp = CandidateStamp(source.path);
    if (!before_stamp.ok()) {
      diagnostic.problem = Problem::kFile;
      source.error = std::string(before_stamp.status().message());
      if (first_error.ok()) first_error = before_stamp.status();
      continue;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!force_read && source.error.empty() && source.stamp.has_value() &&
        *source.stamp == *before_stamp && source.has_full_read &&
        now - source.full_read_at < kFullReadInterval) {
      continue;
    }
    auto contents = ReadCandidateFile(source.path);
    if (!contents.ok()) {
      diagnostic.problem = absl::IsResourceExhausted(contents.status()) ? Problem::kLimit
                         : absl::IsAborted(contents.status()) ? Problem::kChanged
                                                               : Problem::kFile;
      source.error = std::string(contents.status().message());
      if (first_error.ok()) first_error = contents.status();
      continue;
    }
    const auto after_stamp = CandidateStamp(source.path);
    if (!after_stamp.ok() || *after_stamp != *before_stamp) {
      diagnostic.problem = Problem::kChanged;
      const absl::Status err =
          absl::AbortedError("External TSV changed during read");
      source.error = std::string(err.message());
      if (first_error.ok()) first_error = err;
      continue;
    }
#endif
    // Periodic full-byte checks are cheap when the file hasn't changed.
    if (source.has_full_read && source.last_contents &&
        *source.last_contents == *contents) {
      source.stamp = *after_stamp;
      source.full_read_at = now;
      source.error.clear();
      diagnostic.problem = Problem::kNone;
      continue;
    }
    // Strict UTF-8 keeps the original zero-copy input path. Decode other
    // encodings only for new bytes, on this worker, outside either lock.
    std::string code = source.charset == "auto" ? "" : source.charset;
    std::string decoded;
    absl::string_view text = *contents;
    if (code != "utf8" || text.starts_with("\xff\xfe") || text.starts_with("\xfe\xff")) {
      if (source.charset.empty() || !DecodeDictionaryBytes(*contents, &code, &decoded)) {
        diagnostic.problem = Problem::kEncoding;
        source.error = "Invalid dictionary encoding";
        if (first_error.ok()) first_error = absl::InvalidArgumentError(source.error);
        continue;
      }
      text = decoded;
    }
    size_t line = 0;
    auto parsed = ParseTsv(text, &line);
    if (!parsed.ok()) {
      diagnostic.line = line;
      diagnostic.problem = absl::IsResourceExhausted(parsed.status()) ? Problem::kLimit
                          : !strings::IsValidUtf8(text) ? Problem::kEncoding
                                                       : Problem::kFormat;
      source.error = std::string(parsed.status().message());
      if (first_error.ok()) first_error = parsed.status();
      continue;
    }
    source.good = std::move(*parsed);
    diagnostic = {Problem::kNone, 0, std::move(code), source.good->entry_count, true};
    source.last_contents = std::make_shared<const std::string>(std::move(*contents));
    source.stamp = *after_stamp;
    source.full_read_at = now;
    source.has_full_read = true;
    source.error.clear();
    ++updated_sources;
  }
  // Publish the entire coherent batch in one commit. If the configuration
  // changed while files were read, discard all results from the old list.
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (stopped_ || generation != generation_) {
      return absl::CancelledError("External TSV sources changed");
    }
    sources_ = std::move(next);
    if (updated_sources != 0) {
      RebuildSnapshotLocked();
      status_.revision += updated_sources;
    }
    RefreshStatusLocked();
  }
  return first_error;
}

void ExternalDictionaryManager::WorkerLoop() {
  std::unique_lock<std::mutex> lock(mu_);
  while (!stopped_) {
    ReclaimRetiredSnapshotsLocked();
    if (sources_.empty()) {
      if (retired_snapshots_.empty()) {
        // A source can be enabled, loaded and disabled again before this
        // waiter reacquires mu_. Retired snapshots still require collection.
        cv_.wait(lock, [this] {
          return stopped_ || !sources_.empty() || !retired_snapshots_.empty();
        });
      } else {
        // Disabling the final source must not strand a retired generation.
        cv_.wait_for(lock, poll_interval_,
                     [this] { return stopped_ || !sources_.empty(); });
      }
      continue;
    }
    const uint64_t generation = generation_;
    lock.unlock();
    (void)PollOnce(/*force_read=*/false);
    lock.lock();
    cv_.wait_for(lock, poll_interval_,
                 [this, generation] { return stopped_ || generation_ != generation; });
  }
}

void ExternalDictionaryManager::Stop() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (stopped_) return;
    stopped_ = true;
    ++generation_;
  }
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
  std::lock_guard<std::mutex> lock(mu_);
  ReclaimRetiredSnapshotsLocked();
}
}  // namespace mozc::dictionary
