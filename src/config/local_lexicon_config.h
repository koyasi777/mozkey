// Copyright 2026 Mozkey contributors.
#ifndef MOZC_CONFIG_LOCAL_LEXICON_CONFIG_H_
#define MOZC_CONFIG_LOCAL_LEXICON_CONFIG_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "config/local_lexicon_id.h"
#include "protocol/config.pb.h"

namespace mozc::config {

// An ID can occur only once, across both lists. Disabled sources are never
// sent to the file reader. The old active list retains its Phase 4 meaning.
inline bool ValidLocalLexicons(const Config& cfg) {
  if (cfg.local_lexicon_ids_size() > kMaxLocalLexicons ||
      cfg.disabled_local_lexicon_ids_size() >
          kMaxLocalLexicons - cfg.local_lexicon_ids_size()) return false;
  std::array<std::string_view, kMaxLocalLexicons> seen;
  size_t count = 0;
  for (const auto* list : {&cfg.local_lexicon_ids(),
                           &cfg.disabled_local_lexicon_ids()}) {
    for (const auto& id : *list) {
      const auto end = seen.begin() + count;
      if (!ValidLocalLexiconId(id) ||
          std::find(seen.begin(), end, id) != end) return false;
      seen[count++] = id;
    }
  }
  if (cfg.local_lexicon_defaults_size() > kMaxLocalLexicons) return false;
  for (const auto& rule : cfg.local_lexicon_defaults()) {
    const auto end = seen.begin() + count;
    auto it = std::find(seen.begin(), end, rule.id());
    if (it == end || rule.id().empty() || !ValidLexiconMode(rule.mode()))
      return false;
    if (rule.file_path().empty()) {
      if (!rule.text_format().empty() || !rule.charset().empty()) return false;
    } else if (rule.file_path().size() > 4096 ||
               rule.file_path().find('\0') != std::string_view::npos ||
               !KnownDictionaryFormat(rule.text_format()) ||
               !KnownDictionaryCharset(rule.charset())) {
      return false;
    }
    if (rule.display_name().size() > 512) return false;
    if (!rule.missing_pos().empty() &&
        (rule.text_format() != "mozc" || rule.missing_pos().size() > 64))
      return false;
    *it = {};  // Reject duplicate overrides, including across enable/disable.
  }
  return true;
}

inline const Config::LocalLexiconDefault* LexiconRule(
    const Config& cfg, std::string_view id) {
  for (const auto& rule : cfg.local_lexicon_defaults())
    if (rule.id() == id) return &rule;
  return nullptr;
}

inline std::string_view LexiconMode(const Config& cfg, std::string_view id) {
  for (const auto& rule : cfg.local_lexicon_defaults()) {
    if (rule.id() == id) return rule.mode();
  }
  return "normal";
}

// Change one registration by stable ID. A disabled source retains its
// decoder, row defaults and display name. Never mutate unrelated settings.
enum class LexiconChange { kEnable, kDisable, kUnlink, kDefault };
inline bool ChangeLexicon(Config* cfg, const std::string& id,
                          LexiconChange change, std::string_view mode = {}) {
  if (!ValidLocalLexicons(*cfg)) return false;
  auto* active = cfg->mutable_local_lexicon_ids();
  auto* inactive = cfg->mutable_disabled_local_lexicon_ids();
  auto* from = std::find(active->begin(), active->end(), id) != active->end()
                   ? active : inactive;
  auto it = std::find(from->begin(), from->end(), id);
  if (it == from->end()) return false;
  auto* rules = cfg->mutable_local_lexicon_defaults();
  auto rule = std::find_if(rules->begin(), rules->end(),
                           [&](const auto& r) { return r.id() == id; });
  if (change == LexiconChange::kDefault) {
    if (!ValidLexiconMode(mode)) return false;
    if (rule == rules->end()) {
      auto* added = rules->Add();
      added->set_id(id);
      added->set_mode(std::string(mode));
    } else {
      rule->set_mode(std::string(mode));
    }
  } else if (change == LexiconChange::kUnlink) {
    if (rule != rules->end()) rules->erase(rule);
    from->erase(it);
  } else {
    auto* to = change == LexiconChange::kEnable ? active : inactive;
    if (to == from) return false;
    *to->Add() = id;
    from->erase(it);
  }
  return true;
}

inline bool RegisterLinkedLexicon(Config* cfg, Config::LocalLexiconDefault rule) {
  if (rule.file_path().empty() || !ValidLocalLexicons(*cfg)) return false;
  cfg->add_local_lexicon_ids(rule.id());
  *cfg->add_local_lexicon_defaults() = std::move(rule);
  if (ValidLocalLexicons(*cfg)) return true;
  cfg->mutable_local_lexicon_defaults()->RemoveLast();
  cfg->mutable_local_lexicon_ids()->RemoveLast();
  return false;
}

inline bool LocalLexiconsPaused(const Config& cfg) {
  return cfg.incognito_mode() || cfg.presentation_mode();
}

inline void CopyLocalLexicons(const Config& src, Config* dst) {
  dst->mutable_local_lexicon_defaults()->CopyFrom(src.local_lexicon_defaults());
  dst->mutable_local_lexicon_ids()->CopyFrom(src.local_lexicon_ids());
  dst->mutable_disabled_local_lexicon_ids()->CopyFrom(
      src.disabled_local_lexicon_ids());
}

// Reset switches off participation while retaining the catalog. Do not
// silently truncate or repair a pre-existing malformed registration.
inline void ResetLocalLexicons(const Config& src, Config* dst) {
  CopyLocalLexicons(src, dst);
  if (!ValidLocalLexicons(src)) return;
  for (const auto& id : src.local_lexicon_ids()) {
    dst->add_disabled_local_lexicon_ids(id);
  }
  dst->clear_local_lexicon_ids();
}
}  // namespace mozc::config
#endif  // MOZC_CONFIG_LOCAL_LEXICON_CONFIG_H_
