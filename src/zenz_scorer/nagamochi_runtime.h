#ifndef MOZC_ZENZ_SCORER_NAGAMOCHI_RUNTIME_H_
#define MOZC_ZENZ_SCORER_NAGAMOCHI_RUNTIME_H_

namespace mozc::zenz_scorer {

// Shared by the Windows and macOS launchers. Reserve space for a bounded
// history, the current query and output in one llama.cpp slot.
inline constexpr int kNagamochiContextSize = 1024;
inline constexpr char kNagamochiModel[] =
    "nagamochi-v1-stage2-Q5_K_M.gguf";

}  // namespace mozc::zenz_scorer

#endif  // MOZC_ZENZ_SCORER_NAGAMOCHI_RUNTIME_H_
