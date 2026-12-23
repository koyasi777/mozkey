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

#include "dictionary/dictionary_impl.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <tuple>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/log/check.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/util.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/ordinary_lexicon.h"
#include "dictionary/pos_matcher.h"
#include "protocol/config.pb.h"
#include "request/options.h"

namespace mozc {
namespace dictionary {

DictionaryImpl::DictionaryImpl(
    std::unique_ptr<const DictionaryInterface> system_dictionary,
    std::unique_ptr<const DictionaryInterface> value_dictionary,
    const UserDictionaryInterface& user_dictionary,
    const PosMatcher& pos_matcher)
    : pos_matcher_(pos_matcher),
      system_dictionary_(std::move(system_dictionary)),
      value_dictionary_(std::move(value_dictionary)),
      user_dictionary_(user_dictionary) {
  CHECK(system_dictionary_.get());
  CHECK(value_dictionary_.get());
  dics_.push_back(system_dictionary_.get());
  dics_.push_back(value_dictionary_.get());
  dics_.push_back(&user_dictionary_);
}

DictionaryImpl::~DictionaryImpl() { dics_.clear(); }

bool DictionaryImpl::HasKey(absl::string_view key) const {
  return absl::c_any_of(dics_, [&key](const DictionaryInterface* dic) {
    return dic->HasKey(key);
  });
}

bool DictionaryImpl::HasValue(absl::string_view value) const {
  return absl::c_any_of(dics_, [&value](const DictionaryInterface* dic) {
    return dic->HasValue(value);
  });
}

namespace {

constexpr size_t kMaxCostEntriesPerSource = 256;

// Only collects raw exact-match dictionary tokens.  A per-source limit avoids
// allowing a large system-dictionary result to hide user-dictionary entries.
class ExactCostEntryCollector final : public DictionaryInterface::Callback {
 public:
  using Source = DictionaryImpl::CostEntry::Source;

  ExactCostEntryCollector(absl::string_view reading, Source source,
                          size_t limit,
                          DictionaryImpl::CostLookupResult* result)
      : reading_(reading),
        source_(source),
        limit_(limit),
        result_(result),
        start_size_(result->entries.size()) {}

  ResultType OnToken(absl::string_view /*key*/,
                     absl::string_view /*actual_key*/,
                     Token token) override {
    // Do not expose kana-expanded or other non-exact dictionary keys.
    if (token.key != reading_) {
      return TRAVERSE_CONTINUE;
    }
    if (result_->entries.size() - start_size_ >= limit_) {
      truncated_ = true;
      return TRAVERSE_DONE;
    }
    result_->entries.push_back({source_, std::move(token)});
    return TRAVERSE_CONTINUE;
  }

  bool truncated() const { return truncated_; }

 private:
  const absl::string_view reading_;
  const Source source_;
  const size_t limit_;
  DictionaryImpl::CostLookupResult* const result_;
  const size_t start_size_;
  bool truncated_ = false;
};

class CallbackWithFilter : public DictionaryInterface::Callback {
 public:
  CallbackWithFilter(const ConversionOptions& options,
                     const PosMatcher& pos_matcher,
                     const UserDictionaryInterface& user_dictionary,
                     DictionaryInterface::Callback* callback)
      : options_(options),
        pos_matcher_(pos_matcher),
        user_dictionary_(user_dictionary),
        has_suppressed_entries_(user_dictionary_.HasSuppressedEntries()),
        callback_(callback) {}

  ResultType OnKey(absl::string_view key) override {
    return callback_->OnKey(key);
  }

  ResultType OnActualKey(absl::string_view key, absl::string_view actual_key,
                         int num_expanded) override {
    return callback_->OnActualKey(key, actual_key, num_expanded);
  }

  ResultType OnToken(absl::string_view key, absl::string_view actual_key,
                     Token token) override {
    if (!(token.attributes & Token::USER_DICTIONARY)) {
      if (!options_.use_spelling_correction &&
          (token.attributes & Token::SPELLING_CORRECTION)) {
        return TRAVERSE_CONTINUE;
      }
      if (!options_.use_zip_code_conversion &&
          pos_matcher_.IsZipcode(token.lid)) {
        return TRAVERSE_CONTINUE;
      }
      if (!options_.use_t13n_conversion &&
          Util::IsEnglishTransliteration(token.value)) {
        return TRAVERSE_CONTINUE;
      }
    }
    if (has_suppressed_entries_ &&
        user_dictionary_.IsSuppressedEntry(token.key, token.value)) {
      return TRAVERSE_CONTINUE;
    }
    return callback_->OnToken(key, actual_key, std::move(token));
  }

  bool IsKanaModifierInsensitiveConversion() const override {
    return options_.kana_modifier_insensitive_conversion;
  }

 private:
  const ConversionOptions& options_;
  const PosMatcher& pos_matcher_;
  const UserDictionaryInterface& user_dictionary_;
  // cache the result of HasSuppressedEntries, because calling
  // IsSuppressedEntry() has some latency because of mutex lock even when
  // the entry is empty.
  const bool has_suppressed_entries_ = false;
  DictionaryInterface::Callback* callback_ = nullptr;
};

// Postal codes are stored as XXX-XXXX in the system dictionary.  A lookup
// alias avoids duplicating all of the address entries for the XXXXXXX form.
// A seven-digit prefix may be followed by Japanese text or punctuation, but
// must not be part of a longer ASCII-alphanumeric identifier.
constexpr size_t kZipcodeDigits = 7;

bool IsAsciiDigit(char c) { return c >= '0' && c <= '9'; }

bool IsAsciiAlnum(char c) {
  return IsAsciiDigit(c) || (c >= 'A' && c <= 'Z') ||
         (c >= 'a' && c <= 'z');
}

bool HasSevenDigitZipcodePrefix(absl::string_view key) {
  if (key.size() < kZipcodeDigits ||
      (key.size() > kZipcodeDigits && IsAsciiAlnum(key[kZipcodeDigits]))) {
    return false;
  }
  return std::all_of(key.begin(), key.begin() + kZipcodeDigits, IsAsciiDigit);
}

// The dictionary lookup uses XXX-XXXX, but the callback must expose XXXXXXX.
// In particular, Token::key must describe the bytes consumed in the original
// lattice, not the length of the temporary lookup key.
class ZipcodeAliasCallback final : public DictionaryInterface::Callback {
 public:
  ZipcodeAliasCallback(absl::string_view original_key,
                       const PosMatcher& pos_matcher,
                       DictionaryInterface::Callback* callback)
      : original_key_(original_key),
        pos_matcher_(pos_matcher),
        callback_(callback) {
    DCHECK(callback_);
  }

  ResultType OnToken(absl::string_view /* key */,
                     absl::string_view /* actual_key */,
                     Token token) override {
    if (!pos_matcher_.IsZipcode(token.lid) ||
        !pos_matcher_.IsZipcode(token.rid)) {
      return TRAVERSE_CONTINUE;
    }

    // Delay the outer callback's OnKey/OnActualKey until we have a zipcode
    // token.  A matching key may also contain non-zipcode dictionary entries.
    if (!started_) {
      started_ = true;
      ResultType result = callback_->OnKey(original_key_);
      if (result != TRAVERSE_CONTINUE) {
        return result;
      }
      result = callback_->OnActualKey(original_key_, original_key_, 0);
      if (result != TRAVERSE_CONTINUE) {
        return result;
      }
    }

    token.key.assign(original_key_.data(), original_key_.size());
    return callback_->OnToken(original_key_, original_key_, std::move(token));
  }

 private:
  const absl::string_view original_key_;
  const PosMatcher& pos_matcher_;
  DictionaryInterface::Callback* callback_;
  bool started_ = false;
};

void LookupZipcodeAlias(const DictionaryInterface& dictionary,
                        absl::string_view key, const ConversionOptions& options,
                        const PosMatcher& pos_matcher,
                        DictionaryInterface::Callback* callback,
                        bool allow_trailing_text) {
  if (!options.use_zip_code_conversion ||
      !options.enable_hyphenless_zipcode_alias ||
      !HasSevenDigitZipcodePrefix(key) ||
      (!allow_trailing_text && key.size() != kZipcodeDigits)) {
    return;
  }

  const absl::string_view original_key = key.substr(0, kZipcodeDigits);
  std::string lookup_key;
  lookup_key.reserve(kZipcodeDigits + 1);
  lookup_key.append(original_key.data(), 3);
  lookup_key.push_back('-');
  lookup_key.append(original_key.data() + 3, 4);

  ZipcodeAliasCallback alias_callback(original_key, pos_matcher, callback);
  // LookupExact applies the normal POS and suppression filters.  Calling it
  // here is safe: the formatted key contains '-' and cannot create an alias.
  dictionary.LookupExact(lookup_key, options, &alias_callback);
}

}  // namespace

// Keep additional tokens behind the same suppression and POS checks as the
// existing dictionaries. No fallback to the unfiltered cost lookup.
void OrdinaryLexicon::LookupPredictive(
    absl::string_view input, const ConversionOptions& options,
    const PosMatcher& matcher, const UserDictionaryInterface& user,
    size_t budget, DictionaryInterface::Callback* callback,
    const OrdinaryLexicon* other) const {
  using Callback = DictionaryInterface::Callback;
  if (!budget || input.empty() || options.incognito_mode ||
      (options.request_type != RequestType::PREDICTION &&
       options.request_type != RequestType::SUGGESTION) ||
      options.used_in_predictor_realtime_conversion ||
      options.create_partial_candidates || options.use_already_typing_corrected_key)
    return;
  CallbackWithFilter filtered(options, matcher, user, callback);
  const auto first = [input](const auto& rows) {
    return std::lower_bound(rows.begin(), rows.end(), input,
        [](const Token& t, absl::string_view k) { return t.key < k; });
  };
  // Suggestion-only words must never enter the conversion lattice. Keep
  // their own sorted range, sharing the desktop decoder's bounded budget.
  if (options.request_type == RequestType::SUGGESTION) {
    for (auto it = first(suggestions_); it != suggestions_.end(); ++it) {
      // PredictiveLookupCallback rejects non-exact unknown user tokens.
      // Sorted keys make the first longer reading the end of this range.
      if (it->key != input) break;
      if (!budget) return;
      --budget;
      if (Suppresses(it->key, it->value)) continue;
      auto result = filtered.OnKey(it->key);
      if (result == Callback::TRAVERSE_CONTINUE)
        result = filtered.OnActualKey(it->key, it->key, 0);
      if (result == Callback::TRAVERSE_CONTINUE) {
        Token token = *it;
        token.lid = token.rid = matcher.GetUnknownId();
        result = filtered.OnToken(it->key, it->key, std::move(token));
      }
      if (result == Callback::TRAVERSE_DONE || result == Callback::TRAVERSE_CULL)
        return;
    }
  }
  const auto& right = other ? other->tokens_ : tokens_;
  auto a = first(tokens_);
  auto b = other ? first(right) : right.end();
  absl::string_view key;
  auto action = Callback::TRAVERSE_CONTINUE;
  while (budget-- && (a != tokens_.end() || b != right.end())) {
    const Token* row;
    if (b == right.end() || (a != tokens_.end() && Identity(*a) <= Identity(*b))) {
      if (b != right.end() && Identity(*a) == Identity(*b)) ++b;
      row = &*a++;
    } else {
      row = &*b++;
    }
    if (absl::string_view(row->key).substr(0, input.size()) != input) break;
    if (Suppresses(row->key, row->value)) continue;
    if (key != row->key) {
      key = row->key;
      action = filtered.OnKey(key);
      if (action == Callback::TRAVERSE_CONTINUE)
        action = filtered.OnActualKey(key, key, 0);
    }
    if (action == Callback::TRAVERSE_CONTINUE)
      action = filtered.OnToken(key, key, *row);
    if (action == Callback::TRAVERSE_DONE || action == Callback::TRAVERSE_CULL)
      break;
  }
}

void OrdinaryLexicon::LookupPrefix(
    absl::string_view input, const ConversionOptions& options,
    const PosMatcher& matcher, const UserDictionaryInterface& user,
    size_t budget, DictionaryInterface::Callback* callback,
    const OrdinaryLexicon* other) const {
  using Callback = DictionaryInterface::Callback;
  if (budget == 0 || input.empty() || options.incognito_mode ||
      options.request_type != RequestType::CONVERSION ||
      options.used_in_predictor_realtime_conversion ||
      options.composer_key_selection != CONVERSION_KEY) {
    return;
  }
  // Every match must share at least the shortest key's leading bytes.
  // A range miss needs no binary search, even with many distinct lengths.
  const auto possible = [input](const OrdinaryLexicon& src) {
    if (src.lengths_.empty() || input.size() < src.lengths_.front()) {
      return false;
    }
    const size_t n = src.lengths_.front();
    const auto head = input.substr(0, n);
    return head >= absl::string_view(src.tokens_.front().key).substr(0, n) &&
           head <= absl::string_view(src.tokens_.back().key).substr(0, n);
  };
  const bool search_first = possible(*this);
  const bool search_second = other && possible(*other);
  if (!search_first && !search_second) return;
  CallbackWithFilter filtered(options, matcher, user, callback);
  // Merge two sorted prefix streams under ONE callback and visit budget.
  // Equal key, surface, connection and cost consume one slot, irrespective
  // of source order. Homographs with distinct connections remain independent.
  const auto& b = other ? *other : *this;
  // Keep the normal traversal and callback order. Only under pressure,
  // reserve a bounded tail of the same visit budget for the longest hit.
  // Never visit unbounded suppressed homophones to fill the result.
  size_t reserve = std::min<size_t>(8, budget / 4);
  const auto longest = [&](const OrdinaryLexicon& src, size_t after) {
    auto it = std::upper_bound(src.lengths_.begin(), src.lengths_.end(),
                               input.size());
    while (it != src.lengths_.begin()) {
      const size_t n = *--it;
      if (n <= after) break;
      const auto prefix = input.substr(0, n);
      const auto found = std::lower_bound(
          src.tokens_.begin(), src.tokens_.end(), prefix,
          [](const Token& t, absl::string_view k) { return t.key < k; });
      if (found != src.tokens_.end() && found->key == prefix) return n;
    }
    return size_t{0};
  };
  size_t i = search_first ? 0 : lengths_.size();
  size_t j = search_second ? 0 : b.lengths_.size();
  while (i < lengths_.size() || j < b.lengths_.size()) {
    const size_t length = i == lengths_.size() ? b.lengths_[j] :
        j == b.lengths_.size() ? lengths_[i] :
                                std::min(lengths_[i], b.lengths_[j]);
    if (length > input.size()) break;
    const auto key = input.substr(0, length);
    const auto find = [&](const OrdinaryLexicon& source, size_t& cursor) {
      if (cursor == source.lengths_.size() ||
          source.lengths_[cursor] != length) return source.tokens_.end();
      ++cursor;
      return std::lower_bound(source.tokens_.begin(), source.tokens_.end(), key,
                              [](const Token& t, absl::string_view k) {
                                return t.key < k;
                              });
    };
    auto left = find(*this, i);
    auto right = find(b, j);
    const auto has_left = [&] { return left != tokens_.end() && left->key == key; };
    const auto has_right = [&] { return right != b.tokens_.end() && right->key == key; };
    if (!has_left() && !has_right()) continue;
    auto action = filtered.OnKey(key);
    if (action == Callback::TRAVERSE_CONTINUE) {
      action = filtered.OnActualKey(key, key, 0);
    }
    // A dense reading may exceed the visit budget. Charge its exact pin
    // against that same budget even if its spelling sorts after the cutoff.
    const Token* emitted = nullptr;
    if (action == Callback::TRAVERSE_CONTINUE && key == input &&
        has_left() && !pins_.empty()) {
      const auto value = Pinned(key);
      if (!value.empty()) {
        const auto found = std::lower_bound(left, tokens_.end(), value,
            [key](const Token& t, absl::string_view v) {
              return t.key == key && t.value < v;
            });
        if (found != tokens_.end() && found->key == key && found->value == value) {
          emitted = &*found;
          action = filtered.OnToken(key, key, *emitted);
          if (--budget == 0) return;
        }
      }
    }
    while (action == Callback::TRAVERSE_CONTINUE &&
           (has_left() || has_right())) {
      if (budget == reserve) {
        reserve = 0;
        size_t tail = longest(*this, length);
        if (other) tail = std::max(tail, longest(b, length));
        if (tail != 0) {
          while (i < lengths_.size() && lengths_[i] < tail) ++i;
          while (j < b.lengths_.size() && b.lengths_[j] < tail) ++j;
          break;
        }
      }
      const Token* next;
      if (!has_right() || (has_left() && SameKeyOrder(*left) <= SameKeyOrder(*right))) {
        if (has_right() && SameKeyOrder(*left) == SameKeyOrder(*right)) ++right;
        next = &*left++;
      } else {
        next = &*right++;
      }
      if (next == emitted) continue;
      if (!Suppresses(key, next->value))
        action = filtered.OnToken(key, key, *next);
      if (--budget == 0) return;
    }
    // Every longer matching prefix is in this key's subtree.
    if (action == Callback::TRAVERSE_DONE || action == Callback::TRAVERSE_CULL) {
      return;
    }
  }
}

DictionaryImpl::CostLookupResult DictionaryImpl::LookupExactCostEntries(
    absl::string_view reading, size_t max_entries_per_source) const {
  CostLookupResult result;
  if (reading.empty() || max_entries_per_source == 0) {
    return result;
  }
  const size_t limit =
      std::min(max_entries_per_source, kMaxCostEntriesPerSource);

  ExactCostEntryCollector system_collector(
      reading, CostEntry::Source::kSystem, limit, &result);
  system_dictionary_->LookupExact(reading, &system_collector);
  result.system_truncated = system_collector.truncated();

  ExactCostEntryCollector user_collector(
      reading, CostEntry::Source::kUser, limit, &result);
  user_dictionary_.LookupExact(reading, &user_collector);
  result.user_truncated = user_collector.truncated();
  return result;
}

void DictionaryImpl::LookupPredictive(absl::string_view key,
                                      const ConversionOptions& options,
                                      Callback* callback) const {
  CallbackWithFilter callback_with_filter(options, pos_matcher_,
                                          user_dictionary_, callback);
  for (const DictionaryInterface* dic :
       GetDictionaries(options.incognito_mode)) {
    dic->LookupPredictive(key, &callback_with_filter);
  }
  LookupZipcodeAlias(*this, key, options, pos_matcher_, callback,
                     /*allow_trailing_text=*/false);
}

void DictionaryImpl::LookupPrefix(absl::string_view key,
                                  const ConversionOptions& options,
                                  Callback* callback) const {
  CallbackWithFilter callback_with_filter(options, pos_matcher_,
                                          user_dictionary_, callback);
  for (const DictionaryInterface* dic :
       GetDictionaries(options.incognito_mode)) {
    dic->LookupPrefix(key, &callback_with_filter);
  }
  LookupZipcodeAlias(*this, key, options, pos_matcher_, callback,
                     /*allow_trailing_text=*/true);
}

void DictionaryImpl::LookupExact(absl::string_view key,
                                 const ConversionOptions& options,
                                 Callback* callback) const {
  CallbackWithFilter callback_with_filter(options, pos_matcher_,
                                          user_dictionary_, callback);
  for (const DictionaryInterface* dic :
       GetDictionaries(options.incognito_mode)) {
    dic->LookupExact(key, &callback_with_filter);
  }
  LookupZipcodeAlias(*this, key, options, pos_matcher_, callback,
                     /*allow_trailing_text=*/false);
}

void DictionaryImpl::LookupReverse(absl::string_view str,
                                   const ConversionOptions& options,
                                   Callback* callback) const {
  CallbackWithFilter callback_with_filter(options, pos_matcher_,
                                          user_dictionary_, callback);
  for (const DictionaryInterface* dic :
       GetDictionaries(options.incognito_mode)) {
    dic->LookupReverse(str, &callback_with_filter);
  }
}

bool DictionaryImpl::LookupComment(absl::string_view key,
                                   absl::string_view value,
                                   const ConversionOptions& options,
                                   std::string* comment) const {
  auto dics = GetDictionaries(options.incognito_mode);
  // Access dics in reverse order to prefer UserDictionary (if not in incognito)
  return std::any_of(dics.rbegin(), dics.rend(),
                     [&](const DictionaryInterface* dic) {
                       return dic->LookupComment(key, value, comment);
                     });
}

void DictionaryImpl::LookupPredictive(absl::string_view key,
                                      Callback* callback) const {
  for (const DictionaryInterface* dic : dics_) {
    dic->LookupPredictive(key, callback);
  }
}

void DictionaryImpl::LookupPrefix(absl::string_view key,
                                  Callback* callback) const {
  for (const DictionaryInterface* dic : dics_) {
    dic->LookupPrefix(key, callback);
  }
}

void DictionaryImpl::LookupExact(absl::string_view key,
                                 Callback* callback) const {
  for (const DictionaryInterface* dic : dics_) {
    dic->LookupExact(key, callback);
  }
}

void DictionaryImpl::LookupReverse(absl::string_view str,
                                   Callback* callback) const {
  for (const DictionaryInterface* dic : dics_) {
    dic->LookupReverse(str, callback);
  }
}

bool DictionaryImpl::LookupComment(absl::string_view key,
                                   absl::string_view value,
                                   std::string* comment) const {
  // Access dics_ in reverse order to prefer UserDictionary
  return std::any_of(dics_.rbegin(), dics_.rend(),
                     [&](const DictionaryInterface* dic) {
                       return dic->LookupComment(key, value, comment);
                     });
}

void DictionaryImpl::PopulateReverseLookupCache(absl::string_view str) const {
  for (const DictionaryInterface* dic : dics_) {
    dic->PopulateReverseLookupCache(str);
  }
}

void DictionaryImpl::ClearReverseLookupCache() const {
  for (const DictionaryInterface* dic : dics_) {
    dic->ClearReverseLookupCache();
  }
}

absl::Span<const DictionaryInterface* const> DictionaryImpl::GetDictionaries(
    bool incognito_mode) const {
  // Removes the last user dictionary when incognito_mode.
  DCHECK_EQ(dics_.back(), &user_dictionary_);
  const int size = (incognito_mode && !dics_.empty()) ? 1 : 0;
  return absl::MakeConstSpan(dics_).first(dics_.size() - size);
}

}  // namespace dictionary
}  // namespace mozc
