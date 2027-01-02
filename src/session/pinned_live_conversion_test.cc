// Copyright 2026 Mozkey contributors.
#include "session/session.h"

#include <memory>
#include <string>
#include <tuple>

#include "composer/table.h"
#include "config/config_handler.h"
#include "converter/converter_mock.h"
#include "converter/segments.h"
#include "engine/engine_converter.h"
#include "engine/engine_mock.h"
#include "engine/pinned_candidate_store.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

#ifdef MOZKEY_LINUX_SESSION_FEEDBACK
namespace mozc::session {
namespace {
using ::testing::_;
using ::testing::DoAll;
using ::testing::Return;
using ::testing::SetArgPointee;

// The process-wide store binds to the first profile directory. Keep all
// scenarios in a dedicated test binary and a single temporary profile.
class PinnedLiveConversionTest : public testing::TestWithTempUserProfile {};

TEST_F(PinnedLiveConversionTest, AutomaticCorrectionFollowsExactPin) {
  auto& store = engine::PinnedCandidateStore::Instance();
  for (const auto& [pin, incognito, expected, protect] : {
           std::tuple{"藍", false, "藍", true},
           std::tuple{"愛", false, "愛", true},
           std::tuple{"藍", true, "愛", false},
           std::tuple{"該当なし", false, "愛", false},
           std::tuple{"", false, "愛", false}}) {
    SCOPED_TRACE(::testing::Message() << pin << incognito);
    if (*pin) {
      ASSERT_TRUE(store.Pin("あい", pin));
    }
    MockEngine engine;
    auto mock = std::make_shared<MockConverter>();
    EXPECT_CALL(engine, CreateEngineConverter).WillRepeatedly([mock]() {
      return std::make_unique<engine::EngineConverter>(mock);
    });
    Session session(engine);
    commands::Request request;
    request.set_is_incognito_mode(incognito);
    session.SetRequest(request);
    config::Config cfg;
    config::ConfigHandler::GetDefaultConfig(&cfg);
    cfg.set_use_live_conversion(true);
    cfg.set_live_conversion_delay_msec(0);
    cfg.set_live_conversion_min_key_length(2);
    cfg.set_use_zenz_live_correction(true);
    cfg.set_use_zenz_feedback_reuse(false);
    cfg.set_zenz_live_correction_min_key_length(2);
    cfg.set_zenz_live_correction_delay_msec(700);
    session.SetConfig(cfg);
    auto table = std::make_shared<composer::Table>();
    table->InitializeWithRequestAndConfig(request, cfg);
    session.SetTable(table);
    Segments segments;
    Segment* segment = segments.add_segment();
    segment->set_key("あい");
    for (const char* value : {"愛", "藍"}) {
      auto* c = segment->add_candidate();
      c->key = c->content_key = "あい";
      c->value = c->content_value = value;
    }
    EXPECT_CALL(*mock, StartConversion(_, _))
        .WillOnce(DoAll(SetArgPointee<1>(segments), Return(true)));
    commands::Command command;
    for (char key : std::string("ai")) {
      command.Clear();
      command.mutable_input()->set_type(commands::Input::SEND_KEY);
      auto* event = command.mutable_input()->mutable_key();
      event->set_key_code(key);
      event->set_key_string(key == 'a' ? "あ" : "い");
      ASSERT_TRUE(session.SendKey(&command));
    }
    ASSERT_TRUE(command.output().live_conversion());
    ASSERT_EQ(command.output().preedit().segment_size(), 1);
    EXPECT_EQ(command.output().preedit().segment(0).value(), expected);
    EXPECT_EQ(command.output().zenz_live_correction_pending(), !protect);
    if (*pin) {
      ASSERT_TRUE(store.Unpin("あい", pin));
    } else {
      // Another session pins a candidate between scheduling and the timer.
      ASSERT_TRUE(store.Pin("あい", "藍"));
      ASSERT_TRUE(command.output().has_callback());
      auto timer = command.output().callback().session_command();
      command.Clear();
      command.mutable_input()->set_type(commands::Input::SEND_COMMAND);
      *command.mutable_input()->mutable_command() = timer;
      ASSERT_TRUE(session.SendCommand(&command));
      EXPECT_FALSE(command.output().zenz_live_correction_pending());
      EXPECT_FALSE(command.output().has_result());
      ASSERT_EQ(command.output().preedit().segment_size(), 1);
      EXPECT_EQ(command.output().preedit().segment(0).value(), "愛");
      ASSERT_TRUE(store.Unpin("あい", "藍"));
    }
  }
}
}  // namespace
}  // namespace mozc::session
#endif  // MOZKEY_LINUX_SESSION_FEEDBACK
