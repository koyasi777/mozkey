#ifndef MOZC_RENDERER_WIN32_CANDIDATE_SELECTION_LAYOUT_H_
#define MOZC_RENDERER_WIN32_CANDIDATE_SELECTION_LAYOUT_H_

#include "renderer/candidate_selection_layout.h"

namespace mozc::renderer::win32 {

using candidate_appearance::CandidateSelectionGeometry;
using candidate_appearance::MakeCandidateSelectionGeometry;
using candidate_appearance::SelectionLinearChannel;
using candidate_appearance::SelectionLuminance;
using candidate_appearance::SelectionContrast;
using candidate_appearance::ResolveSelectionContrastColor;
using candidate_appearance::ResolveSelectionAccent;

}  // namespace mozc::renderer::win32

#endif  // MOZC_RENDERER_WIN32_CANDIDATE_SELECTION_LAYOUT_H_
