// Copyright 2026 Mozkey contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/session.h"

#include <cstdint>
#include <memory>

#include "composer/table.h"
#include "config/config_handler.h"
#include "converter/converter_mock.h"
#include "converter/segments.h"
#include "engine/engine_converter.h"
#include "engine/engine_mock.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

#if defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
namespace mozc::session {

// Only the external correction is injected. The conversion, suggestion
// choice, output, next key and session-local feedback use production code.
class SessionTestPeer {
 public:
  static void Correct(Session& s, const char* reading, const char* value) {
    ASSERT_TRUE(s.live_conversion_active_);
    ASSERT_EQ(s.live_conversion_key_, reading);
    s.zenz_live_visible_generation_ = 1;
    s.zenz_live_key_ = reading;
    s.zenz_live_value_ = value;
    s.zenz_live_mozc_value_ = s.live_conversion_value_;
    ASSERT_TRUE(s.HasVisibleZenzLiveCorrection());
    ASSERT_TRUE(s.CanRecordZenzFeedback("empty"));
  }

  static auto Feedback(Session& s) {
    return s.zenz_feedback_store_.ListEntries();
  }
};

namespace {
using ::testing::_;
using ::testing::DoAll;
using ::testing::Return;
using ::testing::SetArgPointee;

class SuggestionPageTest : public testing::TestWithTempUserProfile {
 protected:
  struct Prediction {
    const char* reading;
    const char* value;
    const char* stem = nullptr;
    const char* content = nullptr;
  };
  enum class Choice { kClick, kShiftEnter, kSelectThenEnter };
  enum class Decision { kNeutral, kAccept, kReject };
  enum class FollowUp { kNextKey, kUndo, kPrivateKey };

  void Prepare(bool live = false, int delay = 0, const char* reading = "あ",
               const Prediction* prediction = nullptr) {
    EXPECT_CALL(engine_, CreateEngineConverter).WillRepeatedly([this]() {
      return std::make_unique<engine::EngineConverter>(converter_);
    });
    session_ = std::make_unique<Session>(engine_);
    commands::Request request;
    session_->SetRequest(request);
    commands::Capability capability;
    capability.set_text_deletion(commands::Capability::DELETE_PRECEDING_TEXT);
    session_->set_client_capability(capability);
    config::Config cfg;
    config::ConfigHandler::GetDefaultConfig(&cfg);
    cfg.set_preserve_learning_on_commit_undo(false);
    if (prediction) {
      cfg.set_session_keymap(config::Config::MSIME);
      cfg.set_use_linux_session_feedback(true);
      cfg.set_use_zenz_feedback_recording(true);
      cfg.set_use_zenz_feedback_reuse(true);
    }
    cfg.set_use_live_conversion(live);
    cfg.set_live_conversion_delay_msec(delay);
    cfg.set_live_conversion_min_key_length(1);
    cfg.set_use_dictionary_suggest(true);
    cfg.set_use_history_suggest(true);
    cfg.set_use_zenz_live_correction(false);
    session_->SetConfig(cfg);
    auto table = std::make_shared<composer::Table>();
    table->InitializeWithRequestAndConfig(request, cfg);
    session_->SetTable(table);
    Segments suggestions;
    auto* segment = suggestions.add_segment();
    segment->set_key(reading);
    for (const char* value : {"ありがとう", "ありがたい"}) {
      auto* c = segment->add_candidate();
      c->key = c->content_key = reading;
      c->value = c->content_value = value;
    }
    if (prediction) {
      auto* c = segment->mutable_candidate(0);
      c->key = prediction->reading;
      c->content_key =
          prediction->stem ? prediction->stem : prediction->reading;
      c->value = prediction->value;
      c->content_value =
          prediction->content ? prediction->content : prediction->value;
    }
    EXPECT_CALL(*converter_, StartPrediction(_, _))
        .WillRepeatedly(DoAll(SetArgPointee<1>(suggestions), Return(true)));
    segment->mutable_candidate(0)->key = reading;
    segment->mutable_candidate(0)->content_key = reading;
    segment->mutable_candidate(0)->value = "亜";
    segment->mutable_candidate(0)->content_value = "亜";
    segment->mutable_candidate(1)->value = "阿";
    segment->mutable_candidate(1)->content_value = "阿";
    EXPECT_CALL(*converter_, StartConversion(_, _))
        .WillRepeatedly(DoAll(SetArgPointee<1>(suggestions), Return(true)));
  }

  void Show(bool restricted = false, const char* reading = "あ") {
    commands::Command cmd;
    auto* input = cmd.mutable_input();
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_key_code('a');
    input->mutable_key()->set_key_string(reading);
    input->mutable_context()->set_linux_session_feedback_eligible(true);
    input->mutable_context()->set_revision(47);
    input->mutable_context()->set_is_private_input(restricted);
    ASSERT_TRUE(session_->SendKey(&cmd));
    page_ = cmd.output().candidate_window();
    if (!restricted) {
      ASSERT_EQ(page_.category(), commands::SUGGESTION);
      ASSERT_FALSE(page_.has_focused_index());
      ASSERT_EQ(page_.candidate_size(), 2);
      ASSERT_EQ(page_.candidate(1).value(), "ありがたい");
      ASSERT_TRUE(page_.candidate(1).has_id());
    }
  }

  commands::Command Click() const {
    commands::Command cmd;
    auto* input = cmd.mutable_input();
    input->set_type(commands::Input::SEND_COMMAND);
    input->mutable_context()->set_revision(47);
    input->mutable_context()->set_is_private_input(false);
    auto* action = input->mutable_command();
    action->set_type(commands::SessionCommand::SUBMIT_CANDIDATE);
    action->set_id(page_.candidate(1).id());
    action->set_candidate_page_generation(page_.candidate_page_generation());
    return cmd;
  }

  void Reject(commands::Command cmd) {
    ASSERT_TRUE(session_->SendCommand(&cmd));
    EXPECT_FALSE(cmd.output().consumed());
    EXPECT_FALSE(cmd.output().has_result());
    EXPECT_FALSE(cmd.output().has_deletion_range());
    EXPECT_FALSE(cmd.output().has_callback());
    EXPECT_FALSE(cmd.output().has_candidate_window());
    EXPECT_FALSE(cmd.output().has_preedit());
  }

  void CommitAndUndo(const char* restored = "あ") {
    ASSERT_NE(page_.candidate_page_generation(), 0);
    EXPECT_CALL(*converter_, CommitSegmentValue(_, 0, _)).WillOnce(Return(true));
    EXPECT_CALL(*converter_, FinishConversion(_, _))
        .WillOnce(SetArgPointee<1>(Segments()));
    EXPECT_CALL(*converter_, RevertConversion(_)).Times(1);
    auto cmd = Click();
    ASSERT_TRUE(session_->SendCommand(&cmd));
    EXPECT_TRUE(cmd.output().consumed());
    EXPECT_EQ(cmd.output().result().value(), "ありがたい");
    EXPECT_FALSE(cmd.output().has_callback());
    Reject(Click());
    cmd.Clear();
    ASSERT_TRUE(session_->Undo(&cmd));
    EXPECT_TRUE(cmd.output().has_deletion_range());
    ASSERT_GT(cmd.output().preedit().segment_size(), 0);
    EXPECT_EQ(cmd.output().preedit().segment(0).value(), restored);
    Reject(Click());
  }

  void Compare(const char* reading, const char* corrected,
               const Prediction& prediction, Decision expected,
               Choice choice = Choice::kClick,
               FollowUp follow_up = FollowUp::kNextKey) {
    Prepare(true, 0, reading, &prediction);
    ASSERT_NO_FATAL_FAILURE(Show(false, reading));
    ASSERT_NO_FATAL_FAILURE(
        SessionTestPeer::Correct(*session_, reading, corrected));
    EXPECT_CALL(*converter_, CommitSegmentValue(_, 0, _)).WillOnce(Return(true));
    EXPECT_CALL(*converter_, FinishConversion(_, _))
        .WillOnce(SetArgPointee<1>(Segments()));
    auto cmd = Click();
    if (choice == Choice::kSelectThenEnter) {
      auto* action = cmd.mutable_input()->mutable_command();
      action->set_type(commands::SessionCommand::SELECT_CANDIDATE);
      action->clear_candidate_page_generation();
      action->set_id(page_.candidate(0).id());
      ASSERT_TRUE(session_->SendCommand(&cmd));
      ASSERT_FALSE(cmd.output().has_result());
      ASSERT_TRUE(SessionTestPeer::Feedback(*session_).empty());
      cmd = Click();
    }
    if (choice != Choice::kClick) {
      auto* input = cmd.mutable_input();
      input->clear_command();
      input->set_type(commands::Input::SEND_KEY);
      input->mutable_context()->set_linux_session_feedback_eligible(true);
      input->mutable_key()->set_special_key(commands::KeyEvent::ENTER);
      if (choice == Choice::kShiftEnter) {
        input->mutable_key()->add_modifier_keys(commands::KeyEvent::SHIFT);
      }
      ASSERT_TRUE(session_->SendKey(&cmd));
    } else {
      cmd.mutable_input()->mutable_command()->set_id(page_.candidate(0).id());
      ASSERT_TRUE(session_->SendCommand(&cmd));
    }
    ASSERT_EQ(cmd.output().result().value(), prediction.value);
    ASSERT_TRUE(SessionTestPeer::Feedback(*session_).empty());
    if (follow_up == FollowUp::kUndo) {
      EXPECT_CALL(*converter_, RevertConversion(_)).Times(1);
      cmd.Clear();
      ASSERT_TRUE(session_->Undo(&cmd));
      ASSERT_TRUE(cmd.output().has_deletion_range());
    }
    // Close the reversible decision or revoke its input scope.
    cmd.Clear();
    auto* in = cmd.mutable_input();
    in->set_type(commands::Input::SEND_KEY);
    in->mutable_context()->set_revision(47);
    in->mutable_context()->set_is_private_input(
        follow_up == FollowUp::kPrivateKey);
    in->mutable_context()->set_linux_session_feedback_eligible(
        follow_up != FollowUp::kPrivateKey);
    in->mutable_key()->set_key_code('i');
    in->mutable_key()->set_key_string("い");
    ASSERT_TRUE(session_->SendKey(&cmd));
    const auto entries = SessionTestPeer::Feedback(*session_);
    if (expected == Decision::kNeutral) {
      EXPECT_TRUE(entries.empty());
      return;
    }
    ASSERT_EQ(entries.size(), 1);
    EXPECT_EQ(entries.front().key, reading);
    EXPECT_EQ(entries.front().value, corrected);
    EXPECT_EQ(entries.front().accepted_count, expected == Decision::kAccept);
    EXPECT_EQ(entries.front().rejected_count, expected == Decision::kReject);
  }

  MockEngine engine_;
  std::shared_ptr<MockConverter> converter_ = std::make_shared<MockConverter>();
  std::unique_ptr<Session> session_;
  commands::CandidateWindow page_;
};

TEST_F(SuggestionPageTest, PredictionExtensionIsNotRejection) {
  Compare("あ", "唖", {"ありがとう", "ありがとう"}, Decision::kNeutral);
}

TEST_F(SuggestionPageTest, PredictionExtensionIsNotAcceptance) {
  Compare("あ", "愛", {"あい", "愛"}, Decision::kNeutral);
}

TEST_F(SuggestionPageTest, ContentKeyCannotHideAnUntypedSuffix) {
  Compare("あ", "唖", {"あう", "合う", "あ", "合"}, Decision::kNeutral);
}

TEST_F(SuggestionPageTest, KeyboardPredictionIsAlsoNeutral) {
  Compare("あ", "唖", {"ありがとう", "ありがとう"}, Decision::kNeutral,
          Choice::kShiftEnter);
}

TEST_F(SuggestionPageTest, FocusedPredictionCannotRateShorterReading) {
  Compare("あ", "唖", {"あう", "合う", "あ", "合"}, Decision::kNeutral,
          Choice::kSelectThenEnter);
}

TEST_F(SuggestionPageTest, FocusedPredictionSameReadingCountsOnce) {
  Compare("あう", "会う", {"あう", "合う", "あ", "合"}, Decision::kReject,
          Choice::kSelectThenEnter);
}

TEST_F(SuggestionPageTest, SameReadingChoiceCountsOnce) {
  Compare("あう", "会う", {"あう", "合う", "あ", "合"}, Decision::kReject);
}

TEST_F(SuggestionPageTest, IdenticalFullReadingAndValueCountsOnce) {
  Compare("あう", "会う", {"あう", "会う", "あ", "会"}, Decision::kAccept,
          Choice::kShiftEnter);
}

TEST_F(SuggestionPageTest, UndoVoidsSameReadingChoice) {
  Compare("あう", "会う", {"あう", "合う", "あ", "合"}, Decision::kNeutral,
          Choice::kClick, FollowUp::kUndo);
}

TEST_F(SuggestionPageTest, PrivacyEndsUnconfirmedComparison) {
  Compare("あう", "会う", {"あう", "合う", "あ", "合"}, Decision::kNeutral,
          Choice::kShiftEnter, FollowUp::kPrivateKey);
}

TEST_F(SuggestionPageTest, StaleAndUnownedRowsCannotEdit) {
  Prepare();
  ASSERT_NO_FATAL_FAILURE(Show());
  EXPECT_CALL(*converter_, CommitSegmentValue(_, _, _)).Times(0);
  auto cmd = Click();
  cmd.mutable_input()->mutable_command()->set_candidate_page_generation(
      page_.candidate_page_generation() ^ 1);
  Reject(cmd);
  cmd = Click();
  cmd.mutable_input()->mutable_command()->set_id(12345);
  Reject(cmd);
  cmd = Click();
  cmd.mutable_input()->mutable_command()->set_candidate_page_generation(0);
  Reject(cmd);
  cmd = Click();
  cmd.mutable_input()->mutable_context()->set_revision(48);
  Reject(cmd);
  cmd = Click();
  cmd.mutable_input()->mutable_context()->clear_is_private_input();
  Reject(cmd);
  cmd = Click();
  cmd.mutable_input()->mutable_context()->set_is_private_input(true);
  Reject(cmd);
  Reject(Click());
}

TEST_F(SuggestionPageTest, CurrentRowUsesVisibleOwnerAndUndo) {
  Prepare();
  ASSERT_NO_FATAL_FAILURE(Show());
  CommitAndUndo();
}

TEST_F(SuggestionPageTest, LiveRowCannotResolveAgainstHiddenConversion) {
  Prepare(true);
  ASSERT_NO_FATAL_FAILURE(Show());
  CommitAndUndo("亜");
}

TEST_F(SuggestionPageTest, PendingLiveRowSurvivesPreviewOnly) {
  Prepare(true, 500);
  ASSERT_NO_FATAL_FAILURE(Show());
  commands::Command key;
  key.mutable_input()->set_type(commands::Input::TEST_SEND_KEY);
  key.mutable_input()->mutable_key()->set_key_code('i');
  ASSERT_TRUE(session_->TestSendKey(&key));
  EXPECT_FALSE(key.output().candidate_window().has_candidate_page_generation());
  CommitAndUndo();
}

TEST_F(SuggestionPageTest, IdenticalNewListCannotReuseOldClick) {
  Prepare();
  ASSERT_NO_FATAL_FAILURE(Show());
  auto old = Click();
  commands::Command cancel;
  cancel.mutable_input()->set_type(commands::Input::SEND_COMMAND);
  cancel.mutable_input()->mutable_command()->set_type(
      commands::SessionCommand::RESET_CONTEXT);
  ASSERT_TRUE(session_->SendCommand(&cancel));
  ASSERT_NO_FATAL_FAILURE(Show());
  EXPECT_EQ(old.input().command().id(), page_.candidate(1).id());
  EXPECT_NE(old.input().command().candidate_page_generation(),
            page_.candidate_page_generation());
  Reject(old);
  CommitAndUndo();
}

TEST_F(SuggestionPageTest, PrivateInputDoesNotOfferCommit) {
  Prepare();
  Show(true);
  EXPECT_FALSE(page_.has_candidate_page_generation());
}

}  // namespace
}  // namespace mozc::session
#endif
