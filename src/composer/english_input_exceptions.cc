// User-defined, explicit exceptions to ordinary Roman input.
#include "composer/english_input_exceptions.h"

#include <algorithm>
#include <array>
#include <mutex>
#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

namespace mozc::composer {
namespace {
// Bound the cache even if old generations remain pinned by Undo. A live
// owning Index keeps its Config alive, so pointer reuse cannot give a false
// match. Eviction is harmless: borrowed/mutable requests retain linear lookup.
struct CachedIndex {
  const config::Config* identity = nullptr;
  std::weak_ptr<const EnglishInputExceptions::Index> index;
};
struct IndexCache {
  std::mutex mu;
  std::array<CachedIndex, 4> recent;
  size_t next = 0;
};
IndexCache& Cache() {
  static IndexCache cache;
  return cache;
}

std::shared_ptr<const EnglishInputExceptions::Index> Lookup(
    const config::Config& config) {
  auto& cache = Cache();
  std::lock_guard lock(cache.mu);
  for (auto& slot : cache.recent) {
    if (slot.identity == &config) {
      if (auto pinned = slot.index.lock()) return pinned;
    }
  }
  return nullptr;
}
}  // namespace

std::shared_ptr<const EnglishInputExceptions::Index>
EnglishInputExceptions::SharedIndex(
    const std::shared_ptr<const config::Config>& config) {
  // Internal-only snapshots have the same immutability contract. Avoid
  // paying for the cache entirely when no spelling rules can apply.
  if (!config->enable_english_input_exceptions() ||
      config->english_input_exceptions().empty()) {
    return std::make_shared<const Index>(config);
  }
  if (auto index = Lookup(*config)) return index;
  auto index = std::make_shared<const Index>(config);
  auto& cache = Cache();
  std::lock_guard lock(cache.mu);
  cache.recent[cache.next] = {config.get(), index};
  cache.next = (cache.next + 1) % cache.recent.size();
  return index;
}

bool EnglishInputExceptions::IsValidInput(absl::string_view input) {
  if (input.size() < 2 || input.size() > 64) return false;
  for (char ch : input) {
    if (ch < 'a' || ch > 'z') return false;
  }
  return true;
}

bool EnglishInputExceptions::IsValidPreferred(absl::string_view preferred) {
  if (preferred.empty() || preferred.size() > 128) return false;
  // The preferred surface may contain internal ASCII spaces (e.g. Visual
  // Studio), but must not start or end with one. Keep control characters,
  // including TSV delimiters and line breaks, and non-ASCII bytes invalid.
  if (preferred.front() == ' ' || preferred.back() == ' ') return false;
  for (unsigned char ch : preferred) {
    if (ch < 0x20 || ch > 0x7e) return false;
  }
  return true;
}

bool EnglishInputExceptions::IsValidEntry(const Entry& entry) {
  return IsValidInput(entry.input()) &&
         IsValidPreferred(entry.preferred()) &&
         (entry.behavior() == Entry::AUTO_ASCII ||
          entry.behavior() == Entry::CANDIDATE_ONLY);
}

const EnglishInputExceptions::Entry* EnglishInputExceptions::Find(
    const config::Config& config, absl::string_view raw) {
  if (!config.enable_english_input_exceptions() ||
      !IsValidInput(raw) || config.english_input_exceptions_size() > 4096) {
    return nullptr;
  }
  if (config.english_input_exceptions().empty()) return nullptr;
  // Only SharedIndex registers immutable snapshots. Mutable, borrowed and
  // evicted configurations always use the uncached lookup below.
  if (auto index = Lookup(config)) return index->Find(raw);
  const Entry* result = nullptr;
  for (const Entry& entry : config.english_input_exceptions()) {
    if (entry.input() != raw) continue;
    // A duplicate (even disabled) is ambiguous: do not take precedence.
    if (result != nullptr) return nullptr;
    result = &entry;
  }
  return result != nullptr && result->enabled() && IsValidEntry(*result)
             ? result : nullptr;
}

EnglishInputExceptions::Index::Index(const config::Config& config) {
  if (!config.enable_english_input_exceptions() ||
      config.english_input_exceptions_size() > 4096) {
    return;
  }
  entries_.reserve(config.english_input_exceptions_size());
  for (int i = 0; i < config.english_input_exceptions_size(); ++i) {
    const Entry& entry = config.english_input_exceptions(i);
    if (!EnglishInputExceptions::IsValidInput(entry.input())) continue;
    max_input_length_ = std::max(max_input_length_, entry.input().size());
    const auto [it, inserted] = entries_.emplace(
        entry.input(), IndexedEntry{&entry, static_cast<size_t>(i)});
    if (!inserted) {
      // Preserve the fail-closed rule even if a duplicate is disabled or
      // invalid, and even when the same input appears three or more times.
      it->second.entry = nullptr;
    }
  }
}

EnglishInputExceptions::Index::Index(
    std::shared_ptr<const config::Config> config)
    : Index(*config) {
  config_owner_ = std::move(config);
}

const EnglishInputExceptions::Entry* EnglishInputExceptions::Index::Find(
    absl::string_view raw) const {
  if (!EnglishInputExceptions::IsValidInput(raw)) return nullptr;
  const auto it = entries_.find(raw);
  if (it == entries_.end() || it->second.entry == nullptr ||
      !it->second.entry->enabled() ||
      !EnglishInputExceptions::IsValidEntry(*it->second.entry)) {
    return nullptr;
  }
  return it->second.entry;
}

std::vector<const EnglishInputExceptions::Entry*>
EnglishInputExceptions::Index::FindAutoAsciiSuffixes(
    absl::string_view raw) const {
  std::vector<const Entry*> matches;
  // Each valid trigger is at most 64 lowercase ASCII bytes. Stop as soon
  // as the trailing run ends, and never include an exact whole-input match.
  for (size_t length = 1;
       length < raw.size() && length <= max_input_length_; ++length) {
    const char c = raw[raw.size() - length];
    if (c < 'a' || c > 'z') break;
    if (length < 2) continue;
    const Entry* entry = Find(raw.substr(raw.size() - length));
    if (entry != nullptr && entry->behavior() == Entry::AUTO_ASCII) {
      matches.push_back(entry);
    }
  }
  std::sort(matches.begin(), matches.end(), [this](const Entry* a,
                                                  const Entry* b) {
    return entries_.find(a->input())->second.ordinal <
           entries_.find(b->input())->second.ordinal;
  });
  return matches;
}

}  // namespace mozc::composer
