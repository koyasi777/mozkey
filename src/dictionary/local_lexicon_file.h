// Copyright 2026 Mozkey contributors.
#ifndef MOZC_DICTIONARY_LOCAL_LEXICON_FILE_H_
#define MOZC_DICTIONARY_LOCAL_LEXICON_FILE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace mozc::dictionary {

bool ValidLexiconId(std::string_view id);

// Used by the watcher or an explicit, read-only dictionary tool action.
struct LocalLexiconFile {
  enum State { kRevoked, kRetry, kTooLarge, kUnchanged, kRead };
  using Stamp = std::array<uint64_t, 6>;
  State state = kRevoked;
  Stamp stamp = {};
  std::string bytes;
};

// A path is never accepted in the profile ID slot. Explicit references
// use the same handle walk, identity checks and bounded read as ID files.
inline constexpr size_t kMaxCandidateBytes = 16 * 1024 * 1024;
inline constexpr size_t kMaxEnglishFileBytes = 2 * 1024 * 1024;
enum class DictionaryFileUse {
  kLink,
  kImport,
  kCandidate,
  kCandidateProbe,
  kEnglish,
  kEnglishProbe,
};
LocalLexiconFile ReadDictionaryFile(const std::string& path,
                                    const LocalLexiconFile::Stamp* previous = nullptr,
                                    DictionaryFileUse use = DictionaryFileUse::kLink);
LocalLexiconFile ReadLocalLexicon(const std::string& profile,
                                   std::string_view id,
                                   const LocalLexiconFile::Stamp* previous);

}  // namespace mozc::dictionary
#endif  // MOZC_DICTIONARY_LOCAL_LEXICON_FILE_H_
