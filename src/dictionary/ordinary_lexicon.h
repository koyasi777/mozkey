#ifndef MOZC_DICTIONARY_ORDINARY_LEXICON_H_
#define MOZC_DICTIONARY_ORDINARY_LEXICON_H_

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/dictionary_token.h"
#include "dictionary/pos_matcher.h"
#include "dictionary/user_pos.h"
#include "request/options.h"

namespace mozc::dictionary {

class OrdinaryLexicon;
// Borrowed only during the synchronous build of a conversion graph.
struct LexiconSources {
  const OrdinaryLexicon* first;
  const OrdinaryLexicon* second;
  bool* matched = nullptr;
};

// In-memory projection of the currently authorized sources. Deliberately
// absent from DictionaryImpl's permanent list and all auxiliary lookups.
class OrdinaryLexicon final {
 public:
  static constexpr size_t kMaxForms = 100000;
  static constexpr int kWordCost = 5000;
  // One bounded preference per lexical edge. No dependence on vocabulary
  // size, storage location, history counts or model score.
  static constexpr int kPreferredCost = kWordCost - 1000;
  static int PreferredCost(user_dictionary::UserDictionary::PosType pos);
  static int PreferredTokenCost(const UserPos::Token& token);
  // Same short-key guard for NO_POS on both sides of a preference.
  static int ShortReadingPenalty(absl::string_view key);
  using Sources = LexiconSources;

  // File-only rules live and expire with the same immutable snapshot as
  // ordinary forms. No persistent user preference is synthesized on reload.
  using Pair = std::pair<std::string, std::string>;
  struct Batch {
    std::vector<Token> words;
    std::vector<Token> suggestions;
    std::vector<Pair> pins;
    std::vector<Pair> suppressed;
    size_t size() const {
      // Each pin already contributes a word.
      return words.size() + suggestions.size() + suppressed.size();
    }
    void Merge(Batch part);
  };
  static std::shared_ptr<const OrdinaryLexicon> FromBatch(Batch batch);
  bool HasSuppressions() const { return !suppressed_.empty(); }
  bool Suppresses(absl::string_view key, absl::string_view value) const;
  bool HasSuppressionKey(absl::string_view key) const;
  absl::string_view Pinned(absl::string_view key) const;

  static std::shared_ptr<const OrdinaryLexicon> FromForms(
      std::vector<Token> forms);

  // Views are borrowed only during Build. No attributes, user preferences,
  // model scores, or raw connection IDs can be supplied by an entry.
  struct Entry {
    absl::string_view key;
    absl::string_view value;
    absl::string_view pos;
    int cost;
    std::string_view mode = "normal";
    bool mapped = false;
    absl::string_view locale = {};
  };

  // Call after normalizing the reading. Keep distinct POS connections.
  static bool AppendForms(absl::string_view reading, absl::string_view value,
                          absl::Span<const UserPos::Token> forms, int cost,
                          std::vector<Token>* output);

  // Validate and expand one external source without sorting it. An empty
  // vector is a valid empty file. No partial group is returned on failure.
  static bool Expand(const UserPos& pos, absl::Span<const Entry> entries,
                     Batch* output);

  // Rebuild from the active originals on a configuration change. An invalid
  // entry rejects the entire new snapshot. An empty snapshot is valid.
  static std::unique_ptr<const OrdinaryLexicon> Build(
      const UserPos& pos, absl::Span<const Entry> entries);

  // Desktop unigram completion. No reverse, spelling or history lookup.
  void LookupPredictive(absl::string_view input, const ConversionOptions& options,
                        const PosMatcher& matcher,
                        const UserDictionaryInterface& user, size_t budget,
                        DictionaryInterface::Callback* callback,
                        const OrdinaryLexicon* other = nullptr) const;

  void LookupPrefix(absl::string_view input, const ConversionOptions& options,
                    const PosMatcher& matcher,
                    const UserDictionaryInterface& user, size_t budget,
                    DictionaryInterface::Callback* callback,
                    const OrdinaryLexicon* other = nullptr) const;

 private:
  // Both traversal orders must match the order used by Finalize.
  static auto SameKeyOrder(const Token& t) {
    return std::tie(t.value, t.lid, t.rid, t.cost);
  }
  static auto Identity(const Token& t) {
    return std::tuple_cat(std::tie(t.key), SameKeyOrder(t));
  }
  void Finalize();
  explicit OrdinaryLexicon(Batch batch);
  std::vector<Token> tokens_;
  std::vector<Token> suggestions_;
  std::vector<Pair> pins_;
  std::vector<Pair> suppressed_;
  std::vector<size_t> lengths_;
};

}  // namespace mozc::dictionary

#endif  // MOZC_DICTIONARY_ORDINARY_LEXICON_H_
