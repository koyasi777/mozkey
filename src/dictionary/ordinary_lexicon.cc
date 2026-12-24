#include "dictionary/ordinary_lexicon.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "base/strings/unicode.h"
#include "config/local_lexicon_id.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/user_dictionary_util.h"
#include "dictionary/user_pos.h"
#include "protocol/user_dictionary_storage.pb.h"

namespace mozc::dictionary {
namespace {

// Preserve the existing text bound across all file behaviors.
bool ValidText(absl::string_view s) {
  return !s.empty() && s.size() <= 255 && strings::IsValidUtf8(s) &&
         std::none_of(s.begin(), s.end(), [](unsigned char c) {
           return c < 0x20 || c == 0x7f;
         });
}

}  // namespace

std::unique_ptr<const OrdinaryLexicon> OrdinaryLexicon::Build(
    const UserPos& pos, absl::Span<const Entry> entries) {
  Batch batch;
  if (!Expand(pos, entries, &batch)) return nullptr;
  return std::unique_ptr<const OrdinaryLexicon>(new OrdinaryLexicon(std::move(batch)));
}

OrdinaryLexicon::OrdinaryLexicon(Batch batch)
    : tokens_(std::move(batch.words)), suggestions_(std::move(batch.suggestions)),
      pins_(std::move(batch.pins)), suppressed_(std::move(batch.suppressed)) {
  Finalize();
}

bool OrdinaryLexicon::AppendForms(absl::string_view reading,
                                  absl::string_view value,
                                  absl::Span<const UserPos::Token> forms,
                                  int cost, std::vector<Token>* output) {
  if (forms.empty() || forms.front().key != reading ||
      forms.front().value != value || output->size() > kMaxForms ||
      forms.size() > kMaxForms - output->size() ||
      std::any_of(forms.begin(), forms.end(),
                  [](const auto& form) { return form.id == 0; })) {
    return false;
  }
  for (const auto& form : forms) {
    output->emplace_back(form.key, form.value, cost, form.id, form.id,
                         Token::NONE);
  }
  return true;
}

int OrdinaryLexicon::ShortReadingPenalty(absl::string_view key) {
  const int length = strings::AtLeastCharsLen(key, 4);
  return (4 - length) * 2000;
}

int OrdinaryLexicon::PreferredCost(user_dictionary::UserDictionary::PosType pos) {
  using Pos = user_dictionary::UserDictionary;
  if (pos == Pos::NO_POS || user_dictionary::SpecialPos(pos))
    return UserPos::GetCostFromPosType(pos);
  return kPreferredCost;
}

int OrdinaryLexicon::PreferredTokenCost(const UserPos::Token& token) {
  const int base = token.has_attribute(UserPos::Token::NON_JA_LOCALE)
                       ? 10000 : PreferredCost(token.pos_type());
  return base + (token.pos_type() == user_dictionary::UserDictionary::NO_POS
                     ? ShortReadingPenalty(token.key) : 0);
}

bool OrdinaryLexicon::Expand(const UserPos& pos, absl::Span<const Entry> entries,
                             Batch* output) {
  using Pos = user_dictionary::UserDictionary;
  if (entries.size() > kMaxForms) return false;
  Batch batch;
  auto& tokens = batch.words;
  if (!entries.empty() && entries.front().mode != "suppress" &&
      entries.front().mode != "suggest") tokens.reserve(entries.size());
  for (const Entry& entry : entries) {
    if (!ValidText(entry.key) || !ValidText(entry.value) ||
        !ValidText(entry.pos) || entry.cost < 1 || entry.cost > 32767) {
      return false;
    }
    const auto type = UserPos::ToPosType(entry.pos);
    // Start with nouns, names, verbs and adjectives only.
    if (!Pos::PosType_IsValid(type) || user_dictionary::SpecialPos(type))
      return false;
    if (!entry.mapped && type != Pos::NOUN &&
        !(type >= Pos::PROPER_NOUN && type <= Pos::ADJECTIVE_VERBAL_NOUN) &&
        !(type >= Pos::WA_GROUP1_VERB && type <= Pos::ADJECTIVE)) {
      return false;
    }
    const std::string key = user_dictionary::NormalizeReading(entry.key);
    if (!ValidText(key)) return false;
    if (!config::ValidLexiconMode(entry.mode)) return false;
    if (entry.mode == "suppress") {
      batch.suppressed.emplace_back(key, entry.value);
      continue;
    }
    const bool suggest = entry.mode == "suggest";
    const auto effective = suggest ? Pos::SUGGESTION_ONLY :
        entry.mode == "expand" ? Pos::ABBREVIATION : type;
    const auto forms = pos.GetTokens(key, entry.value, effective, entry.locale);
    auto& dest = suggest ? batch.suggestions : tokens;
    const size_t first = dest.size();
    const bool priority = entry.mode != "normal";
    if (forms.empty()) return false;
    const int cost = priority ? PreferredTokenCost(forms.front())
                              : entry.cost + (effective == Pos::NO_POS
                                                  ? ShortReadingPenalty(key) : 0);
    if (std::any_of(forms.begin(), forms.end(), [](const auto& form) {
          return !ValidText(form.key) || !ValidText(form.value);
        }) || !AppendForms(key, entry.value, forms, cost, &dest)) {
      return false;
    }
    // Reuse the existing ranking / model constraints without inserting
    // anything into the user's storage, statistics or explicit-word list.
    if (priority) {
      for (size_t i = first; i < dest.size(); ++i) {
        dest[i].attributes = Token::USER_DICTIONARY;
        if (effective == Pos::EMOTICON) dest[i].attributes |= Token::EMOTICON;
      }
    }
    if (entry.mode == "pin") batch.pins.emplace_back(key, entry.value);
    if (batch.size() > kMaxForms) return false;
  }
  if (batch.size() > kMaxForms) return false;
  *output = std::move(batch);
  return true;
}

std::shared_ptr<const OrdinaryLexicon> OrdinaryLexicon::FromForms(
    std::vector<Token> forms) {
  Batch batch;
  batch.words = std::move(forms);
  return FromBatch(std::move(batch));
}

void OrdinaryLexicon::Batch::Merge(Batch part) {
  const auto append = [](auto& into, auto& from) {
    into.insert(into.end(), std::make_move_iterator(from.begin()),
                std::make_move_iterator(from.end()));
  };
  append(words, part.words);
  append(suggestions, part.suggestions);
  append(pins, part.pins);
  append(suppressed, part.suppressed);
}

std::shared_ptr<const OrdinaryLexicon> OrdinaryLexicon::FromBatch(Batch batch) {
  if (batch.size() == 0 || batch.size() > kMaxForms) return nullptr;
  return std::shared_ptr<const OrdinaryLexicon>(new OrdinaryLexicon(std::move(batch)));
}

namespace {
auto FindKey(const std::vector<OrdinaryLexicon::Pair>& entries,
             absl::string_view key) {
  return std::lower_bound(entries.begin(), entries.end(), key,
      [](const auto& entry, absl::string_view k) { return entry.first < k; });
}
}  // namespace

bool OrdinaryLexicon::HasSuppressionKey(absl::string_view key) const {
  const auto it = FindKey(suppressed_, key);
  return it != suppressed_.end() && it->first == key;
}

bool OrdinaryLexicon::Suppresses(absl::string_view key,
                                 absl::string_view value) const {
  if (suppressed_.empty()) return false;
  const auto needle = std::tie(key, value);
  const auto it = std::lower_bound(suppressed_.begin(), suppressed_.end(), needle,
      [](const Pair& p, const auto& v) {
        return std::tie(p.first, p.second) < v;
      });
  return it != suppressed_.end() && it->first == key && it->second == value;
}

absl::string_view OrdinaryLexicon::Pinned(absl::string_view key) const {
  const auto it = FindKey(pins_, key);
  // Equal rules collapse. Disagreeing files cannot silently win by scan order.
  if (it == pins_.end() || it->first != key ||
      (it + 1 != pins_.end() && (it + 1)->first == key) ||
      Suppresses(key, it->second)) return {};
  return it->second;
}

void OrdinaryLexicon::Finalize() {
  for (auto* rules : {&pins_, &suppressed_}) {
    std::sort(rules->begin(), rules->end());
    rules->erase(std::unique(rules->begin(), rules->end()), rules->end());
  }
  for (auto* list : {&tokens_, &suggestions_}) {
    std::sort(list->begin(), list->end(), [](const Token& a, const Token& b) {
      if (Identity(a) != Identity(b)) return Identity(a) < Identity(b);
      return a.attributes > b.attributes;
    });
    list->erase(std::unique(list->begin(), list->end(),
                           [](const Token& a, const Token& b) {
                             return Identity(a) == Identity(b);
                           }),
                list->end());
  }
  const auto& tokens = tokens_;
  // Personal entries can exceed the external TSV byte limit.
  std::vector<unsigned char> present;
  for (const auto& t : tokens) {
    if (t.key.size() >= present.size()) present.resize(t.key.size() + 1);
    present[t.key.size()] = 1;
  }
  for (size_t n = 1; n < present.size(); ++n) {
    if (present[n]) lengths_.push_back(n);
  }
}

}  // namespace mozc::dictionary
