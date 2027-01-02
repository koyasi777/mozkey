// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "rewriter/usage_rewriter.h"

#include "absl/types/span.h"

#ifndef NO_USAGE_REWRITER
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "absl/log/check.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/bits.h"
#include "base/container/serialized_string_array.h"
#include "base/util.h"
#include "base/vlog.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/pos_matcher.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"

namespace mozc {

using ::mozc::dictionary::DictionaryInterface;

UsageRewriter::UsageRewriter(absl::string_view base_conjugation_suffix_data,
                             absl::string_view conjugation_suffix_data,
                             absl::string_view conjugation_index_data,
                             absl::string_view usage_items_data,
                             absl::string_view string_array_data,
                             const dictionary::DictionaryInterface& dictionary,
                             dictionary::PosMatcher pos_matcher)
    : dictionary_(dictionary),
      pos_matcher_(std::move(pos_matcher)),
      base_conjugation_suffix_data_(base_conjugation_suffix_data) {
  if (SerializedStringArray::VerifyData(string_array_data)) {
    string_array_.Set(string_array_data);
  } else {
    // \0\0\0\0 is the header value of the data size.
    string_array_.Set({"\0\0\0\0", 4});
  }

  absl::Span<const UsageDictItem> tokens =
      MakeAlignedConstSpan<UsageDictItem>(usage_items_data);
  const size_t num_conj_indices =
      conjugation_index_data.size() / sizeof(uint32_t);
  const size_t num_conj_suffix =
      conjugation_suffix_data.size() / (2 * sizeof(uint32_t));

  for (const UsageDictItem& token : tokens) {
    if (static_cast<uint64_t>(token.conjugation_id) + 1 >= num_conj_indices) {
      continue;
    }
    const size_t conj_index_offset =
        static_cast<size_t>(token.conjugation_id) * sizeof(uint32_t);
    const uint32_t suffix_begin = LoadUnaligned<uint32_t>(
        conjugation_index_data.data() + conj_index_offset);
    const uint32_t suffix_end = LoadUnaligned<uint32_t>(
        conjugation_index_data.data() + conj_index_offset + sizeof(uint32_t));
    if (suffix_begin > suffix_end || suffix_end > num_conj_suffix) {
      continue;
    }
    const absl::string_view key = string_array_[token.key_index];
    const absl::string_view value = string_array_[token.value_index];
    for (size_t i = suffix_begin; i < suffix_end; ++i) {
      const size_t suffix_offset = 2 * i * sizeof(uint32_t);
      const uint32_t value_suffix_idx = LoadUnaligned<uint32_t>(
          conjugation_suffix_data.data() + suffix_offset);
      const uint32_t key_suffix_idx = LoadUnaligned<uint32_t>(
          conjugation_suffix_data.data() + suffix_offset + sizeof(uint32_t));
      const absl::string_view key_suffix = string_array_[key_suffix_idx];
      const absl::string_view value_suffix = string_array_[value_suffix_idx];
      Surface& surface = surfaces_[absl::StrCat(value, value_suffix)];
      if (!surface.fallback) ++num_entries_;
      surface.fallback = &token;
      if (key.empty() && key_suffix.empty()) continue;
      std::string reading = absl::StrCat(key, key_suffix);
      auto& entries = surface.readings;
      const auto it = std::find_if(entries.begin(), entries.end(),
                                   [&](const auto& e) {
                                     return e.first == reading;
                                   });
      // The last record wins for both keys. Preserve the number of
      // distinct keys used as the starting ID for user comments.
      if (it == entries.end()) {
        entries.emplace_back(std::move(reading), &token);
        ++num_entries_;
      } else {
        it->second = &token;
      }
    }
  }
}

// static
// "合いました" => "合い"
std::string UsageRewriter::GetKanjiPrefixAndOneHiragana(
    const absl::string_view word) {
  // TODO(hidehiko): Refactor more based on ConstChar32Iterator.
  std::string result;
  int pos = 0;
  bool has_kanji = false;
  bool has_hiragana = false;
  for (ConstChar32Iterator iter(word); !iter.Done(); iter.Next()) {
    const char32_t codepoint = iter.Get();
    const Util::ScriptType s = Util::GetScriptType(codepoint);
    if (pos == 0 && s != Util::KANJI) {
      return "";
    } else if (pos >= 0 && pos <= 1 && s == Util::KANJI) {
      // length of kanji <= 2.
      has_kanji = true;
      ++pos;
      Util::CodepointToUtf8Append(codepoint, &result);
      continue;
    } else if (pos > 0 && s == Util::HIRAGANA) {
      has_hiragana = true;
      Util::CodepointToUtf8Append(codepoint, &result);
      break;
    } else {
      return "";
    }
  }

  if (has_hiragana && has_kanji) {
    return result;
  }

  return "";
}

const UsageRewriter::UsageDictItem*
UsageRewriter::LookupUnmatchedUsageHeuristically(
    const converter::Candidate& candidate) const {
  // We check Unknown POS ("名詞,サ変接続") as well, since
  // target verbs/adjectives may be in web dictionary.
  if (!pos_matcher_.IsContentWordWithConjugation(candidate.lid) &&
      !pos_matcher_.IsUnknown(candidate.lid)) {
    return nullptr;
  }

  const std::string value =
      GetKanjiPrefixAndOneHiragana(candidate.content_value);
  if (value.empty()) {
    return nullptr;
  }

  const UsageDictItem* token = Find("", value);
  if (token && candidate.content_key.starts_with(string_array_[token->key_index])) {
    return token;
  }
  return nullptr;
}

const UsageRewriter::UsageDictItem* UsageRewriter::Find(
    absl::string_view key, absl::string_view value) const {
  const auto it = surfaces_.find(value);
  if (it == surfaces_.end()) return nullptr;
  if (key.empty()) return it->second.fallback;
  for (const auto& [reading, token] : it->second.readings) {
    if (reading == key) return token;
  }
  return nullptr;
}

const UsageRewriter::UsageDictItem* UsageRewriter::LookupUsage(
    const converter::Candidate& candidate) const {
  if (const auto* token = Find(candidate.content_key, candidate.content_value)) {
    return token;
  }
  return LookupUnmatchedUsageHeuristically(candidate);
}

bool UsageRewriter::Rewrite(const ConversionRequest& request,
                            Segments* segments) const {
  MOZC_VLOG(2) << segments->DebugString();

  const config::Config& config = request.config();
  // Default value of use_local_usage_dictionary() is true.
  // So if information_list_config() is not available in the config,
  // we don't need to return false here.
  if (config.has_information_list_config() &&
      !config.information_list_config().use_local_usage_dictionary()) {
    return false;
  }

  bool modified = false;
  // UsageIDs for embedded usage dictionary are generated in advance by
  // gen_usage_rewriter_dictionary_main.cc (which are just sequential numbers).
  // However, since user dictionary comments don't have such IDs, dynamically
  // generate them so that they don't conflict with those of the embedded usage
  // dictionary.  Since just the uniqueness in one Segments is sufficient, for
  // usage from the user dictionary, we simply assign sequential numbers larger
  // than the maximum ID of the embedded usage dictionary.
  int32_t usage_id_for_user_comment = num_entries_;
  std::string comment;  // LookupComment rarely returns true.
  for (size_t i = 0; i < segments->conversion_segments_size(); ++i) {
    Segment* segment = segments->mutable_conversion_segment(i);
    DCHECK(segment);
    for (size_t j = 0; j < segment->candidates_size(); ++j) {
      ++usage_id_for_user_comment;

      // First, search the user dictionary for comment.
      if (dictionary_.LookupComment(segment->candidate(j).content_key,
                                    segment->candidate(j).content_value,
                                    request.options(), &comment)) {
        converter::Candidate* candidate = segment->mutable_candidate(j);
        candidate->usage_id = usage_id_for_user_comment;
        candidate->usage_title = segment->candidate(j).content_value;
        candidate->usage_description = std::move(comment);
        comment.clear();
        modified = true;
        continue;
      }

      // If comment isn't in the user dictionary, search the system usage
      // dictionary.
      if (const UsageDictItem* token = LookupUsage(segment->candidate(j));
          token) {
        converter::Candidate* candidate = segment->mutable_candidate(j);
        DCHECK(candidate);
        candidate->usage_id = token->usage_id;

        absl::string_view value_suffix;
        const uint64_t base_suffix_offset =
            uint64_t{2} * token->conjugation_id * sizeof(uint32_t);
        if (base_suffix_offset + sizeof(uint32_t) <=
            base_conjugation_suffix_data_.size()) {
          const uint32_t suffix_idx = LoadUnaligned<uint32_t>(
              base_conjugation_suffix_data_.data() + base_suffix_offset);
          value_suffix = string_array_[suffix_idx];
        }
        candidate->usage_title.assign(string_array_[token->value_index].data(),
                                      string_array_[token->value_index].size());
        candidate->usage_title.append(value_suffix.data(), value_suffix.size());

        candidate->usage_description.assign(
            string_array_[token->meaning_index].data(),
            string_array_[token->meaning_index].size());

        MOZC_VLOG(2) << i << ":" << j << ":" << candidate->content_key << ":"
                     << candidate->content_value << ":"
                     << string_array_[token->key_index] << ":"
                     << string_array_[token->value_index] << ":"
                     << token->conjugation_id << ":"
                     << string_array_[token->meaning_index];
        modified = true;
      }
    }
  }
  return modified;
}

}  // namespace mozc

#endif  // NO_USAGE_REWRITER
