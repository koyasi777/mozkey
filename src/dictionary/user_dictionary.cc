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

#include "dictionary/user_dictionary.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/hash/hash.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "base/file_util.h"
#include "base/hash.h"
#include "base/strings/assign.h"
#include "base/strings/japanese.h"
#include "base/strings/unicode.h"
#include "base/thread.h"
#include "base/vlog.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/pos_matcher.h"
#include "dictionary/ordinary_lexicon.h"
#include "dictionary/user_dictionary_importer.h"
#include "dictionary/user_dictionary_storage.h"
#include "dictionary/user_dictionary_util.h"
#include "dictionary/user_pos.h"
#include "protocol/config.pb.h"
#include "protocol/user_dictionary_storage.pb.h"

namespace mozc {
namespace dictionary {
namespace {

using user_dictionary::kHiddenCandidateDictionaryName;

struct OrderByKey {
  bool operator()(const UserPos::Token& token, absl::string_view key) const {
    return token.key < key;
  }

  bool operator()(absl::string_view key, const UserPos::Token& token) const {
    return key < token.key;
  }
};

struct OrderByKeyPrefix {
  bool operator()(const UserPos::Token& token, absl::string_view prefix) const {
    return absl::string_view(token.key).substr(0, prefix.size()) < prefix;
  }

  bool operator()(absl::string_view prefix, const UserPos::Token& token) const {
    return prefix < absl::string_view(token.key).substr(0, prefix.size());
  }
};

struct OrderByKeyThenById {
  bool operator()(const UserPos::Token& lhs, const UserPos::Token& rhs) const {
    const int comp = lhs.key.compare(rhs.key);
    return comp == 0 ? (lhs.id < rhs.id) : (comp < 0);
  }
};

class SuppressionDictionary {
 public:
  bool AddEntry(std::string key, std::string value) {
    if (key.empty() && value.empty()) {
      LOG(WARNING) << "Both key and value are empty";
      return false;
    }

    if (key.empty()) {
      values_only_.emplace(std::move(value));
    } else if (value.empty()) {
      keys_only_.emplace(std::move(key));
    } else {
      keys_values_.emplace(std::move(key), std::move(value));
    }

    return true;
  }

  bool IsEmpty() const {
    return keys_only_.empty() && values_only_.empty() && keys_values_.empty();
  }

  bool IsSuppressedEntry(const absl::string_view key,
                         const absl::string_view value) const {
    return !IsEmpty() &&
           (keys_values_.contains(std::make_pair(key, value)) ||
            keys_only_.contains(key) || values_only_.contains(value));
  }

 private:
  using KeyValue = std::pair<std::string, std::string>;
  using KeyValueView = std::pair<absl::string_view, absl::string_view>;
  struct KeyValueHash : public absl::Hash<KeyValueView> {
    using is_transparent = void;
  };
  struct KeyValueEq : public std::equal_to<KeyValueView> {
    using is_transparent = void;
  };

  absl::flat_hash_set<KeyValue, KeyValueHash, KeyValueEq> keys_values_;
  absl::flat_hash_set<std::string> keys_only_;
  absl::flat_hash_set<std::string> values_only_;
};
}  // namespace

class UserDictionary::TokensIndex {
 public:
  explicit TokensIndex(const UserPos& user_pos) : user_pos_(user_pos) {}

  ~TokensIndex() = default;

  bool empty() const { return user_pos_tokens_.empty(); }
  size_t size() const { return user_pos_tokens_.size(); }
  bool ContextEntriesSkipped() const { return context_skipped_; }
  std::shared_ptr<const OrdinaryLexicon> ContextLexicon() const {
    return context_;
  }

  std::vector<UserPos::Token>::const_iterator begin() const {
    return user_pos_tokens_.begin();
  }
  std::vector<UserPos::Token>::const_iterator end() const {
    return user_pos_tokens_.end();
  }

  void Load(const user_dictionary::UserDictionaryStorage& storage,
            std::atomic<bool>* canceled_signal) {
    DCHECK(canceled_signal);
    user_pos_tokens_.clear();
    std::vector<Token> contextual;
    // Only the normalized reading is owned. The protobuf remains immutable
    // throughout Load. Free this temporary set before building the index.
    using ContextEntry =
        std::tuple<std::string, absl::string_view, int, absl::string_view>;
    absl::flat_hash_set<ContextEntry> registrations;
    absl::flat_hash_set<uint64_t> seen;

    for (const UserDictionaryStorage::UserDictionary& dic :
         storage.dictionaries()) {
      if (dic.disabled() && dic.name() != kHiddenCandidateDictionaryName) continue;
      for (const UserDictionaryStorage::UserDictionaryEntry& entry :
           dic.entries()) {
        // The shared suppression list survives a disabled legacy container.
        // Its display name must never enable ordinary or preferred entries.
        if (dic.disabled() &&
            entry.pos() != user_dictionary::UserDictionary::SUPPRESSION_WORD)
          continue;
        if (canceled_signal->load()) {
          LOG(INFO) << "User dictionary loading is canceled";
          return;
        }

        if (!user_dictionary::ValidateEntry(entry).ok()) {
          context_skipped_ |= entry.contextual();
          continue;
        }

        std::string reading = user_dictionary::NormalizeReading(entry.key());

        // Keep the two policies independent even for the exact same spelling.
        // The ordinary index deduplicates full connection identities later.
        if (entry.contextual()) {
          // Skip equivalent registrations before charging the form limit.
          // Keep the first complete group in storage order, never a partial
          // conjugation. Different connections still compete independently.
          ContextEntry key{reading, entry.value(), entry.pos(), entry.locale()};
          if (registrations.contains(key)) continue;
          if (contextual.size() == OrdinaryLexicon::kMaxForms) {
            context_skipped_ = true;
            continue;
          }
          const auto forms = user_pos_.GetTokens(
              reading, entry.value(), entry.pos(), entry.locale());
          int cost = OrdinaryLexicon::kWordCost;
          if (entry.pos() == user_dictionary::UserDictionary::NO_POS)
            cost += OrdinaryLexicon::ShortReadingPenalty(reading);
          if (!OrdinaryLexicon::AppendForms(reading, entry.value(), forms, cost,
                                             &contextual)) {
            context_skipped_ = true;
          } else {
            registrations.insert(std::move(key));
          }
          continue;
        }

        DCHECK(user_dictionary::UserDictionary_PosType_IsValid(entry.pos()));
        static_assert(user_dictionary::UserDictionary_PosType_PosType_MAX <=
                      std::numeric_limits<char>::max());
        const char pos_type_as_char[] = {static_cast<char>(entry.pos())};
        const uint64_t fp = CityFingerprint(
            absl::StrCat(reading, "\t", entry.value(), "\t",
                         absl::string_view(pos_type_as_char, 1), entry.locale()));
        if (!seen.insert(fp).second) {
          MOZC_VLOG(1) << "Found dup item";
          continue;
        }

        if (entry.pos() == user_dictionary::UserDictionary::SUPPRESSION_WORD) {
          // "抑制単語"
          suppression_dictionary_.AddEntry(std::move(reading), entry.value());
        } else {
          const absl::string_view comment =
              absl::StripAsciiWhitespace(entry.comment());
          for (auto& token :
               user_pos_.GetTokens(reading, entry.value(), entry.pos(), entry.locale())) {
            strings::Assign(token.comment, comment);
            token.is_explicit_user_registration =
                token.key == reading && token.value == entry.value();
            user_pos_tokens_.push_back(std::move(token));
          }
        }
      }
    }
    registrations.clear();
    if (!contextual.empty()) {
      context_ = OrdinaryLexicon::FromForms(std::move(contextual));
    }
    user_pos_tokens_.shrink_to_fit();

    // Sort first by key and then by POS ID.
    std::sort(user_pos_tokens_.begin(), user_pos_tokens_.end(),
              OrderByKeyThenById());

    MOZC_VLOG(1) << user_pos_tokens_.size() << " user dic entries loaded";
  }

  bool IsSuppressedEntry(absl::string_view key, absl::string_view value) const {
    return suppression_dictionary_.IsSuppressedEntry(key, value);
  }

  bool HasSuppressedEntries() const {
    return !suppression_dictionary_.IsEmpty();
  }

 private:
  const UserPos& user_pos_;
  bool context_skipped_ = false;
  std::shared_ptr<const OrdinaryLexicon> context_;
  SuppressionDictionary suppression_dictionary_;
  std::vector<UserPos::Token> user_pos_tokens_;
};

class UserDictionary::UserDictionaryReloader {
 public:
  explicit UserDictionaryReloader(UserDictionary& dic) : dic_(dic) {}

  UserDictionaryReloader(const UserDictionaryReloader&) = delete;
  UserDictionaryReloader& operator=(const UserDictionaryReloader&) = delete;

  ~UserDictionaryReloader() { Wait(); }

  // When the user dictionary exists AND the modification time has been updated,
  // reloads the dictionary. Returns true when reloader thread is started or
  // scheduled to reload in the running thread.
  bool MaybeStartReload() {
    absl::StatusOr<FileTimeStamp> modification_time =
        FileUtil::GetModificationTime(dic_.GetFileName());
    if (!modification_time.ok()) {
      // If the file doesn't exist, return doing nothing.
      // Therefore if the file is deleted after first reload,
      // second reload does nothing so the content loaded by first reload
      // is kept as is.
      LOG(WARNING) << "Cannot get modification time of the user dictionary: "
                   << modification_time.status();
      return false;
    }

    if (modified_at_.exchange(*modification_time) == *modification_time) {
      return false;
    }
    if (state_.exchange(State::kRunningWithPending) == State::kIdle) {
      // Runs `ThreadMain()` in a background thread.
      reload_.Schedule([this] { ThreadMain(); });
    }
    return true;
  }

  void Wait() { reload_.Wait(); }

 private:
  enum class State {
    kIdle,
    kRunning,
    kRunningWithPending,
  };

  void ThreadMain() {
    while (!dic_.canceled_signal_.load()) {
      state_.store(State::kRunning);

      UserDictionaryStorage storage(dic_.GetFileName());

      // Load from file
      if (absl::Status s = storage.Load(); !s.ok()) {
        LOG(ERROR) << "Failed to load the user dictionary: " << s;
      } else {
        dic_.Load(storage.GetProto());
      }

      State expected = State::kRunning;
      if (state_.compare_exchange_strong(expected, State::kIdle)) {
        return;
      }
    }
    state_.store(State::kIdle);
  }

  TaskManager reload_;
  std::atomic<FileTimeStamp> modified_at_ = 0;
  std::atomic<State> state_ = State::kIdle;
  UserDictionary& dic_;
};

UserDictionary::UserDictionary(std::unique_ptr<const UserPos> user_pos,
                               PosMatcher pos_matcher)
    : UserDictionary::UserDictionary(
          std::move(user_pos), std::move(pos_matcher),
          UserDictionaryStorage::GetDefaultUserDictionaryFileName()) {}

UserDictionary::UserDictionary(std::unique_ptr<const UserPos> user_pos,
                               PosMatcher pos_matcher, std::string filename)
    : reloader_(std::make_unique<UserDictionaryReloader>(*this)),
      user_pos_(std::move(user_pos)),
      pos_matcher_(pos_matcher),
      tokens_(std::make_shared<TokensIndex>(*user_pos_)),
      filename_(std::move(filename)) {
  DCHECK(user_pos_);
  DCHECK(!canceled_signal_);
  DCHECK(!filename_.empty());
  Reload();
}

UserDictionary::~UserDictionary() {
  canceled_signal_.store(true);  // force to finish the thread.
  WaitForReloader();
}

bool UserDictionary::HasKey(absl::string_view key) const {
  // TODO(noriyukit): Currently, we don't support HasKey() for user dictionary
  // because we need to search tokens linearly, which might be slow in extreme
  // cases where 100K entries exist.
  return false;
}

bool UserDictionary::HasValue(absl::string_view value) const {
  // TODO(noriyukit): Currently, we don't support HasValue() for user dictionary
  // because we need to search tokens linearly, which might be slow in extreme
  // cases where 100K entries exist.  Note: HasValue() method is used only in
  // UserHistoryPredictor for privacy sensitivity check.
  return false;
}

void UserDictionary::LookupPredictive(absl::string_view key,
                                      Callback* callback) const {
  if (key.empty()) {
    MOZC_VLOG(2) << "string of length zero is passed.";
    return;
  }

  std::shared_ptr<const TokensIndex> tokens = GetTokens();

  if (tokens->empty()) {
    return;
  }

  // Find the starting point of iteration over dictionary contents.
  for (auto [begin, end] = std::equal_range(tokens->begin(), tokens->end(), key,
                                            OrderByKeyPrefix());
       begin != end; ++begin) {
    const UserPos::Token& user_pos_token = *begin;
    switch (callback->OnKey(user_pos_token.key)) {
      case Callback::TRAVERSE_DONE:
        return;
      case Callback::TRAVERSE_NEXT_KEY:
      case Callback::TRAVERSE_CULL:
        continue;
      default:
        break;
    }
    // b/333613472: Make sure not to set the additional penalties.
    if (callback->OnActualKey(user_pos_token.key, user_pos_token.key,
                              /* num_expanded= */ 0) ==
        Callback::TRAVERSE_DONE) {
      return;
    }
    Token token;
    PopulateTokenFromUserPosToken(user_pos_token, PREDICTIVE, &token);
    if (callback->OnToken(user_pos_token.key, user_pos_token.key,
                          std::move(token)) == Callback::TRAVERSE_DONE) {
      return;
    }
  }
}

// UserDictionary doesn't support kana modifier insensitive lookup.
void UserDictionary::LookupPrefix(absl::string_view key,
                                  Callback* callback) const {
  if (key.empty()) {
    LOG(WARNING) << "string of length zero is passed.";
    return;
  }

  std::shared_ptr<const TokensIndex> tokens = GetTokens();

  if (tokens->empty()) {
    return;
  }

  // Find the starting point for iteration over dictionary contents.
  const absl::string_view first_char = Utf8AsChars(key).front();
  for (auto it = std::lower_bound(tokens->begin(), tokens->end(), first_char,
                                  OrderByKey());
       it != tokens->end(); ++it) {
    const UserPos::Token& user_pos_token = *it;
    if (user_pos_token.key > key) {
      break;
    }
    if (user_pos_token.pos_type() ==
        user_dictionary::UserDictionary::SUGGESTION_ONLY) {
      continue;
    }
    if (!key.starts_with(user_pos_token.key)) {
      continue;
    }
    switch (callback->OnKey(user_pos_token.key)) {
      case Callback::TRAVERSE_DONE:
        return;
      case Callback::TRAVERSE_NEXT_KEY:
        continue;
      case Callback::TRAVERSE_CULL:
        LOG(FATAL) << "UserDictionary doesn't support culling.";
        break;
      default:
        break;
    }
    if (callback->OnActualKey(user_pos_token.key, user_pos_token.key,
                              /* num_expanded= */ 0) ==
        Callback::TRAVERSE_DONE) {
      return;
    }
    Token token;
    PopulateTokenFromUserPosToken(user_pos_token, PREFIX, &token);
    switch (callback->OnToken(user_pos_token.key, user_pos_token.key,
                              std::move(token))) {
      case Callback::TRAVERSE_DONE:
        return;
      case Callback::TRAVERSE_CULL:
        LOG(FATAL) << "UserDictionary doesn't support culling.";
        break;
      default:
        break;
    }
  }
}

void UserDictionary::LookupExact(absl::string_view key,
                                 Callback* callback) const {
  std::shared_ptr<const TokensIndex> tokens = GetTokens();

  if (key.empty() || tokens->empty()) {
    return;
  }
  auto [begin, end] =
      std::equal_range(tokens->begin(), tokens->end(), key, OrderByKey());
  if (begin == end) {
    return;
  }
  if (callback->OnKey(key) != Callback::TRAVERSE_CONTINUE) {
    return;
  }
  if (callback->OnActualKey(key, key, /* num_expanded= */ 0) !=
      Callback::TRAVERSE_CONTINUE) {
    return;
  }

  for (; begin != end; ++begin) {
    const UserPos::Token& user_pos_token = *begin;
    if (user_pos_token.pos_type() ==
        user_dictionary::UserDictionary::SUGGESTION_ONLY) {
      continue;
    }
    Token token;
    PopulateTokenFromUserPosToken(user_pos_token, EXACT, &token);
    if (callback->OnToken(key, key, std::move(token)) !=
        Callback::TRAVERSE_CONTINUE) {
      return;
    }
  }
}

void UserDictionary::LookupReverse(absl::string_view key,
                                   Callback* callback) const {}

bool UserDictionary::LookupComment(absl::string_view key,
                                   absl::string_view value,
                                   std::string* comment) const {
  if (key.empty()) {
    return false;
  }

  std::shared_ptr<const TokensIndex> tokens = GetTokens();

  if (tokens->empty()) {
    return false;
  }

  // Set the comment that was found first.
  for (auto [begin, end] =
           std::equal_range(tokens->begin(), tokens->end(), key, OrderByKey());
       begin != end; ++begin) {
    const UserPos::Token& token = *begin;
    if (token.value == value && !token.comment.empty()) {
      comment->assign(token.comment);
      return true;
    }
  }
  return false;
}

bool UserDictionary::IsSuppressedEntry(absl::string_view key,
                                       absl::string_view value) const {
  return GetTokens()->IsSuppressedEntry(key, value);
}

bool UserDictionary::ContextEntriesSkipped() const {
  return GetTokens()->ContextEntriesSkipped();
}

std::shared_ptr<const OrdinaryLexicon> UserDictionary::ContextLexicon() const {
  return GetTokens()->ContextLexicon();
}

bool UserDictionary::HasSuppressedEntries() const {
  return GetTokens()->HasSuppressedEntries();
}

bool UserDictionary::AddSuppressionEntry(absl::string_view key,
                                         absl::string_view value) {
  if (key.empty() || value.empty()) {
    LOG(WARNING) << "Suppression key and value must not be empty";
    return false;
  }

  const std::string normalized_key = user_dictionary::NormalizeReading(key);

  UserDictionaryStorage::UserDictionaryEntry new_entry;
  new_entry.set_key(normalized_key);
  new_entry.set_value(value);
  new_entry.set_pos(user_dictionary::UserDictionary::SUPPRESSION_WORD);
  if (const absl::Status status = user_dictionary::ValidateEntry(new_entry);
      !status.ok()) {
    LOG(ERROR) << "Invalid suppression entry: " << status;
    return false;
  }

  WaitForReloader();

  UserDictionaryStorage storage(filename_);
  if (!storage.Lock()) {
    LOG(ERROR) << "Failed to lock user dictionary storage";
    return false;
  }

  const auto unlock = [&storage]() {
    if (!storage.UnLock()) {
      LOG(ERROR) << "Failed to unlock user dictionary storage";
    }
  };

  const absl::Status load_status = storage.Load();
  if (!load_status.ok() && load_status.code() != absl::StatusCode::kNotFound) {
    LOG(ERROR) << "Failed to load user dictionary storage: " << load_status;
    unlock();
    return false;
  }

  auto dictionary_id =
      storage.GetUserDictionaryId(kHiddenCandidateDictionaryName);
  if (!dictionary_id.ok()) {
    if (dictionary_id.status().code() != absl::StatusCode::kNotFound) {
      LOG(ERROR) << "Failed to find hidden-candidate dictionary: "
                 << dictionary_id.status();
      unlock();
      return false;
    }
    dictionary_id = storage.CreateDictionary(kHiddenCandidateDictionaryName);
    if (!dictionary_id.ok()) {
      LOG(ERROR) << "Failed to create hidden-candidate dictionary: "
                 << dictionary_id.status();
      unlock();
      return false;
    }
  }

  UserDictionaryStorage::UserDictionary* dictionary =
      storage.GetUserDictionary(*dictionary_id);
  if (dictionary == nullptr) {
    LOG(ERROR) << "Hidden-candidate dictionary disappeared";
    unlock();
    return false;
  }

  for (const UserDictionaryStorage::UserDictionaryEntry& entry :
       dictionary->entries()) {
    if (entry.pos() != user_dictionary::UserDictionary::SUPPRESSION_WORD ||
        entry.value() != value) {
      continue;
    }
    const std::string existing_key = user_dictionary::NormalizeReading(entry.key());
    if (existing_key == normalized_key) {
      const bool loaded = Load(storage.GetProto());
      unlock();
      return loaded;
    }
  }

  if (UserDictionaryStorage::IsDictionaryFull(*dictionary)) {
    LOG(ERROR) << "Hidden-candidate dictionary is full";
    unlock();
    return false;
  }

  *dictionary->add_entries() = new_entry;

  if (const absl::Status save_status = storage.Save(); !save_status.ok()) {
    LOG(ERROR) << "Failed to save suppression entry: " << save_status;
    unlock();
    return false;
  }

  const bool loaded = Load(storage.GetProto());
  unlock();
  return loaded;
}

bool UserDictionary::Reload() {
  if (!reloader_->MaybeStartReload()) {
    LOG(INFO) << "MaybeStartReload() didn't start reloading";
  }
  return true;
}

void UserDictionary::WaitForReloader() { reloader_->Wait(); }

bool UserDictionary::Load(
    const user_dictionary::UserDictionaryStorage& storage) {
  const size_t size = GetTokens()->size();

  constexpr size_t kVeryBigUserDictionarySize = 100000;

  if (size >= kVeryBigUserDictionarySize) {
    auto placeholder_empty_tokens = std::make_shared<TokensIndex>(*user_pos_);
    SetTokens(std::move(placeholder_empty_tokens));
  }

  auto tokens = std::make_shared<TokensIndex>(*user_pos_);
  tokens->Load(storage, &canceled_signal_);

  SetTokens(tokens);
  return true;
}

std::vector<std::string> UserDictionary::GetPosList() const {
  return user_pos_->GetPosList();
}

std::string UserDictionary::GetFileName() const { return filename_; }

void UserDictionary::PopulateTokenFromUserPosToken(
    const UserPos::Token& user_pos_token, RequestType /*request_type*/,
    Token* token) const {
  token->key = user_pos_token.key;
  token->value = user_pos_token.value;
  token->lid = token->rid = user_pos_token.id;
  token->attributes = Token::USER_DICTIONARY;
  token->is_explicit_user_registration =
      user_pos_token.is_explicit_user_registration;
  if (user_pos_token.pos_type() ==
      user_dictionary::UserDictionary::EMOTICON) {
    token->attributes |= Token::EMOTICON;
  }

  // * Overwrites POS ids.
  // Actual pos id of suggestion-only candidates are 名詞-サ変.
  // TODO(taku): We would like to change the POS to 名詞-サ変 in user-pos.def,
  // because SUGGESTION_ONLY is not POS.
  if (user_pos_token.pos_type() ==
      user_dictionary::UserDictionary::SUGGESTION_ONLY) {
    token->lid = token->rid = pos_matcher_.GetUnknownId();
  }

  token->cost = OrdinaryLexicon::PreferredTokenCost(user_pos_token);
  DCHECK_GT(token->cost, 0);
}

}  // namespace dictionary

namespace user_dictionary {

namespace {
// Gets or Creates the dictionary and dic_id with the name `dic_name`.
std::pair<UserDictionary*, uint64_t> GetUserDictionary(
    ::mozc::UserDictionaryStorage& storage, absl::string_view dic_name) {
  absl::StatusOr<uint64_t> dic_id = storage.GetUserDictionaryId(dic_name);

  if (!dic_id.ok()) {
    dic_id = storage.CreateDictionary(dic_name);
  }

  if (!dic_id.ok()) return {nullptr, 0};

  return {storage.GetUserDictionary(dic_id.value()), dic_id.value()};
}
}  // namespace

AsyncUserDictionaryImporter::AsyncUserDictionaryImporter(
    dictionary::UserDictionaryInterface& dic)
    : dic_(dic) {}

AsyncUserDictionaryImporter::~AsyncUserDictionaryImporter() {
  canceled_signal_.store(true);
  task_.Wait();
}

void AsyncUserDictionaryImporter::Import(std::string name, std::string tsv) {
  if (name.empty()) return;

  {
    ImportData import_data{.name = std::move(name), .data = std::move(tsv)};

    absl::MutexLock lock(mutex_);
    queue_.emplace_back(std::move(import_data));
  }

  if (!task_.IsRunning()) {
    task_.Schedule([this]() { StartImportLoop(); });
  }
}

std::optional<AsyncUserDictionaryImporter::ImportData>
AsyncUserDictionaryImporter::PopPendingImportData() {
  absl::MutexLock lock(mutex_);

  if (queue_.empty()) return std::nullopt;

  std::optional<ImportData> result(std::move(queue_.front()));
  queue_.pop_front();

  return result;
}

bool AsyncUserDictionaryImporter::HasPendingImportData() const {
  absl::MutexLock lock(mutex_);
  return !queue_.empty();
}

void AsyncUserDictionaryImporter::StartImportLoop() {
  while (HasPendingImportData()) {
    if (IsCanceled()) return;

    ::mozc::UserDictionaryStorage storage(dic_.GetFileName());

    // Storage is loaded and saved on every request. While there is a risk of
    // overwriting data that failed to load, force to overwrite the data to
    // ensure the import is completed. This overwrite may also result in a
    // successful load.
    if (absl::Status s = storage.Load(); (!s.ok() && !absl::IsNotFound(s))) {
      LOG(ERROR) << "Failed to load user dictionary storage: " << s;
    }

    while (true) {
      if (IsCanceled()) return;

      std::optional<ImportData> import_data = PopPendingImportData();
      if (!import_data.has_value()) {
        break;
      }

      const auto [user_dictionary, id] =
          GetUserDictionary(storage, import_data->name);

      if (!user_dictionary) {
        LOG(ERROR) << "Cannot find/create dictionary: " << import_data->name;
        continue;
      }

      user_dictionary->clear_entries();

      if (import_data->data.empty()) {
        storage.DeleteDictionary(id).IgnoreError();
      } else {
        StringTextLineIterator iter(import_data->data);
        // ImportFromTextLineIterator raises a warning even if it fails to load
        // some data. We ignore the error to load entries successfully loaded.
        if (absl::Status s = ImportFromTextLineIterator(IME_AUTO_DETECT, &iter,
                                                        user_dictionary);
            !s.ok()) {
          LOG(WARNING) << "All entries are not imported: " << s;
        }
      }
    }

    if (IsCanceled()) return;

    // Enables the entries immediately. dic.Load() is thread-safe.
    LOG_IF(ERROR, !dic_.Load(storage.GetProto()))
        << "Failed to load dictionary from storage";

    // Serialize.
    LOG_IF(ERROR, !storage.Lock()) << "Failed to lock storage";

    if (absl::Status s = storage.Save(); !s.ok()) {
      LOG(ERROR) << "Failed to save to storage: " << s;
    }

    LOG_IF(ERROR, !storage.UnLock()) << "Failed to unlock storage";
  }
}

}  // namespace user_dictionary
}  // namespace mozc
