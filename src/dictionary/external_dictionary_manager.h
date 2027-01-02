// Copyright 2026 Mozkey contributors.
#ifndef MOZC_DICTIONARY_EXTERNAL_DICTIONARY_MANAGER_H_
#define MOZC_DICTIONARY_EXTERNAL_DICTIONARY_MANAGER_H_

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "dictionary/local_lexicon_file.h"

namespace mozc::dictionary {

// An immutable overlay on top of normal conversion. Prefix matching is
// opt-in per source; neither lookup performs filesystem access.
class ExternalDictionaryManager final {
 public:
  struct SourceSpec {
    std::string path;
    bool allow_prefix = false;
    std::string charset = "utf8";
    bool operator==(const SourceSpec&) const = default;
  };

  // Diagnostic data only. No paths, candidate text or filesystem messages.
  enum class Problem { kNone, kFile, kChanged, kEncoding, kFormat, kLimit };
  struct SourceReport {
    Problem problem = Problem::kNone;
    size_t line = 0;
    std::string charset;
    size_t count = 0;
    bool loaded = false;
  };
  // Never pair an older report with a reordered or reconfigured list.
  std::vector<SourceReport> GetSourceReports(
      const std::vector<SourceSpec>& expected) const;

  struct Snapshot {
    using Entries = std::unordered_map<std::string, std::vector<std::string>>;
    struct PrefixEntry {
      // The index and the finished, immutable table share a lifetime.
      std::reference_wrapper<const Entries::value_type> row;
      const std::string& key() const { return row.get().first; }
      const std::vector<std::string>& values() const { return row.get().second; }
      // Positions in values(), in prefix-enabled source order.
      std::vector<size_t> value_indices;
    };

    Snapshot() : Snapshot(std::make_shared<const Entries>()) {}
    explicit Snapshot(std::shared_ptr<const Entries> table)
        : table_(std::move(table)) {}
    const Entries& entries() const { return *table_; }

   private:
    friend class ExternalDictionaryManager;
    // A single dictionary needs only one exact table, regardless of whether
    // a particular published view authorizes completion.
    const std::shared_ptr<const Entries> table_;

   public:
    size_t entry_count = 0;
    // Sorted by UTF-8 byte order. Only admitted pairs from prefix-enabled
    // sources are indexed; values are not copied into a second dictionary.
    std::vector<PrefixEntry> prefix_entries;

    // Strict prefix only, at least three Unicode code points per key.
    // Primary key first, then an optional distinct secondary key. Excludes
    // exact matches of either key. Both keys share the ten-result and
    // 256-inspected-value-reference limits.
    std::vector<std::string> LookupPrefix(
        absl::string_view key, absl::string_view secondary_key = {}) const;
  };

  enum class State { kDisabled, kLoading, kReady, kError };
  struct Status {
    State state = State::kDisabled;
    // Preserved for consumers of the original single-path API.
    std::string path;
    std::string error;
    uint64_t revision = 0;
    size_t entry_count = 0;
    bool serving_stale_data = false;
  };

  explicit ExternalDictionaryManager(
      std::chrono::milliseconds poll_interval = std::chrono::seconds(3),
      bool start_worker = true);
  ExternalDictionaryManager(const ExternalDictionaryManager&) = delete;
  ExternalDictionaryManager& operator=(const ExternalDictionaryManager&) = delete;
  ~ExternalDictionaryManager();

  // Backward-compatible entry point for existing callers and tests.
  void SetPath(std::string path);
  // Ordering is intentional: earlier files' values precede later files'.
  // Duplicate paths are ignored; an empty list disables the overlay.
  void SetPaths(std::vector<std::string> paths);
  void SetSources(std::vector<SourceSpec> sources);
  std::shared_ptr<const Snapshot> GetSnapshot() const;
  std::vector<std::string> LookupExact(absl::string_view key) const;
  Status GetStatus() const;
  absl::Status PollOnceForTesting();
  void Stop();

 private:
  struct Source : SourceSpec {
    SourceReport report;
    std::shared_ptr<const Snapshot> good;
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
    std::optional<LocalLexiconFile::Stamp> stamp;
#else
    std::optional<uint64_t> stamp;
#endif
    std::chrono::steady_clock::time_point full_read_at{};
    bool has_full_read = false;
    std::shared_ptr<const std::string> last_contents;
    std::string error;
  };

  void WorkerLoop();
  absl::Status PollOnce(bool force_read);
  std::shared_ptr<const Snapshot> MergeExactLocked() const;
  void RebuildSnapshotLocked();
  void PublishLocked(std::shared_ptr<const Snapshot> next);
  void ReclaimRetiredSnapshotsLocked();
  void RefreshStatusLocked();
  static absl::StatusOr<std::shared_ptr<const Snapshot>> ParseTsv(
      absl::string_view contents, size_t* bad_line);

  const std::chrono::milliseconds poll_interval_;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::mutex poll_mu_;
  std::thread worker_;
  bool stopped_ = false;
  uint64_t generation_ = 0;
  std::vector<Source> sources_;
  Status status_;
  // Lock order: mu_ (writer state) before snapshot_mu_ (publication).
  // Readers take only snapshot_mu_; no rebuilding or destruction under it.
  mutable std::mutex snapshot_mu_;
  std::shared_ptr<const Snapshot> snapshot_;
  // Protected by mu_. Retain displaced snapshots until no reader owns them.
  // Only the manager obtains new strong references to a published snapshot;
  // retired snapshots cannot be acquired via GetSnapshot().
  std::vector<std::shared_ptr<const Snapshot>> retired_snapshots_;
};

}  // namespace mozc::dictionary
#endif  // MOZC_DICTIONARY_EXTERNAL_DICTIONARY_MANAGER_H_
