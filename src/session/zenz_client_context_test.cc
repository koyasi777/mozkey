#include "session/zenz_client_context.h"

#include "protocol/commands.pb.h"
#include "testing/gunit.h"

namespace mozc {
namespace session {
namespace {

TEST(ZenzClientContextTest, FallsBackToGenericContextWhenExtendedIsUnset) {
  commands::Context context;
  context.set_preceding_text("generic-left");
  context.set_following_text("generic-right");

  const ZenzClientContextView view = GetZenzClientContextView(context);

  EXPECT_EQ(view.preceding_text, "generic-left");
  EXPECT_EQ(view.following_text, "generic-right");
}

TEST(ZenzClientContextTest, ExtendedContextOverridesGenericPerSide) {
  commands::Context context;
  context.set_preceding_text("generic-left");
  context.set_following_text("generic-right");
  context.set_zenz_preceding_text("extended-left");
  context.set_zenz_following_text("extended-right");

  const ZenzClientContextView view = GetZenzClientContextView(context);

  EXPECT_EQ(view.preceding_text, "extended-left");
  EXPECT_EQ(view.following_text, "extended-right");
}

TEST(ZenzClientContextTest, ExtendedPresenceIsIndependentForEachDirection) {
  commands::Context context;
  context.set_preceding_text("generic-left");
  context.set_following_text("generic-right");
  context.set_zenz_preceding_text("extended-left");

  const ZenzClientContextView view = GetZenzClientContextView(context);

  EXPECT_EQ(view.preceding_text, "extended-left");
  EXPECT_EQ(view.following_text, "generic-right");
}

TEST(ZenzClientContextTest, ExplicitEmptyExtendedValueSuppressesFallback) {
  commands::Context context;
  context.set_preceding_text("generic-left");
  context.set_following_text("generic-right");
  context.set_zenz_preceding_text("");
  context.set_zenz_following_text("");

  ASSERT_TRUE(context.has_zenz_preceding_text());
  ASSERT_TRUE(context.has_zenz_following_text());

  const ZenzClientContextView view = GetZenzClientContextView(context);

  EXPECT_TRUE(view.preceding_text.empty());
  EXPECT_TRUE(view.following_text.empty());
}

#if defined(__linux__) && !defined(__ANDROID__)
TEST(ZenzClientContextTest, RestrictedFieldsWithholdBothSources) {
  for (const bool extended : {false, true}) {
    commands::Context context;
    context.set_preceding_text("generic-left");
    context.set_following_text("generic-right");
    if (extended) {
      context.set_zenz_preceding_text("extended-left");
      context.set_zenz_following_text("extended-right");
    }
    for (const auto type : {commands::Context::NORMAL, commands::Context::TEL,
                            commands::Context::NUMBER, commands::Context::PASSWORD}) {
      context.set_input_field_type(type);
      context.set_is_private_input(type == commands::Context::NORMAL);
      const auto restricted = GetZenzClientContextView(context);
      EXPECT_TRUE(restricted.preceding_text.empty());
      EXPECT_TRUE(restricted.following_text.empty());
    }
    context.set_is_private_input(false);
    context.set_input_field_type(commands::Context::NORMAL);
    const auto ordinary = GetZenzClientContextView(context);
    EXPECT_EQ(ordinary.preceding_text, extended ? "extended-left" : "generic-left");
    EXPECT_EQ(ordinary.following_text, extended ? "extended-right" : "generic-right");
  }
}
#endif

TEST(ZenzClientContextTest, GenericContextIsNotMutated) {
  commands::Context context;
  context.set_preceding_text("generic-left");
  context.set_following_text("generic-right");
  context.set_zenz_preceding_text("extended-left");
  context.set_zenz_following_text("extended-right");

  const ZenzClientContextView view = GetZenzClientContextView(context);

  EXPECT_EQ(view.preceding_text, "extended-left");
  EXPECT_EQ(view.following_text, "extended-right");
  EXPECT_EQ(context.preceding_text(), "generic-left");
  EXPECT_EQ(context.following_text(), "generic-right");
}

}  // namespace
}  // namespace session
}  // namespace mozc
