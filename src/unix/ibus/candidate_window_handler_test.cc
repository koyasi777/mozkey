// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "unix/ibus/candidate_window_handler.h"

#include <unistd.h>  // for getpid()

#include <memory>
#include <string>
#include <utility>

#include "base/coordinates.h"
#include "base/protobuf/text_format.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/renderer_interface.h"
#include "renderer/renderer_mock.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "unix/ibus/ibus_wrapper.h"

using mozc::commands::CandidateWindow;
using mozc::commands::Command;
using mozc::commands::Output;
using mozc::commands::RendererCommand;
using mozc::renderer::RendererInterface;
using mozc::renderer::RendererMock;
using ::testing::AllOf;
using ::testing::Property;
using ::testing::Return;
typedef mozc::commands::CandidateWindow_Candidate Candidate;
typedef mozc::commands::RendererCommand_ApplicationInfo ApplicationInfo;

namespace mozc {
namespace ibus {

class TestableCandidateWindowHandler : public CandidateWindowHandler {
 public:
  explicit TestableCandidateWindowHandler(
      std::unique_ptr<RendererInterface> renderer)
      : CandidateWindowHandler(std::move(renderer)) {}
  virtual ~TestableCandidateWindowHandler() {}

  // Change access rights.
  using CandidateWindowHandler::last_update_output_;
  using CandidateWindowHandler::renderer_;
  using CandidateWindowHandler::SendUpdateCommand;
};

namespace {

MATCHER(IsIBusMozcRendererRequest, "") {
  const ApplicationInfo& info = arg.application_info();
  if (!info.has_process_id()) {
    *result_listener << "ApplicationInfo::process_id does not exist";
    return false;
  }
  if (::getpid() != info.process_id()) {
    *result_listener << "ProcessId does not match\n"
                     << "  expected: " << ::getpid() << "\n"
                     << "  actual:   " << info.process_id();
    return false;
  }
  if (!info.has_input_framework()) {
    *result_listener << "ApplicationInfo::input_framework does not exist";
    return false;
  }
  if (ApplicationInfo::IBus != info.input_framework()) {
    *result_listener << "InputFramework does not match\n"
                     << "  expected: " << ApplicationInfo::IBus << "\n"
                     << "  actual:   " << info.input_framework();
    return false;
  }
  return true;
}

MATCHER_P(VisibilityEq, visibility, "") {
  if (!arg.has_visible()) {
    *result_listener << "RendererCommand::visible does not exist";
    return false;
  }
  if (RendererCommand::UPDATE != arg.type()) {
    *result_listener << "RendererCommand::type does not match\n"
                     << "  expected: " << RendererCommand::UPDATE << "\n"
                     << "  actual:   " << arg.type();
    return false;
  }
  if (visibility != arg.visible()) {
    *result_listener << "The visibility does not match\n"
                     << "  expected: " << visibility << "\n"
                     << "  actual:   " << arg.visible();
    return false;
  }
  return true;
}

MATCHER_P(PreeditRectangleEq, rect, "") {
  if (!arg.has_preedit_rectangle()) {
    *result_listener << "RendererCommand::preedit_rectangle does not exist";
    return false;
  }
  const auto& actual_rect = arg.preedit_rectangle();
  if (rect.Left() != actual_rect.left()) {
    *result_listener << "left field does not match\n"
                     << "  expected: " << rect.Left() << "\n"
                     << "  actual:   " << actual_rect.left();
    return false;
  }
  if (rect.Top() != actual_rect.top()) {
    *result_listener << "top field does not match\n"
                     << "  expected: " << rect.Top() << "\n"
                     << "  actual:   " << actual_rect.top();
    return false;
  }
  if (rect.Right() != actual_rect.right()) {
    *result_listener << "right field does not match\n"
                     << "  expected: " << rect.Right() << "\n"
                     << "  actual:   " << actual_rect.right();
    return false;
  }
  if (rect.Bottom() != actual_rect.bottom()) {
    *result_listener << "bottom field does not match\n"
                     << "  expected: " << rect.Bottom() << "\n"
                     << "  actual:   " << actual_rect.bottom();
    return false;
  }
  return true;
}

MATCHER_P(OutputEq, expected, "") {
  std::string arg_str;
  std::string expected_str;
  protobuf::TextFormat::PrintToString(expected, &expected_str);
  protobuf::TextFormat::PrintToString(arg, &arg_str);
  if (arg_str != expected_str) {
    *result_listener << "The output does not match\n"
                     << "  expected: \n"
                     << expected_str << "\n"
                     << "  actual:   \n"
                     << arg_str;
    return false;
  }

  return true;
}

#define EXPECT_CALL_EXEC_COMMAND(mock, ...) \
  EXPECT_CALL((mock),                       \
              ExecCommand(AllOf(IsIBusMozcRendererRequest(), __VA_ARGS__)))

}  // namespace

TEST(CandidateWindowHandlerTest, SendUpdateCommandTest) {
  const Rect kExpectedCursorArea(10, 20, 200, 100);

  IBusEngine ibus_engine = {};
  ibus_engine.cursor_area.x = kExpectedCursorArea.Left();
  ibus_engine.cursor_area.y = kExpectedCursorArea.Top();
  ibus_engine.cursor_area.width = kExpectedCursorArea.Width();
  ibus_engine.cursor_area.height = kExpectedCursorArea.Height();
  IbusEngineWrapper engine(&ibus_engine);

  {
    SCOPED_TRACE("visibility check. false case");
    Output output;
    auto renderer_mock = std::make_unique<RendererMock>();
    RendererMock* renderer_mock_ptr = renderer_mock.get();
    TestableCandidateWindowHandler candidate_window_handler(
        std::move(renderer_mock));
    EXPECT_CALL_EXEC_COMMAND(*renderer_mock_ptr, VisibilityEq(false),
                             PreeditRectangleEq(kExpectedCursorArea));
    candidate_window_handler.SendUpdateCommand(&engine, output, false);
  }
  {
    SCOPED_TRACE("visibility check. true case");
    Output output;
    auto renderer_mock = std::make_unique<RendererMock>();
    RendererMock* renderer_mock_ptr = renderer_mock.get();
    TestableCandidateWindowHandler candidate_window_handler(
        std::move(renderer_mock));
    EXPECT_CALL_EXEC_COMMAND(*renderer_mock_ptr, VisibilityEq(true),
                             PreeditRectangleEq(kExpectedCursorArea));
    candidate_window_handler.SendUpdateCommand(&engine, output, true);
  }
  {
    SCOPED_TRACE("return value check. false case.");
    Output output;
    auto renderer_mock = std::make_unique<RendererMock>();
    RendererMock* renderer_mock_ptr = renderer_mock.get();
    TestableCandidateWindowHandler candidate_window_handler(
        std::move(renderer_mock));
    EXPECT_CALL_EXEC_COMMAND(*renderer_mock_ptr, VisibilityEq(true),
                             PreeditRectangleEq(kExpectedCursorArea))
        .WillOnce(Return(false));
    EXPECT_FALSE(
        candidate_window_handler.SendUpdateCommand(&engine, output, true));
  }
  {
    SCOPED_TRACE("return value check. true case.");
    Output output;
    auto renderer_mock = std::make_unique<RendererMock>();
    RendererMock* renderer_mock_ptr = renderer_mock.get();
    TestableCandidateWindowHandler candidate_window_handler(
        std::move(renderer_mock));
    EXPECT_CALL_EXEC_COMMAND(*renderer_mock_ptr, VisibilityEq(true),
                             PreeditRectangleEq(kExpectedCursorArea))
        .WillOnce(Return(true));
    EXPECT_TRUE(
        candidate_window_handler.SendUpdateCommand(&engine, output, true));
  }
}

TEST(CandidateWindowHandlerTest, UpdateTest) {
  const Rect kExpectedCursorArea(10, 20, 200, 100);

  IBusEngine ibus_engine = {};
  ibus_engine.cursor_area.x = kExpectedCursorArea.Left();
  ibus_engine.cursor_area.y = kExpectedCursorArea.Top();
  ibus_engine.cursor_area.width = kExpectedCursorArea.Width();
  ibus_engine.cursor_area.height = kExpectedCursorArea.Height();
  IbusEngineWrapper engine(&ibus_engine);

  const int sample_idx1 = 0;
  const int sample_idx2 = 1;
  const char* sample_candidate1 = "SAMPLE_CANDIDATE1";
  const char* sample_candidate2 = "SAMPLE_CANDIDATE2";
  {
    SCOPED_TRACE("If there are no candidates, visibility expects false");
    Output output;
    auto renderer_mock = std::make_unique<RendererMock>();
    RendererMock* renderer_mock_ptr = renderer_mock.get();
    TestableCandidateWindowHandler candidate_window_handler(
        std::move(renderer_mock));
    EXPECT_CALL_EXEC_COMMAND(*renderer_mock_ptr, VisibilityEq(false),
                             PreeditRectangleEq(kExpectedCursorArea));
    candidate_window_handler.Update(&engine, output);
  }
  {
    SCOPED_TRACE(
        "If there is at least one candidate, "
        "visibility expects true");
    Output output;
    CandidateWindow* candidate_window = output.mutable_candidate_window();
    Candidate* candidate = candidate_window->add_candidate();
    candidate->set_index(sample_idx1);
    candidate->set_value(sample_candidate1);
    auto renderer_mock = std::make_unique<RendererMock>();
    RendererMock* renderer_mock_ptr = renderer_mock.get();
    TestableCandidateWindowHandler candidate_window_handler(
        std::move(renderer_mock));
    EXPECT_CALL_EXEC_COMMAND(*renderer_mock_ptr, VisibilityEq(true),
                             PreeditRectangleEq(kExpectedCursorArea));
    candidate_window_handler.Update(&engine, output);
  }
  {
    SCOPED_TRACE("Update last updated output protobuf object.");
    Output output1;
    Output output2;
    CandidateWindow* candidate_window1 = output1.mutable_candidate_window();
    CandidateWindow* candidate_window2 = output2.mutable_candidate_window();
    Candidate* candidate1 = candidate_window1->add_candidate();
    Candidate* candidate2 = candidate_window2->add_candidate();
    candidate1->set_index(sample_idx1);
    candidate1->set_index(sample_idx2);
    candidate2->set_value(sample_candidate1);
    candidate2->set_value(sample_candidate2);

    auto renderer_mock = std::make_unique<RendererMock>();
    RendererMock* renderer_mock_ptr = renderer_mock.get();
    TestableCandidateWindowHandler candidate_window_handler(
        std::move(renderer_mock));
    EXPECT_CALL_EXEC_COMMAND(
        *renderer_mock_ptr,
        Property(&RendererCommand::output, OutputEq(output1)))
        .WillOnce(Return(true));
    EXPECT_CALL_EXEC_COMMAND(
        *renderer_mock_ptr,
        Property(&RendererCommand::output, OutputEq(output2)))
        .WillOnce(Return(true));
    candidate_window_handler.Update(&engine, output1);
    EXPECT_THAT(*(candidate_window_handler.last_update_output_.get()),
                OutputEq(output1));
    candidate_window_handler.Update(&engine, output2);
    EXPECT_THAT(*(candidate_window_handler.last_update_output_.get()),
                OutputEq(output2));
  }
}

TEST(CandidateWindowHandlerTest, BadgeIsAnEnumAndCannotAuthorizeClicks) {
  using Info = RendererCommand::ApplicationInfo;
  IBusEngine raw = {};
  raw.cursor_area = {10, 50, 0, 16};
  IbusEngineWrapper engine(&raw);
  auto renderer = std::make_unique<RendererMock>();
  RendererMock* mock = renderer.get();
  TestableCandidateWindowHandler handler(std::move(renderer));
  RendererCommand last;
  bool success = true;
  EXPECT_CALL(*mock, ExecCommand(IsIBusMozcRendererRequest()))
      .WillRepeatedly([&](const RendererCommand& command) {
        last = command;
        EXPECT_TRUE(command.output().SerializeAsString().empty());
        EXPECT_FALSE(command.application_info().has_linux_candidate_page());
        return success;
      });
  Output input;
  input.mutable_preedit()->add_segment()->set_value("試験");
  input.mutable_result()->set_value("確定");
  input.mutable_callback()->mutable_session_command()->set_text("予約");
  const auto check = [&](Info::LinuxConversionStatus expected) {
    EXPECT_EQ(last.application_info().linux_conversion_status(), expected);
    EXPECT_EQ(last.visible(), expected != Info::BADGE_HIDDEN);
    EXPECT_EQ(last.application_info().has_linux_conversion_status(), last.visible());
  };
  handler.Update(&engine, input);
  check(Info::BADGE_HIDDEN);
  EXPECT_TRUE(handler.UpdateWithIndicator(&engine, input, true));
  check(Info::BADGE_READING);
  handler.SetJapaneseLabels(true);
  EXPECT_TRUE(handler.UpdateWithIndicator(&engine, input, true));
  check(Info::BADGE_READING_JA);
  input.set_live_conversion(true);
  EXPECT_TRUE(handler.UpdateWithIndicator(&engine, input, true));
  check(Info::BADGE_MOZC);
  input.set_zenz_live_correction_applied(true);
  input.set_zenz_live_correction_pending(true);
  EXPECT_TRUE(handler.UpdateWithIndicator(&engine, input, true));
  check(Info::BADGE_AI_PENDING);
  input.clear_zenz_live_correction_pending();
  EXPECT_TRUE(handler.UpdateWithIndicator(&engine, input, true));
  raw.cursor_area.y = 80;
  handler.UpdateCursorRect(&engine);
  check(Info::BADGE_AI);
  EXPECT_FALSE(handler.UpdateWithIndicator(&engine, input, false));
  handler.UpdateCursorRect(&engine);
  check(Info::BADGE_HIDDEN);
  success = false;
  EXPECT_FALSE(handler.UpdateWithIndicator(&engine, input, true));
  success = true;
  handler.UpdateCursorRect(&engine);
  check(Info::BADGE_HIDDEN);
  EXPECT_TRUE(handler.UpdateWithIndicator(&engine, input, true));
  handler.Hide(&engine);
  handler.UpdateCursorRect(&engine);
  check(Info::BADGE_HIDDEN);
}

TEST(CandidateWindowHandlerTest, OnlyAuthorizedReadingSurvivesCursorUpdates) {
  IBusEngine raw = {};
  raw.cursor_area = {1, 2, 0, 16};
  IbusEngineWrapper engine(&raw);
  auto renderer = std::make_unique<RendererMock>();
  RendererMock* mock = renderer.get();
  TestableCandidateWindowHandler handler(std::move(renderer));
  RendererCommand sent;
  bool success = true;
  EXPECT_CALL(*mock, ExecCommand(IsIBusMozcRendererRequest()))
      .WillRepeatedly([&](const RendererCommand& command) {
        sent = command;
        EXPECT_EQ(sent.output().ByteSizeLong(), 0);
        EXPECT_FALSE(sent.application_info().has_linux_candidate_page());
        return success;
      });
  Output input;
  input.set_live_conversion(true);
  auto* part = input.mutable_preedit()->add_segment();
  part->set_value("試験");
  part->set_key("しけん");
  input.mutable_callback()->mutable_session_command()->set_text("予約");
  const auto update = [&] {
    handler.UpdateWithIndicator(&engine, input, false, true);
    return handler.HasReading();
  };
  handler.Update(&engine, input);
  EXPECT_FALSE(sent.visible());
  ASSERT_TRUE(update());
  EXPECT_EQ(sent.application_info().linux_live_reading(), "しけん");
  handler.UpdateCursorRect(&engine);
  EXPECT_EQ(sent.application_info().linux_live_reading(), "しけん");
  raw.cursor_area.height = 0;
  handler.UpdateCursorRect(&engine);
  EXPECT_FALSE(sent.visible());
  raw.cursor_area.height = 16;
  handler.UpdateCursorRect(&engine);
  EXPECT_FALSE(sent.application_info().has_linux_live_reading());
  input.mutable_result()->set_value("確定");
  EXPECT_FALSE(update());
  EXPECT_FALSE(sent.application_info().has_linux_live_reading());
  input.clear_result();
  part->set_key("し\nけん");
  EXPECT_FALSE(update());
  part->set_key("しけん");
  success = false;
  EXPECT_FALSE(update());
  success = true;
  handler.UpdateCursorRect(&engine);
  EXPECT_FALSE(sent.visible());
  ASSERT_TRUE(update());
  handler.Hide(&engine);
  handler.Show(&engine);
  EXPECT_FALSE(sent.application_info().has_linux_live_reading());
}

TEST(CandidateWindowHandlerTest, VerticalDecorationAcceptsThinCarets) {
  IBusEngine raw = {};
  IbusEngineWrapper engine(&raw);
  auto renderer = std::make_unique<RendererMock>();
  RendererMock* mock = renderer.get();
  TestableCandidateWindowHandler handler(std::move(renderer));
  handler.SetVerticalWriting(true);
  RendererCommand sent;
  EXPECT_CALL(*mock, ExecCommand(IsIBusMozcRendererRequest()))
      .WillRepeatedly([&](const RendererCommand& command) {
        sent = command;
        EXPECT_EQ(sent.output().ByteSizeLong(), 0);
        return true;
      });
  Output input;
  input.set_live_conversion(true);
  auto* part = input.mutable_preedit()->add_segment();
  part->set_value("仮名");
  part->set_key("かな");
  for (const auto& [width, height] :
       {std::pair{0, 19}, {18, 0}, {18, 19}, {0, 0}, {-1, 18}, {18, -1}}) {
    raw.cursor_area = {10, 20, width, height};
    const bool valid = width >= 0 && height >= 0 && (width || height);
    handler.UpdateWithIndicator(&engine, input, false, true);
    EXPECT_EQ(handler.HasReading(), valid);
    handler.UpdateCursorRect(&engine);
    EXPECT_EQ(sent.visible(), valid);
    if (valid) {
      EXPECT_EQ(sent.application_info().linux_live_reading(), "かな");
    }
  }
  raw.cursor_area = {10, 20, 0, 19};
  handler.UpdateWithIndicator(&engine, input, false, true);
  ASSERT_TRUE(handler.HasReading());
  raw.cursor_area.height = 0;
  handler.UpdateCursorRect(&engine);
  raw.cursor_area.height = 19;
  handler.UpdateCursorRect(&engine);
  EXPECT_FALSE(sent.visible());
  EXPECT_FALSE(sent.application_info().has_linux_live_reading());
}

TEST(CandidateWindowHandlerTest, OnlyVisibleListGoesToQt) {
  IBusEngine ibus_engine = {};
  IbusEngineWrapper engine(&ibus_engine);
  auto renderer = std::make_unique<RendererMock>();
  RendererMock* mock = renderer.get();
  TestableCandidateWindowHandler handler(std::move(renderer));
  Output input;
  input.mutable_result()->set_value("確定文字列");
  input.mutable_preedit()->add_segment()->set_value("未確定");
  input.mutable_callback()->mutable_session_command()->set_text("合成");
  auto* list = input.mutable_candidate_window();
  list->set_position(0);
  list->set_size(1);
  auto* row = list->add_candidate();
  row->set_index(0);
  row->set_value("候補");
  Output expected;
  *expected.mutable_candidate_window() = *list;
  EXPECT_CALL_EXEC_COMMAND(*mock, VisibilityEq(true),
                           Property(&RendererCommand::output, OutputEq(expected)))
      .WillOnce(Return(true));
  handler.Update(&engine, input);
  EXPECT_THAT(*handler.last_update_output_, OutputEq(expected));
  EXPECT_CALL_EXEC_COMMAND(*mock, VisibilityEq(false),
                           Property(&RendererCommand::has_output, false))
      .WillOnce(Return(true));
  handler.Hide(&engine);
}

TEST(CandidateWindowHandlerTest, CursorFollowsCurrentColumnAndDirection) {
  IBusEngine raw = {};
  IbusEngineWrapper engine(&raw);
  auto renderer = std::make_unique<RendererMock>();
  RendererMock* mock = renderer.get();
  TestableCandidateWindowHandler handler(std::move(renderer));
  Output input;
  input.mutable_preedit()->add_segment()->set_value("非表示");
  auto* list = input.mutable_candidate_window();
  list->set_position(0);
  list->set_size(1);
  auto* row = list->add_candidate();
  row->set_index(0);
  row->set_value("候補");

  RendererCommand last;
  EXPECT_CALL(*mock, ExecCommand(IsIBusMozcRendererRequest()))
      .Times(9)
      .WillRepeatedly([&](const RendererCommand& command) {
        last = command;
        EXPECT_FALSE(command.output().has_preedit());
        return true;
      });
  handler.SetVerticalWriting(true);
  raw.cursor_area = {320, 100, 20, 1};
  handler.Update(&engine, input);
  EXPECT_THAT(last, PreeditRectangleEq(Rect(320, 100, 20, 1)));
  EXPECT_TRUE(last.application_info().composition_target().vertical_writing());
  raw.cursor_area.y = 180;
  handler.UpdateCursorRect(&engine);
  EXPECT_THAT(last, PreeditRectangleEq(Rect(320, 100, 20, 81)));
  raw.cursor_area = {300, 50, 20, 1};
  handler.UpdateCursorRect(&engine);
  EXPECT_THAT(last, PreeditRectangleEq(Rect(300, 50, 20, 1)));
  raw.cursor_area.y = 150;
  handler.Update(&engine, input);
  EXPECT_THAT(last, PreeditRectangleEq(Rect(300, 50, 20, 101)));
  handler.SetVerticalWriting(false);
  handler.UpdateCursorRect(&engine);
  EXPECT_FALSE(last.application_info().has_composition_target());
  EXPECT_THAT(last, PreeditRectangleEq(Rect(300, 150, 20, 1)));
  raw.cursor_area.x = 410;
  handler.UpdateCursorRect(&engine);
  EXPECT_THAT(last, PreeditRectangleEq(Rect(300, 150, 130, 1)));
  raw.cursor_area.x = 100;
  handler.UpdateCursorRect(&engine);
  EXPECT_THAT(last, PreeditRectangleEq(Rect(100, 150, 20, 1)));
  handler.Update(&engine, Output());
  raw.cursor_area.x = 200;
  handler.Update(&engine, input);
  EXPECT_THAT(last, PreeditRectangleEq(Rect(200, 150, 20, 1)));
}

TEST(CandidateWindowHandlerTest, InvalidExtentCannotInvertRectangle) {
  IBusEngine raw = {};
  IbusEngineWrapper engine(&raw);
  auto renderer = std::make_unique<RendererMock>();
  RendererMock* mock = renderer.get();
  TestableCandidateWindowHandler handler(std::move(renderer));
  raw.cursor_area = {INT32_MAX - 2, -100, 45, -10};
  EXPECT_CALL_EXEC_COMMAND(*mock, VisibilityEq(false),
                           PreeditRectangleEq(Rect(INT32_MAX - 2, -100, 2, 0)))
      .WillOnce(Return(true));
  handler.Update(&engine, Output());
}

TEST(CandidateWindowHandlerTest, HideTest) {
  const Rect kExpectedCursorArea(10, 20, 200, 100);

  IBusEngine ibus_engine = {};
  ibus_engine.cursor_area.x = kExpectedCursorArea.Left();
  ibus_engine.cursor_area.y = kExpectedCursorArea.Top();
  ibus_engine.cursor_area.width = kExpectedCursorArea.Width();
  ibus_engine.cursor_area.height = kExpectedCursorArea.Height();
  IbusEngineWrapper engine(&ibus_engine);

  auto renderer_mock = std::make_unique<RendererMock>();
  RendererMock* renderer_mock_ptr = renderer_mock.get();
  TestableCandidateWindowHandler candidate_window_handler(
      std::move(renderer_mock));
  EXPECT_CALL_EXEC_COMMAND(*renderer_mock_ptr, VisibilityEq(false),
                           PreeditRectangleEq(kExpectedCursorArea));
  candidate_window_handler.Hide(&engine);
}

TEST(CandidateWindowHandlerTest, ShowTest) {
  const Rect kExpectedCursorArea(10, 20, 200, 100);

  IBusEngine ibus_engine = {};
  ibus_engine.cursor_area.x = kExpectedCursorArea.Left();
  ibus_engine.cursor_area.y = kExpectedCursorArea.Top();
  ibus_engine.cursor_area.width = kExpectedCursorArea.Width();
  ibus_engine.cursor_area.height = kExpectedCursorArea.Height();
  IbusEngineWrapper engine(&ibus_engine);

  auto renderer_mock = std::make_unique<RendererMock>();
  RendererMock* renderer_mock_ptr = renderer_mock.get();
  TestableCandidateWindowHandler candidate_window_handler(
      std::move(renderer_mock));
  EXPECT_CALL_EXEC_COMMAND(*renderer_mock_ptr, VisibilityEq(true),
                           PreeditRectangleEq(kExpectedCursorArea));
  candidate_window_handler.Show(&engine);
}

}  // namespace ibus
}  // namespace mozc
