// Copyright 2026 Mozkey contributors.
#ifndef MOZC_CONVERTER_LEXICON_CONVERSION_H_
#define MOZC_CONVERTER_LEXICON_CONVERSION_H_

#include <memory>
#include <optional>

#include "converter/lexicon_watcher.h"
#include "dictionary/dictionary_interface.h"
#include "dictionary/ordinary_lexicon.h"
#include "request/conversion_request.h"

namespace mozc {

// A single synchronous operation owns both immutable projections. A nested
// prediction gets no handle. A new foreground action must qualify again.
struct LexiconConversion {
  using User = dictionary::UserDictionaryInterface;
  static bool Eligible(const ConversionRequest& request, bool predictive = false);
  static std::optional<LexiconConversion> Acquire(
      const ConversionRequest& request, const User& user,
      const LexiconWatcher& watcher);

  bool IsCurrent(const User& user, const LexiconWatcher& watcher) const;
  dictionary::LexiconSources sources() {
    return external.index
        ? dictionary::LexiconSources{external.index.get(), personal.get(), &matched}
        : dictionary::LexiconSources{personal.get(), nullptr, &matched};
  }

  std::shared_ptr<const dictionary::OrdinaryLexicon> personal;
  LexiconWatcher::Snapshot external;
  bool matched = false;
  bool failed = false;
};

}  // namespace mozc
#endif  // MOZC_CONVERTER_LEXICON_CONVERSION_H_
