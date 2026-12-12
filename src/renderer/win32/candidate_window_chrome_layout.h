#ifndef MOZC_RENDERER_WIN32_CANDIDATE_WINDOW_CHROME_LAYOUT_H_
#define MOZC_RENDERER_WIN32_CANDIDATE_WINDOW_CHROME_LAYOUT_H_

#include "renderer/candidate_window_chrome_layout.h"

namespace mozc::renderer::win32 {

using candidate_appearance::CandidateChromeSafeInset;
using candidate_appearance::CandidateScrollbarReservation;
using candidate_appearance::CandidateInformationMarkerReservation;
using candidate_appearance::MakeCandidateInformationMarkerRect;
using candidate_appearance::PadCandidateFooter;
using candidate_appearance::InsetCandidateFooter;
using candidate_appearance::ExpandInfolistExtent;
using candidate_appearance::InfolistTextRect;
using candidate_appearance::CandidateFooterGeometry;
using candidate_appearance::MakeCandidateFooterGeometry;
using candidate_appearance::CandidateScrollbarGeometry;
using candidate_appearance::MakeCandidateScrollbarGeometry;
using candidate_appearance::CandidateScrollbarRadius;

}  // namespace mozc::renderer::win32

#endif  // MOZC_RENDERER_WIN32_CANDIDATE_WINDOW_CHROME_LAYOUT_H_
