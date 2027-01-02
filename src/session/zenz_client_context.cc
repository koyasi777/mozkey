#include "session/zenz_client_context.h"

namespace mozc {
namespace session {

bool MayUseZenzSurroundingText(const commands::Context& context) {
#if defined(__linux__) && !defined(__ANDROID__)
  return !context.is_private_input() &&
         context.input_field_type() == commands::Context::NORMAL;
#else
  return true;
#endif
}

ZenzClientContextView GetZenzClientContextView(
    const commands::Context& context) {
  if (!MayUseZenzSurroundingText(context)) return {};
  ZenzClientContextView result;

  result.preceding_text =
      context.has_zenz_preceding_text()
          ? absl::string_view(context.zenz_preceding_text())
          : absl::string_view(context.preceding_text());

  result.following_text =
      context.has_zenz_following_text()
          ? absl::string_view(context.zenz_following_text())
          : absl::string_view(context.following_text());

  return result;
}

}  // namespace session
}  // namespace mozc
