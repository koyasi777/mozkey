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

#include "unix/ibus/mozc_engine.h"

#include <sys/socket.h>
#include <unistd.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "client/client_mock.h"
#include "protocol/commands.pb.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/renderer_mock.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/test_peer.h"
#include "unix/ibus/ibus_config.h"
#include "unix/ibus/ibus_wrapper.h"

namespace mozc {
namespace ibus {

class MozcEngineTestPeer : public ::mozc::testing::TestPeer<MozcEngine> {
 public:
  explicit MozcEngineTestPeer(MozcEngine& engine)
      : testing::TestPeer<MozcEngine>(engine) {}

  PEER_METHOD(LaunchTool);
  PEER_METHOD(RendererCandidateClicked);
  PEER_METHOD(UpdateAll);
  PEER_VARIABLE(delayed_commands_);
  PEER_VARIABLE(surrounding_);
  PEER_VARIABLE(focus_request_);
  PEER_VARIABLE(japanese_labels_);
  PEER_VARIABLE(use_mozc_candidate_window_);

  static std::unique_ptr<MozcEngine> Create(
      std::unique_ptr<client::ClientInterface> client,
      std::unique_ptr<renderer::RendererInterface> candidate_renderer) {
    return std::unique_ptr<MozcEngine>(new MozcEngine(
        std::move(client),
        "active_on_launch: true mozc_renderer { enabled: false }",
        std::move(candidate_renderer)));
  }
};

namespace {

bool CallCanUseMozcCandidateWindow(
    const std::string& text_proto,
    const absl::flat_hash_map<std::string, std::string>& env) {
  IbusConfig ibus_config;
  EXPECT_TRUE(ibus_config.LoadConfig(text_proto));
  return CanUseMozcCandidateWindow(ibus_config, env);
}

}  // namespace

using ::testing::_;
using ::testing::Return;

class LaunchToolTest : public ::testing::Test {
 public:
  LaunchToolTest() = default;
  LaunchToolTest(const LaunchToolTest&) = delete;
  LaunchToolTest& operator=(const LaunchToolTest&) = delete;

 protected:
  void SetUp() override {
    auto mock = std::make_unique<::testing::NiceMock<client::ClientMock>>();
    mock_ = mock.get();
    ON_CALL(*mock_, SendCommandWithContext(_, _, _))
        .WillByDefault(Return(true));
    ON_CALL(*mock_, GetConfig(_)).WillByDefault(Return(true));
    auto display =
        std::make_unique<::testing::NiceMock<renderer::RendererMock>>();
    display_ = display.get();
    mozc_engine_ = MozcEngineTestPeer::Create(std::move(mock),
                                              std::move(display));
  }

  void TearDown() override { mozc_engine_.reset(); }

  MozcEngineTestPeer mozc_engine_peer() {
    return MozcEngineTestPeer(*mozc_engine_);
  }

  client::ClientMock* mock_;
  renderer::RendererMock* display_;
  std::unique_ptr<MozcEngine> mozc_engine_;
};

TEST_F(LaunchToolTest, LaunchToolTest) {
  commands::Output output;

  // Launch config dialog
  output.set_launch_tool_mode(commands::Output::CONFIG_DIALOG);
  EXPECT_CALL(*mock_, LaunchToolWithProtoBuf(_)).WillOnce(Return(true));
  EXPECT_TRUE(mozc_engine_peer().LaunchTool(output));

  // Launch dictionary tool
  output.set_launch_tool_mode(commands::Output::DICTIONARY_TOOL);
  EXPECT_CALL(*mock_, LaunchToolWithProtoBuf(_)).WillOnce(Return(true));
  EXPECT_TRUE(mozc_engine_peer().LaunchTool(output));

  // Launch word register dialog
  output.set_launch_tool_mode(commands::Output::WORD_REGISTER_DIALOG);
  EXPECT_CALL(*mock_, LaunchToolWithProtoBuf(_)).WillOnce(Return(true));
  EXPECT_TRUE(mozc_engine_peer().LaunchTool(output));

  // Launch no tool(means do nothing)
  output.set_launch_tool_mode(commands::Output::NO_TOOL);
  EXPECT_CALL(*mock_, LaunchToolWithProtoBuf(_)).WillOnce(Return(false));
  EXPECT_FALSE(mozc_engine_peer().LaunchTool(output));

  // Something occurring in client::Client::LaunchTool
  output.set_launch_tool_mode(commands::Output::CONFIG_DIALOG);
  EXPECT_CALL(*mock_, LaunchToolWithProtoBuf(_)).WillOnce(Return(false));
  EXPECT_FALSE(mozc_engine_peer().LaunchTool(output));
}

// The socket pair transports real IBus GObject signals without accessing the
// desktop's bus, settings, or Mozkey server. Both IPC clients are mocked.
class IBusInputTest : public LaunchToolTest {
 protected:
  void SetUp() override {
    ibus_init();
    LaunchToolTest::SetUp();
    int pair[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    peer_ = pair[1];
    GSocket* socket = g_socket_new_from_fd(pair[0], nullptr);
    ASSERT_NE(socket, nullptr);
    GSocketConnection* stream =
        g_socket_connection_factory_create_connection(socket);
    g_object_unref(socket);
    connection_ = g_dbus_connection_new_sync(G_IO_STREAM(stream), nullptr,
                                             G_DBUS_CONNECTION_FLAGS_NONE,
                                             nullptr, nullptr, nullptr);
    g_object_unref(stream);
    ASSERT_NE(connection_, nullptr);
    messages_ = g_async_queue_new_full(g_object_unref);
    filter_id_ = g_dbus_connection_add_filter(
        connection_,
        [](GDBusConnection*, GDBusMessage* message, gboolean incoming,
           gpointer data) {
          if (!incoming && g_dbus_message_get_message_type(message) ==
                               G_DBUS_MESSAGE_TYPE_METHOD_CALL &&
              g_str_equal(g_dbus_message_get_member(message), "Ping")) {
            g_async_queue_push(static_cast<GAsyncQueue*>(data),
                               g_object_ref(message));
          }
          if (!incoming && g_dbus_message_get_message_type(message) ==
                               G_DBUS_MESSAGE_TYPE_SIGNAL) {
            const char* name = g_dbus_message_get_member(message);
            if (g_str_equal(name, "RequireSurroundingText") ||
                g_str_equal(name, "RegisterProperties") ||
                g_str_equal(name, "UpdateLookupTable") ||
                g_str_equal(name, "UpdatePreeditText") ||
                g_str_equal(name, "HidePreeditText") ||
                g_str_equal(name, "DeleteSurroundingText") ||
                g_str_equal(name, "CommitText") ||
                g_str_equal(name, "UpdateAuxiliaryText") ||
                g_str_equal(name, "HideAuxiliaryText")) {
              g_async_queue_push(static_cast<GAsyncQueue*>(data),
                                 g_object_ref(message));
            }
          }
          return message;
        },
        g_async_queue_ref(messages_),
        [](gpointer data) {
          g_async_queue_unref(static_cast<GAsyncQueue*>(data));
        });
    IBusEngine* object =
        ibus_engine_new("mozkey-jp", "/org/mozkey/Test", connection_);
    ASSERT_NE(object, nullptr);
    if (g_object_is_floating(object)) g_object_ref_sink(object);
    object->client_capabilities = IBUS_CAP_SURROUNDING_TEXT;
    wrapper_ = std::make_unique<IbusEngineWrapper>(object);
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  }

  void TearDown() override {
    LaunchToolTest::TearDown();
    if (wrapper_) g_object_unref(wrapper_->GetEngine());
    if (connection_) {
      g_dbus_connection_remove_filter(connection_, filter_id_);
      g_async_queue_unref(messages_);
      g_dbus_connection_close_sync(connection_, nullptr, nullptr);
      g_object_unref(connection_);
    }
    if (peer_ >= 0) close(peer_);
  }

  std::vector<std::string> PanelAndDocumentSignals() {
    EXPECT_TRUE(g_dbus_connection_flush_sync(connection_, nullptr, nullptr));
    std::vector<std::string> edits;
    while (auto* message =
               static_cast<GDBusMessage*>(g_async_queue_try_pop(messages_))) {
      const char* name = g_dbus_message_get_member(message);
      if (g_str_equal(name, "Ping")) {
        EXPECT_STREQ(g_dbus_message_get_destination(message), IBUS_SERVICE_IBUS);
        EXPECT_STREQ(g_dbus_message_get_interface(message), IBUS_INTERFACE_IBUS);
        EXPECT_STREQ(g_dbus_message_get_path(message), IBUS_PATH_IBUS);
        GVariant* value = nullptr;
        g_variant_get(g_dbus_message_get_body(message), "(v)", &value);
        EXPECT_FALSE(g_variant_get_boolean(value));
        g_variant_unref(value);
        calls_.push_back(g_dbus_message_get_serial(message));
      } else if (g_str_equal(name, "RequireSurroundingText")) {
        ++requests_;
      } else if (g_str_equal(name, "RegisterProperties")) {
        GVariant* variant = nullptr;
        g_variant_get(g_dbus_message_get_body(message), "(v)", &variant);
        auto* root = IBUS_PROP_LIST(ibus_serializable_deserialize(variant));
        keys_.clear();
        writing_.clear();
        manual_.clear();
        for (guint i = 0; auto* prop = ibus_prop_list_get(root, i); ++i) {
          if (g_str_has_prefix(ibus_property_get_key(prop), "MozkeyManual.")) {
            EXPECT_TRUE(manual_.empty());
            manual_ = ibus_property_get_key(prop);
          }
          if (g_str_has_prefix(ibus_property_get_key(prop), "MozkeyVertical.")) {
            EXPECT_TRUE(writing_.empty());
            writing_ = ibus_property_get_key(prop);
            vertical_checked_ = ibus_property_get_state(prop) == PROP_STATE_CHECKED;
          }
          if (!g_str_equal(ibus_property_get_key(prop), "MozkeyCandidate")) {
            continue;
          }
          auto* list = ibus_property_get_sub_props(prop);
          for (guint j = 0; auto* item = ibus_prop_list_get(list, j); ++j) {
            keys_.emplace_back(ibus_property_get_key(item));
          }
        }
        g_object_unref(root);
        g_variant_unref(variant);
      } else if (g_str_equal(name, "UpdateLookupTable")) {
        GVariant* variant = nullptr;
        gboolean visible;
        g_variant_get(g_dbus_message_get_body(message), "(vb)", &variant,
                      &visible);
        auto* table = IBUS_LOOKUP_TABLE(ibus_serializable_deserialize(variant));
        rows_.clear();
        for (guint i = 0; i < ibus_lookup_table_get_number_of_candidates(table);
             ++i) {
          auto* label = ibus_lookup_table_get_label(table, i);
          auto* text = ibus_lookup_table_get_candidate(table, i);
          rows_.emplace_back(label ? ibus_text_get_text(label) : "",
                             ibus_text_get_text(text));
        }
        g_object_unref(table);
        g_variant_unref(variant);
      } else if (g_str_equal(name, "UpdatePreeditText")) {
        GVariant* variant = nullptr;
        guint cursor;
        gboolean visible;
        guint mode;
        g_variant_get(g_dbus_message_get_body(message), "(vubu)", &variant,
                      &cursor, &visible, &mode);
        auto* text = IBUS_TEXT(ibus_serializable_deserialize(variant));
        const std::string value = ibus_text_get_text(text);
        EXPECT_EQ(visible != 0, !value.empty());
        EXPECT_EQ(mode, static_cast<guint>(visible ? IBUS_ENGINE_PREEDIT_COMMIT
                                                   : IBUS_ENGINE_PREEDIT_CLEAR));
        last_preedit_cursor_ = cursor;
        preedits_.push_back(visible ? value : "clear");
        colors_.clear();
        if (auto* attrs = ibus_text_get_attributes(text)) {
          for (guint i = 0; auto* attr = ibus_attr_list_get(attrs, i); ++i) {
            auto type = ibus_attribute_get_attr_type(attr);
            if (type == IBUS_ATTR_TYPE_UNDERLINE) continue;
            colors_.push_back({type, ibus_attribute_get_value(attr),
                               ibus_attribute_get_start_index(attr),
                               ibus_attribute_get_end_index(attr)});
          }
        }
        g_object_unref(text);
        g_variant_unref(variant);
      } else if (g_str_equal(name, "HidePreeditText")) {
        preedits_.push_back("hide");
      } else if (g_str_equal(name, "CommitText")) {
        edits.push_back("commit");
      } else if (g_str_equal(name, "HideAuxiliaryText")) {
        edits.push_back("hide");
      } else if (g_str_equal(name, "UpdateAuxiliaryText")) {
        GVariant* variant = nullptr;
        gboolean visible;
        g_variant_get(g_dbus_message_get_body(message), "(vb)", &variant,
                      &visible);
        EXPECT_TRUE(visible);
        auto* text = IBUS_TEXT(ibus_serializable_deserialize(variant));
        edits.push_back(std::string("aux ") + ibus_text_get_text(text));
        g_object_unref(text);
        g_variant_unref(variant);
      } else {
        gint offset;
        guint length;
        g_variant_get(g_dbus_message_get_body(message), "(iu)", &offset,
                      &length);
        edits.push_back("delete " + std::to_string(offset) + " " +
                        std::to_string(length));
      }
      g_object_unref(message);
    }
    return edits;
  }

  std::vector<std::string> TakePreeditSignals() {
    PanelAndDocumentSignals();
    return std::exchange(preedits_, {});
  }

  static commands::Output Kana() {
    commands::Output output;
    output.set_consumed(true);
    auto* preedit = output.mutable_preedit();
    preedit->set_cursor(1);
    auto* segment = preedit->add_segment();
    segment->set_value("あ");
    segment->set_value_length(1);
    segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
    return output;
  }

  void ShowKana() { mozc_engine_peer().UpdateAll(wrapper_.get(), Kana()); }

  std::string ComposingSignal() {
    return mozc_engine_peer().japanese_labels_() ? "aux 入力中" : "aux Composing";
  }

  int TakeRequests() {
    PanelAndDocumentSignals();
    return std::exchange(requests_, 0);
  }

  // Reply over the other end of the socket. Deliberately choose ordering,
  // including a reply from a focus that has already been retired.
  void ReplyToFocus(size_t index, bool success = true) {
    PanelAndDocumentSignals();
    ASSERT_LT(index, calls_.size());
    auto* reply = g_dbus_message_new();
    g_dbus_message_set_serial(reply, index + 1);
    g_dbus_message_set_reply_serial(reply, calls_[index]);
    if (success) {
      g_dbus_message_set_message_type(reply, G_DBUS_MESSAGE_TYPE_METHOD_RETURN);
      g_dbus_message_set_body(reply,
                              g_variant_new("(v)", g_variant_new_boolean(FALSE)));
    } else {
      g_dbus_message_set_message_type(reply, G_DBUS_MESSAGE_TYPE_ERROR);
      g_dbus_message_set_error_name(reply,
                                    "org.freedesktop.DBus.Error.UnknownMethod");
      g_dbus_message_set_body(reply, g_variant_new("(s)", "unsupported"));
    }
    gsize size = 0;
    auto* bytes = g_dbus_message_to_blob(reply, &size,
                                         G_DBUS_CAPABILITY_FLAGS_NONE, nullptr);
    g_object_unref(reply);
    ASSERT_NE(bytes, nullptr);
    EXPECT_EQ(write(peer_, bytes, size), static_cast<ssize_t>(size));
    g_free(bytes);
  }

  void DrainFocus() {
    const auto deadline = g_get_monotonic_time() + G_TIME_SPAN_SECOND;
    while (mozc_engine_peer().focus_request_() &&
           g_get_monotonic_time() < deadline) {
      g_main_context_iteration(nullptr, FALSE);
      g_usleep(1000);
    }
    EXPECT_FALSE(mozc_engine_peer().focus_request_());
  }

  std::vector<guint32> calls_;
  int requests_ = 0;
  struct Color {
    guint type, rgb, start, end;
    bool operator==(const Color&) const = default;
  };
  std::vector<Color> colors_;
  std::vector<std::string> keys_;
  std::string manual_;
  std::string writing_;
  bool vertical_checked_ = false;
  guint last_preedit_cursor_ = 0;
  std::vector<std::string> preedits_;
  std::vector<std::pair<std::string, std::string>> rows_;

  void ExpectRefusal() {
    EXPECT_EQ(PanelAndDocumentSignals(),
              std::vector<std::string>{
                  "aux Selection unavailable. Press Enter or Esc to dismiss."});
  }

  void EnableRetainedPanel() {
    EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
      config->set_linux_panel_reconversion(true);
      config->set_show_conversion_status_indicator(false);
      return true;
    });
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    TakePreeditSignals();
  }

  void Snapshot(const char* value, uint cursor, uint anchor) {
    IBusText* text = ibus_text_new_from_string(value);
    mozc_engine_->SetSurroundingText(wrapper_.get(), text, cursor, anchor);
    g_object_unref(text);
  }

  void CheckPhysicalUndo(bool moved, bool selected_first = false) {
    Snapshot("𠮷田と", 3, 3);
    using Cmd = commands::SessionCommand;
    commands::Output commit;
    commit.mutable_result()->set_type(commands::Result::STRING);
    commit.mutable_result()->set_value("𠮷田");
    mozc_engine_peer().UpdateAll(wrapper_.get(), commit);
    ASSERT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
    Snapshot("𠮷田と𠮷田", 5, selected_first ? 3 : 5);
    // Mouse movement before the next physical key, outside either RPC.
    const uint cursor = moved ? 2 : 5;
    Snapshot("𠮷田と𠮷田", cursor, cursor);
    EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
        .WillOnce([](const auto&, const auto&, commands::Output* out) {
          out->set_consumed(true);
          out->mutable_callback()->mutable_session_command()->set_type(
              Cmd::UNDO);
          return true;
        });
    EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
        .WillRepeatedly([moved](const Cmd& cmd, const auto&,
                                commands::Output* out) {
          EXPECT_FALSE(moved) << "Undo must not reach the server after a move";
          EXPECT_EQ(cmd.type(), Cmd::UNDO);
          out->mutable_deletion_range()->set_offset(-2);
          out->mutable_deletion_range()->set_length(2);
          return true;
        });
    ASSERT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_BackSpace,
                                              14, IBUS_CONTROL_MASK));
    if (moved) {
      EXPECT_TRUE(PanelAndDocumentSignals().empty());
    } else {
      EXPECT_EQ(PanelAndDocumentSignals(),
                std::vector<std::string>{"delete -2 2"});
    }
  }

  void DrainTimers() {
    const auto deadline = g_get_monotonic_time() + G_TIME_SPAN_SECOND;
    while (mozc_engine_peer().delayed_commands_().pending_count() &&
           g_get_monotonic_time() < deadline) {
      g_main_context_iteration(nullptr, FALSE);
      g_usleep(1000);
    }
    EXPECT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 0);
  }

  void QueueResume(const char* commit = nullptr) {
    commands::Output pending;
    if (commit) {
      pending.mutable_result()->set_type(commands::Result::STRING);
      pending.mutable_result()->set_value(commit);
    }
    auto* cmd = pending.mutable_callback()->mutable_session_command();
    cmd->set_type(commands::SessionCommand::RESUME_COMMAND_SEQUENCE);
    cmd->set_command_sequence_generation(7);
    mozc_engine_peer().UpdateAll(wrapper_.get(), pending);
    ASSERT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 1);
  }

  void RunResume() {
    QueueResume();
    DrainTimers();
  }

  commands::Context Key() {
    commands::Context context;
    EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
        .WillOnce([&](const auto&, const commands::Context& supplied,
                      commands::Output* output) {
          context = supplied;
          output->set_consumed(true);
          return true;
        });
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
    return context;
  }

  std::unique_ptr<IbusEngineWrapper> wrapper_;
  GDBusConnection* connection_ = nullptr;
  GAsyncQueue* messages_ = nullptr;
  guint filter_id_ = 0;
  int peer_ = -1;
};

TEST_F(IBusInputTest, ModeFocusWaitsForHandoffAndExpiresWithoutEditing) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* cfg) {
    cfg->set_use_mode_indicator_on_focus(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ReplyToFocus(1);
  DrainFocus();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{
      mozc_engine_peer().japanese_labels_() ? "aux ひらがな" : "aux Hiragana"});
  const auto deadline = g_get_monotonic_time() + 2 * G_TIME_SPAN_SECOND;
  std::vector<std::string> events;
  while (events.empty() && g_get_monotonic_time() < deadline) {
    g_main_context_iteration(nullptr, FALSE);
    events = PanelAndDocumentSignals();
    g_usleep(5000);
  }
  EXPECT_EQ(events, std::vector<std::string>{"hide"});
  EXPECT_TRUE(TakePreeditSignals().empty());
}

TEST_F(IBusInputTest, FocusNoticeSurvivesInitialEnableForThisHandoff) {
  EXPECT_CALL(*mock_, GetConfig(_)).Times(2).WillRepeatedly([](config::Config* cfg) {
    cfg->set_use_mode_indicator_on_focus(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  mozc_engine_->Enable(wrapper_.get());
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ReplyToFocus(1);
  DrainFocus();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{
      mozc_engine_peer().japanese_labels_() ? "aux ひらがな" : "aux Hiragana"});
  Snapshot("", 0, 0);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  mozc_engine_->FocusOut(wrapper_.get());
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(IBusInputTest, ModeFocusCannotReplaceAnActiveReading) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* cfg) {
    cfg->set_use_mode_indicator_on_focus(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  ShowKana();
  PanelAndDocumentSignals();
  ReplyToFocus(1);
  DrainFocus();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, ModeFocusAndSwitchAreIndependentlyConfigurable) {
  for (const bool master : {false, true}) {
    EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([master](config::Config* cfg) {
      cfg->set_use_mode_indicator(master);
      cfg->set_use_mode_indicator_on_focus(false);
      return true;
    });
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    PanelAndDocumentSignals();
    Snapshot("", 0, 0);
    EXPECT_TRUE(PanelAndDocumentSignals().empty());
    commands::Output out;
    out.set_consumed(true);
    auto* status = out.mutable_status();
    status->set_activated(true);
    status->set_mode(master ? commands::HALF_ASCII : commands::FULL_KATAKANA);
    mozc_engine_peer().UpdateAll(wrapper_.get(), out);
    const auto events = PanelAndDocumentSignals();
    if (master) {
      EXPECT_EQ(events, std::vector<std::string>{
          mozc_engine_peer().japanese_labels_() ? "aux 半角英数" : "aux Latin"});
    } else {
      EXPECT_TRUE(events.empty());
    }
  }
}

TEST_F(IBusInputTest, NoModeNoticeForSensitiveOrSelectedFields) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* cfg) {
    cfg->set_use_mode_indicator_on_focus(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  Snapshot("春", 0, 1);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  commands::Output out;
  out.set_consumed(true);
  out.mutable_status()->set_mode(commands::FULL_ASCII);
  mozc_engine_peer().UpdateAll(wrapper_.get(), out);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, RomajiKeySwitchIsLocalAndDoesNotEditTheReading) {
  EXPECT_CALL(*mock_, GetConfig(_)).Times(2).WillRepeatedly([](config::Config* c) {
    c->set_use_keyboard_to_change_preedit_method(true);
    return true;
  });
  const auto press = [&](uint key) {
    const bool consumed = mozc_engine_->ProcessKeyEvent(wrapper_.get(), key, 0, 0);
    EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(
        wrapper_.get(), key, 0, IBUS_RELEASE_MASK));
    return consumed;
  };
  for (const bool first : {true, false}) {
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
        .WillOnce([first](const auto& key, const auto&, commands::Output* out) {
          EXPECT_EQ(key.key_string(), first ? "は" : "");
          out->set_consumed(true);
          return true;
        });
    if (first) {
      EXPECT_TRUE(press(IBUS_Romaji));
    }
    EXPECT_TRUE(press('f'));
    ShowKana();
    EXPECT_FALSE(press(IBUS_Romaji));
  }
}

TEST_F(IBusInputTest, RomanYenIsChosenOnEachFocus) {
  using C = config::Config;
  for (auto yen : {C::BACKSLASH, C::YEN_SIGN}) {
    EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([yen](C* cfg) {
      cfg->set_preedit_method(C::ROMAN);
      cfg->set_yen_sign_character(yen);
      return true;
    });
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
        .Times(yen == C::BACKSLASH ? 1 : 0)
        .WillRepeatedly([](const auto& key, const auto&, commands::Output* out) {
          EXPECT_EQ(key.key_code(), '\\');
          out->set_consumed(true);
          return true;
        });
    EXPECT_EQ(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_yen, 124, 0),
              yen == C::BACKSLASH);
    EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(
        wrapper_.get(), IBUS_yen, 124, IBUS_RELEASE_MASK));
  }
}

TEST_F(IBusInputTest, KanaLayoutIsChosenOnEachFocus) {
  const auto check = [&](config::Config::LinuxKanaLayout layout,
                         const char* expected) {
    EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([layout](config::Config* cfg) {
      cfg->set_preedit_method(config::Config::KANA);
      cfg->set_linux_kana_layout(layout);
      return true;
    });
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
        .WillOnce([expected](const auto& key, const auto&, commands::Output* out) {
          EXPECT_EQ(key.key_string(), expected);
          out->set_consumed(true);
          return true;
        });
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), '[', 26, 0));
    EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(
        wrapper_.get(), '[', 26, IBUS_RELEASE_MASK));
  };
  check(config::Config::LINUX_KANA_US, "゛");
  check(config::Config::LINUX_KANA_JP, "゜");
  check(config::Config::LINUX_KANA_AUTO, "゜");
  check(config::Config::LINUX_KANA_POSITION_JP, "゛");
  check(config::Config::LINUX_KANA_POSITION_US, "゛");
  check(config::Config::LINUX_KANA_JP, "゜");
}

TEST_F(IBusInputTest, PositionalKanaOnCzechDigitRow) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* cfg) {
    cfg->set_preedit_method(config::Config::KANA);
    cfg->set_linux_kana_layout(config::Config::LINUX_KANA_POSITION_JP);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([](const auto& key, const auto&, commands::Output* output) {
        EXPECT_EQ(key.key_string(), "ふ");
        EXPECT_EQ(key.key_code(), 0x11bu);
        output->set_consumed(true);
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_ecaron, 3, 0));
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(
      wrapper_.get(), IBUS_KEY_ecaron, 3, IBUS_RELEASE_MASK));
}

TEST_F(IBusInputTest, NativeKanaUsesTheConfiguredMethod) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* cfg) {
    cfg->set_preedit_method(config::Config::KANA);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  const auto check = [&](uint sym, uint scalar, const char* text) {
    EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
        .WillOnce([=](const auto& key, const auto&, commands::Output* output) {
          EXPECT_EQ(key.key_string(), text);
          EXPECT_EQ(key.key_code(), scalar);
          EXPECT_EQ(key.modifier_keys_size(), 0);
          output->set_consumed(true);
          return true;
        });
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), sym, 10,
                                             IBUS_SHIFT_MASK));
    EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(
        wrapper_.get(), sym, 10, IBUS_SHIFT_MASK | IBUS_RELEASE_MASK));
  };
  check(IBUS_kana_yo, U'ょ', "ょ");
  check(0x010030ee, U'ゎ', "ゎ");
  check(0x010030f0, U'ゐ', "ゐ");
  check(0x01003095, U'ゕ', "ゕ");
}

TEST_F(IBusInputTest, IdleFocusAndResetDoNotStartAnEmptyPreedit) {
  // Some clients treat even an empty preedit as a request to replace the
  // current selection. None of these operations began a composition.
  mozc_engine_->Reset(wrapper_.get());
  Key();
  mozc_engine_->FocusOut(wrapper_.get());
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  EXPECT_TRUE(TakePreeditSignals().empty());
}

TEST_F(IBusInputTest, ClearExactlyOnceAfterVisibleComposition) {
  TakePreeditSignals();
  ShowKana();
  mozc_engine_->Reset(wrapper_.get());
  mozc_engine_->Reset(wrapper_.get());
  mozc_engine_->FocusOut(wrapper_.get());
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  EXPECT_EQ(TakePreeditSignals(),
            (std::vector<std::string>{"あ", "clear"}));
  ShowKana();
  commands::Output done;
  done.mutable_result()->set_type(commands::Result::STRING);
  done.mutable_result()->set_value("あ");
  mozc_engine_peer().UpdateAll(wrapper_.get(), done);
  EXPECT_EQ(PanelAndDocumentSignals(),
            (std::vector<std::string>{ComposingSignal(), "commit", "hide"}));
  EXPECT_EQ(TakePreeditSignals(),
            (std::vector<std::string>{"あ", "clear"}));
}

TEST_F(IBusInputTest, EmptySegmentsNeverRequestVisiblePreedit) {
  TakePreeditSignals();
  commands::Output empty;
  empty.mutable_preedit()->add_segment()->set_value("");
  mozc_engine_peer().UpdateAll(wrapper_.get(), empty);
  EXPECT_TRUE(TakePreeditSignals().empty());
  ShowKana();
  mozc_engine_peer().UpdateAll(wrapper_.get(), empty);
  EXPECT_EQ(TakePreeditSignals(),
            (std::vector<std::string>{"あ", "clear"}));
}

TEST_F(IBusInputTest, ReportedSelectionCanComposeWithoutInlineEvents) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_linux_panel_over_selection(true);
    config->set_show_conversion_status_indicator(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  TakePreeditSignals();
  Snapshot("前日本語後", 1, 4);
  ShowKana();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux あ"});
  Snapshot("前日本語後", 1, 4);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  commands::Output accept;
  accept.set_consumed(true);
  accept.mutable_result()->set_type(commands::Result::STRING);
  accept.mutable_result()->set_value("あ");
  mozc_engine_peer().UpdateAll(wrapper_.get(), accept);
  EXPECT_EQ(PanelAndDocumentSignals(),
            (std::vector<std::string>{"commit", "hide"}));
  EXPECT_TRUE(TakePreeditSignals().empty());
  Snapshot("前あ後", 2, 2);
  ShowKana();
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
}

TEST_F(IBusInputTest, PanelReadingRetiresOnDifferentSelection) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_linux_panel_over_selection(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  TakePreeditSignals();
  Snapshot("前日本語後", 4, 1);
  ShowKana();
  ASSERT_FALSE(PanelAndDocumentSignals().empty());
  Snapshot("前ひらな後", 4, 1);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_TRUE(TakePreeditSignals().empty());
}

TEST_F(IBusInputTest, ResetRetainsPanelVetoWithoutGrantingAnEdit) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_linux_panel_over_selection(true);
    config->set_show_conversion_status_indicator(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  Snapshot("前日本語後", 4, 1);
  mozc_engine_->Reset(wrapper_.get());
  TakePreeditSignals();
  ShowKana();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux あ"});
  EXPECT_TRUE(TakePreeditSignals().empty());
  Snapshot("前日本語後", 4, 1);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(IBusInputTest, PanelForTypingWithoutReportedSelection) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_linux_preedit_placement(config::Config::LINUX_PREEDIT_PANEL);
    config->set_show_conversion_status_indicator(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  TakePreeditSignals();
  Snapshot("前日本語後", 4, 4);
  ShowKana();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux あ"});
  EXPECT_TRUE(TakePreeditSignals().empty());
  Snapshot("前日本語後", 1, 1);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_TRUE(TakePreeditSignals().empty());
}

TEST_F(IBusInputTest, PanelCompositionRetainsDistinctLiveReadingOnly) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_linux_preedit_placement(config::Config::LINUX_PREEDIT_PANEL);
    config->set_show_conversion_status_indicator(false);
    config->set_show_live_conversion_ruby_window(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  Snapshot("前日本語後", 4, 1);
  TakePreeditSignals();
  PanelAndDocumentSignals();
  commands::Output out;
  out.set_live_conversion(true);
  auto* preedit = out.mutable_preedit();
  preedit->set_cursor(2);
  auto* part = preedit->add_segment();
  part->set_value("文");
  part->set_value_length(1);
  part->set_key("ぶん");
  auto* suffix = preedit->add_segment();
  suffix->set_value("k");
  suffix->set_value_length(1);
  mozc_engine_peer().UpdateAll(wrapper_.get(), out);
  EXPECT_EQ(PanelAndDocumentSignals(),
            std::vector<std::string>{"aux 文k  ぶんk"});
  part->set_key("文");
  mozc_engine_peer().UpdateAll(wrapper_.get(), out);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux 文k"});
  EXPECT_TRUE(TakePreeditSignals().empty());
}

TEST_F(IBusInputTest, PanelSurfaceSurvivesDisabledRuby) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_linux_preedit_placement(config::Config::LINUX_PREEDIT_PANEL);
    config->set_show_conversion_status_indicator(false);
    config->set_show_live_conversion_ruby_window(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  Snapshot("前日本語後", 4, 4);
  TakePreeditSignals();
  PanelAndDocumentSignals();
  commands::Output out;
  out.set_live_conversion(true);
  out.mutable_preedit()->set_cursor(1);
  auto* part = out.mutable_preedit()->add_segment();
  part->set_value("文");
  part->set_value_length(1);
  part->set_key("ぶん");
  mozc_engine_peer().UpdateAll(wrapper_.get(), out);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux 文"});
  EXPECT_TRUE(TakePreeditSignals().empty());
}

TEST_F(IBusInputTest, PanelForTypingDoesNotExposePrivateReading) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_linux_preedit_placement(config::Config::LINUX_PREEDIT_PANEL);
    config->set_show_conversion_status_indicator(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  TakePreeditSignals();
  PanelAndDocumentSignals();
  ShowKana();
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, PanelRoutingRequiresOptIn) {
  TakePreeditSignals();
  Snapshot("前日本語後", 4, 1);
  ShowKana();
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
}

TEST_F(IBusInputTest, ImplicitSwitchCannotClearAnotherEnginesSelection) {
  TakePreeditSignals();
  ShowKana();
  ASSERT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
  IBusEngine* other =
      ibus_engine_new("mozkey-jp", "/org/mozkey/Other", connection_);
  ASSERT_NE(other, nullptr);
  if (g_object_is_floating(other)) g_object_ref_sink(other);
  IbusEngineWrapper next(other);
  mozc_engine_->FocusIn(&next, EngineInterface::FocusKind::kInput);
  mozc_engine_->FocusOut(wrapper_.get());
  EXPECT_TRUE(TakePreeditSignals().empty());
  mozc_engine_->FocusOut(&next);
  g_object_unref(other);
}

TEST_F(IBusInputTest, InputTransferWithoutFocusOutDropsOldDocument) {
  Snapshot("前後", 1, 1);
  const auto old = Key();
  ASSERT_EQ(old.preceding_text(), "前");
  EXPECT_TRUE(old.linux_session_feedback_eligible());
  ShowKana();
  TakePreeditSignals();
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  // The other input context did not start a preedit. Even an empty preedit
  // update can remove a selection there.
  EXPECT_TRUE(TakePreeditSignals().empty());
  const auto next = Key();
  EXPECT_NE(old.revision(), next.revision());
  EXPECT_FALSE(next.has_preceding_text());
  EXPECT_FALSE(next.has_following_text());
  EXPECT_FALSE(next.local_lexicon_normal_input());
  EXPECT_FALSE(next.linux_session_feedback_eligible());
  EXPECT_EQ(TakeRequests(), 1);
  Snapshot("", 0, 0);
  EXPECT_TRUE(Key().local_lexicon_normal_input());
}

TEST_F(IBusInputTest, RestoredCapabilitySubscribesBeforeTheNextKey) {
  Snapshot("前", 1, 1);
  auto* object = wrapper_->GetEngine();
  object->client_capabilities = 0;
  mozc_engine_->SetCapabilities(wrapper_.get(), 0);
  object->client_capabilities = IBUS_CAP_SURROUNDING_TEXT;
  mozc_engine_->SetCapabilities(wrapper_.get(), IBUS_CAP_SURROUNDING_TEXT);
  mozc_engine_->SetCapabilities(wrapper_.get(), IBUS_CAP_SURROUNDING_TEXT);
  EXPECT_EQ(TakeRequests(), 0);
  ASSERT_EQ(calls_.size(), 2);
  ReplyToFocus(0);
  ReplyToFocus(1);
  DrainFocus();
  EXPECT_EQ(TakeRequests(), 1);
  EXPECT_FALSE(Key().local_lexicon_normal_input());
  EXPECT_EQ(TakeRequests(), 0);
  Snapshot("", 0, 0);
  EXPECT_TRUE(Key().linux_session_feedback_eligible());
}

TEST_F(IBusInputTest, RestoredCapabilityCannotSubscribeAfterRevocation) {
  Snapshot("前", 1, 1);
  auto* object = wrapper_->GetEngine();
  object->client_capabilities = 0;
  mozc_engine_->SetCapabilities(wrapper_.get(), 0);
  object->client_capabilities = IBUS_CAP_SURROUNDING_TEXT;
  mozc_engine_->SetCapabilities(wrapper_.get(), IBUS_CAP_SURROUNDING_TEXT);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_PASSWORD, 0);
  ReplyToFocus(1);
  DrainFocus();
  EXPECT_EQ(TakeRequests(), 0);
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
}

TEST_F(IBusInputTest, ReusedEngineRequestsUpdatesForTheNewClientOnce) {
  Snapshot("前", 1, 1);
  EXPECT_TRUE(Key().local_lexicon_normal_input());
  EXPECT_EQ(TakeRequests(), 0);

  mozc_engine_->FocusOut(wrapper_.get());
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  // FocusIn can precede SetContentType. Do not request the new client's
  // surroundings based on a former client's purpose.
  EXPECT_EQ(TakeRequests(), 0);
  const auto first = Key();
  EXPECT_FALSE(first.has_preceding_text());
  EXPECT_FALSE(first.local_lexicon_normal_input());
  EXPECT_FALSE(first.linux_session_feedback_eligible());
  EXPECT_EQ(first.mitsume_context_policy(), commands::Context::MITSUME_BLOCKED);
  EXPECT_EQ(TakeRequests(), 1);
  EXPECT_FALSE(Key().has_preceding_text());
  mozc_engine_->Reset(wrapper_.get());
  EXPECT_FALSE(Key().has_preceding_text());
  EXPECT_EQ(TakeRequests(), 0);
  Snapshot("", 0, 0);
  EXPECT_TRUE(Key().local_lexicon_normal_input());
  EXPECT_EQ(TakeRequests(), 0);
}

TEST_F(IBusInputTest, NoSurroundingRequestBeforeCapabilityOrInPrivateInput) {
  auto* object = wrapper_->GetEngine();
  object->client_capabilities = 0;
  mozc_engine_->SetCapabilities(wrapper_.get(), 0);
  EXPECT_FALSE(Key().has_preceding_text());
  EXPECT_EQ(TakeRequests(), 0);
  object->client_capabilities = IBUS_CAP_SURROUNDING_TEXT;
  mozc_engine_->SetCapabilities(wrapper_.get(), IBUS_CAP_SURROUNDING_TEXT);
  EXPECT_FALSE(Key().has_preceding_text());
  EXPECT_EQ(TakeRequests(), 1);
  mozc_engine_->FocusOut(wrapper_.get());
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  constexpr uint kPrivateBit = 1u << 11;
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               kPrivateBit);
  EXPECT_TRUE(Key().is_private_input());
  EXPECT_EQ(TakeRequests(), 0);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_PASSWORD, 0);
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
  EXPECT_EQ(TakeRequests(), 0);
}

TEST_F(IBusInputTest, PermissionReturnBeforeCapabilityKeepsRequestPending) {
  auto* object = wrapper_->GetEngine();
  object->client_capabilities = 0;
  mozc_engine_->SetCapabilities(wrapper_.get(), 0);
  mozc_engine_->Enable(wrapper_.get());
  EXPECT_EQ(TakeRequests(), 0);
  constexpr uint kPrivateBit = 1u << 11;
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               kPrivateBit);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM, 0);
  EXPECT_EQ(TakeRequests(), 0);
  object->client_capabilities = IBUS_CAP_SURROUNDING_TEXT;
  mozc_engine_->SetCapabilities(wrapper_.get(), IBUS_CAP_SURROUNDING_TEXT);
  EXPECT_FALSE(Key().local_lexicon_normal_input());
  EXPECT_EQ(TakeRequests(), 1);
  EXPECT_FALSE(Key().local_lexicon_normal_input());
  EXPECT_EQ(TakeRequests(), 0);
}

TEST_F(IBusInputTest, NotificationBeforeFirstKeySatisfiesSubscription) {
  Snapshot("前後", 1, 1);
  EXPECT_EQ(Key().preceding_text(), "前");
  EXPECT_EQ(TakeRequests(), 0);
  // A conversion reset invalidates the snapshot, not the subscription.
  mozc_engine_->Reset(wrapper_.get());
  EXPECT_FALSE(Key().local_lexicon_normal_input());
  EXPECT_EQ(TakeRequests(), 0);
}

TEST_F(IBusInputTest, ParkedEngineCannotRequestOrCarryDocumentAccess) {
  using Kind = EngineInterface::FocusKind;
  mozc_engine_->FocusIn(wrapper_.get(), Kind::kBackground);
  mozc_engine_->Enable(wrapper_.get());
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_PASSWORD, 0);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM, 0);
  Snapshot("前", 1, 1);
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  EXPECT_FALSE(mozc_engine_peer().focus_request_());
  EXPECT_EQ(TakeRequests(), 0);
  mozc_engine_->FocusIn(wrapper_.get(), Kind::kInput);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_PASSWORD, 0);
  ReplyToFocus(0);
  ReplyToFocus(1);
  DrainFocus();
  EXPECT_EQ(TakeRequests(), 0);
}

TEST_F(IBusInputTest, AnonymousFocusRequiresAnEligibleKey) {
  mozc_engine_->FocusOut(wrapper_.get());
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kAnonymous);
  mozc_engine_->Enable(wrapper_.get());
  EXPECT_FALSE(mozc_engine_peer().focus_request_());
  EXPECT_EQ(TakeRequests(), 0);
  EXPECT_FALSE(Key().has_preceding_text());
  EXPECT_EQ(TakeRequests(), 1);
  Key();
  EXPECT_EQ(TakeRequests(), 0);
}

TEST_F(IBusInputTest, FocusReplySubscribesButCannotGrantDocumentAccess) {
  EXPECT_EQ(TakeRequests(), 0);
  ReplyToFocus(0);
  DrainFocus();
  EXPECT_EQ(TakeRequests(), 1);
  const auto first = Key();
  EXPECT_FALSE(first.local_lexicon_normal_input());
  EXPECT_FALSE(first.linux_session_feedback_eligible());
  EXPECT_EQ(first.mitsume_context_policy(), commands::Context::MITSUME_BLOCKED);
  EXPECT_EQ(TakeRequests(), 0);
  Snapshot("前", 1, 1);
  EXPECT_EQ(Key().preceding_text(), "前");
}

TEST_F(IBusInputTest, StaleReplyAndLateSensitivePropertiesCannotSubscribe) {
  mozc_engine_->FocusOut(wrapper_.get());
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  ReplyToFocus(0);
  ReplyToFocus(1, false);
  DrainFocus();
  EXPECT_EQ(TakeRequests(), 0);
  EXPECT_FALSE(Key().has_preceding_text());
  EXPECT_EQ(TakeRequests(), 1);
  for (const auto purpose : {IBUS_INPUT_PURPOSE_PASSWORD,
                             IBUS_INPUT_PURPOSE_PIN, IBUS_INPUT_PURPOSE_NUMBER,
                             IBUS_INPUT_PURPOSE_FREE_FORM}) {
    mozc_engine_->FocusOut(wrapper_.get());
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    mozc_engine_->Enable(wrapper_.get());
    mozc_engine_->SetContentType(wrapper_.get(), purpose,
        purpose == IBUS_INPUT_PURPOSE_FREE_FORM ? (1u << 11) : 0);
    EXPECT_EQ(TakeRequests(), 0);
    ReplyToFocus(calls_.size() - 1);
    DrainFocus();
    EXPECT_EQ(TakeRequests(), 0);
  }
}

TEST_F(IBusInputTest, NoDuplicateRequestAfterEnableOrPermissionReturn) {
  mozc_engine_->Enable(wrapper_.get());
  EXPECT_EQ(TakeRequests(), 0);
  ReplyToFocus(0);
  DrainFocus();
  EXPECT_EQ(TakeRequests(), 1);
  EXPECT_FALSE(Key().has_preceding_text());
  EXPECT_EQ(TakeRequests(), 0);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_PIN, 0);
  EXPECT_EQ(TakeRequests(), 0);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM, 0);
  EXPECT_EQ(TakeRequests(), 1);
  EXPECT_FALSE(Key().has_preceding_text());
  EXPECT_EQ(TakeRequests(), 0);
}

TEST_F(IBusInputTest, ActualNotificationRequiredAndFocusScopesContext) {
  const auto initial = Key();
  EXPECT_TRUE(initial.has_revision());
  EXPECT_FALSE(initial.has_preceding_text());
  EXPECT_FALSE(initial.local_lexicon_normal_input());
  EXPECT_FALSE(initial.linux_session_feedback_eligible());
  EXPECT_FALSE(initial.has_suppress_selection_space_fallback());
  EXPECT_EQ(initial.mitsume_context_policy(),
            commands::Context::MITSUME_BLOCKED);
  Snapshot("前後", 1, 1);
  const auto normal = Key();
  EXPECT_EQ(normal.preceding_text(), "前");
  EXPECT_EQ(normal.following_text(), "後");
  EXPECT_TRUE(normal.local_lexicon_normal_input());
  EXPECT_TRUE(normal.linux_session_feedback_eligible());
  EXPECT_FALSE(normal.has_suppress_selection_space_fallback());
  EXPECT_EQ(normal.mitsume_context_policy(),
            commands::Context::MITSUME_ALLOWED);
  EXPECT_EQ(normal.revision(), initial.revision());
  mozc_engine_->FocusOut(wrapper_.get());
  Snapshot("旧", 1, 1);
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  const auto next = Key();
  EXPECT_NE(next.revision(), normal.revision());
  EXPECT_FALSE(next.has_preceding_text());
  Snapshot("", 0, 0);
  EXPECT_TRUE(Key().has_preceding_text());
  mozc_engine_->SetCapabilities(wrapper_.get(), 0);
  EXPECT_FALSE(Key().has_preceding_text());
}

TEST_F(IBusInputTest, PrivateControlCommandsCarryOnlyAStartupVeto) {
  commands::Context veto;
  veto.set_is_private_input(true);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .Times(3)
      .WillRepeatedly([&](const commands::SessionCommand&,
                          const commands::Context& context, commands::Output*) {
        EXPECT_EQ(context.SerializeAsString(), veto.SerializeAsString());
        return true;
      });
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_PASSWORD, 0);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_PIN, 0);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
}

TEST_F(IBusInputTest, ManualConversionBelongsToCurrentFocus) {
  PanelAndDocumentSignals();
  ASSERT_FALSE(manual_.empty());
  const auto ticket = manual_;
  auto set = [&](uint state) {
    mozc_engine_->PropertyActivate(wrapper_.get(), ticket.c_str(), state);
  };
  set(PROP_STATE_INCONSISTENT);
  EXPECT_FALSE(Key().linux_manual_conversion());
  set(PROP_STATE_CHECKED);
  EXPECT_TRUE(Key().linux_manual_conversion());
  EXPECT_FALSE(Key().vertical_writing());
  set(PROP_STATE_UNCHECKED);
  EXPECT_FALSE(Key().linux_manual_conversion());
  set(PROP_STATE_CHECKED);
  mozc_engine_->Reset(wrapper_.get());
  EXPECT_TRUE(Key().linux_manual_conversion());
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  PanelAndDocumentSignals();
  ASSERT_NE(ticket, manual_);
  set(PROP_STATE_CHECKED);
  EXPECT_FALSE(Key().linux_manual_conversion());
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  PanelAndDocumentSignals();
  EXPECT_TRUE(manual_.empty());
  EXPECT_FALSE(Key().linux_manual_conversion());
}

TEST_F(IBusInputTest, VerticalOverrideExpiresWithItsInputFocus) {
  constexpr uint kVertical = 1u << 8;
  PanelAndDocumentSignals();
  ASSERT_FALSE(writing_.empty());
  const std::string ticket = writing_;
  const auto set = [&](uint state) {
    mozc_engine_->PropertyActivate(wrapper_.get(), ticket.c_str(), state);
  };
  EXPECT_FALSE(vertical_checked_);
  const auto before = Key();
  set(PROP_STATE_INCONSISTENT);
  EXPECT_FALSE(Key().vertical_writing());
  set(PROP_STATE_CHECKED);
  set(PROP_STATE_CHECKED);
  const auto after = Key();
  EXPECT_TRUE(after.vertical_writing());
  EXPECT_EQ(before.revision(), after.revision());
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               kVertical);
  set(PROP_STATE_UNCHECKED);
  EXPECT_TRUE(Key().vertical_writing());  // Application hint still applies.
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM, 0);
  EXPECT_FALSE(Key().vertical_writing());
  set(PROP_STATE_CHECKED);
  EXPECT_TRUE(Key().vertical_writing());
  mozc_engine_->Reset(wrapper_.get());
  EXPECT_TRUE(Key().vertical_writing());
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  PanelAndDocumentSignals();
  EXPECT_NE(writing_, ticket);
  set(PROP_STATE_CHECKED);
  EXPECT_FALSE(Key().vertical_writing());
  mozc_engine_->PropertyActivate(wrapper_.get(), writing_.c_str(),
                                 PROP_STATE_CHECKED);
  EXPECT_TRUE(Key().vertical_writing());
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  PanelAndDocumentSignals();
  EXPECT_TRUE(writing_.empty());
  EXPECT_FALSE(Key().vertical_writing());
}

TEST_F(IBusInputTest, PrivateWithAdvisoryHintsKeepsTheReadingRestricted) {
  const auto initial = Key();
  ShowKana();
  TakePreeditSignals();
  TakeRequests();
  int replies = 0;
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .Times(6)
      .WillRepeatedly([&](const commands::SessionCommand& cmd,
                          const commands::Context& ctx,
                          commands::Output* output) {
        EXPECT_EQ(cmd.type(), commands::SessionCommand::RESTRICT_COMPOSITION);
        EXPECT_EQ(ctx.is_private_input(), ++replies % 2 == 1);
        EXPECT_EQ(ctx.revision(), initial.revision());
        EXPECT_FALSE(ctx.has_preceding_text() || ctx.has_following_text());
        *output = Kana();
        return true;
      });
  constexpr uint kPrivateBit = 1u << 11;
  constexpr uint kEmoji = 1u << 9;
  constexpr uint kNoEmoji = 1u << 10;
  const uint steps[] = {
      kPrivateBit | IBUS_INPUT_HINT_NO_SPELLCHECK, IBUS_INPUT_HINT_WORD_COMPLETION,
      kPrivateBit | kEmoji, 0,
      kPrivateBit | kNoEmoji | IBUS_INPUT_HINT_NO_SPELLCHECK, kEmoji};
  for (uint hint : steps) {
    mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                                 hint);
    EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
    EXPECT_EQ(TakeRequests(), 0);
  }
  Snapshot("他", 1, 1);
  EXPECT_FALSE(Key().has_preceding_text());
}

TEST_F(IBusInputTest, UnknownPrivateHintDoesNotTransferReading) {
  const auto initial = Key();
  ShowKana();
  TakePreeditSignals();
  using Cmd = commands::SessionCommand;
  EXPECT_CALL(*mock_, SendCommandWithContext(
                          ::testing::Property(&Cmd::type, Cmd::RESET_CONTEXT),
                          _, _))
      .Times(1);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               (1u << 11) | (1u << 30));
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"clear"});
  EXPECT_NE(Key().revision(), initial.revision());
}

TEST_F(IBusInputTest, PrivateTransitionRetainsOnlyTheCurrentReading) {
  Snapshot("前後", 1, 1);
  const auto initial = Key();
  ShowKana();
  ASSERT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
  TakeRequests();
  for (bool entering : {true, false}) {
    EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
        .WillOnce([&](const commands::SessionCommand& command,
                      const commands::Context& context,
                      commands::Output* output) {
          EXPECT_EQ(command.type(), commands::SessionCommand::RESTRICT_COMPOSITION);
          commands::Context expected;
          expected.set_revision(initial.revision());
          expected.set_input_field_type(commands::Context::NORMAL);
          expected.set_is_private_input(entering);
          EXPECT_EQ(context.SerializeAsString(), expected.SerializeAsString());
          *output = Kana();
          return true;
        });
    mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                                 entering ? 1u << 11 : 0);
    Snapshot("別", 1, 1);
    EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
    EXPECT_EQ(TakeRequests(), 0);
  }
  const auto last = Key();
  EXPECT_EQ(initial.revision(), last.revision());
  EXPECT_FALSE(last.has_preceding_text());
  EXPECT_FALSE(last.local_lexicon_normal_input());
  EXPECT_FALSE(last.linux_session_feedback_eligible());
  EXPECT_EQ(TakeRequests(), 0);
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"clear"});
  Snapshot("新", 1, 1);
  EXPECT_EQ(Key().preceding_text(), "新");
}

TEST_F(IBusInputTest, PrivateTransitionRejectsAnEditAndResets) {
  const auto initial = Key();
  ShowKana();
  TakePreeditSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto&, const auto&, commands::Output* output) {
        *output = Kana();
        output->mutable_result()->set_value("文");
        return true;
      });
  using Cmd = commands::SessionCommand;
  EXPECT_CALL(*mock_, SendCommandWithContext(
                          ::testing::Property(&Cmd::type, Cmd::RESET_CONTEXT),
                          _, _))
      .Times(1);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"clear"});
  EXPECT_NE(Key().revision(), initial.revision());
}

TEST_F(IBusInputTest, PrivateTransitionCannotRestoreAfterNestedReset) {
  ShowKana();
  TakePreeditSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([&](const auto&, const auto&, commands::Output* output) {
        mozc_engine_->Reset(wrapper_.get());
        *output = Kana();
        return true;
      });
  using Cmd = commands::SessionCommand;
  EXPECT_CALL(*mock_, SendCommandWithContext(
                          ::testing::Property(&Cmd::type, Cmd::RESET_CONTEXT),
                          _, _))
      .Times(1);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"clear"});
}

TEST_F(IBusInputTest, PrivateTransitionRetainsOnlyThePublicSelectionVeto) {
  using Cmd = commands::SessionCommand;
  Snapshot("前東京後", 3, 1);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  // The client still owns the selection. No private report can grant
  // permission to clear an earlier public veto or recover its text.
  Snapshot("試験", 2, 2);
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([](const auto&, const commands::Context& context,
                   commands::Output* output) {
        EXPECT_TRUE(context.is_private_input());
        EXPECT_TRUE(context.suppress_selection_space_fallback());
        EXPECT_FALSE(context.has_preceding_text());
        EXPECT_FALSE(context.has_following_text());
        EXPECT_FALSE(context.linux_session_feedback_eligible());
        EXPECT_EQ(context.mitsume_context_policy(),
                  commands::Context::MITSUME_BLOCKED);
        output->set_consumed(true);
        output->mutable_result()->set_type(commands::Result::STRING);
        output->mutable_result()->set_value("　");
        output->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_TRUE(::testing::Mock::VerifyAndClearExpectations(mock_));
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM, 0);
  EXPECT_TRUE(Key().suppress_selection_space_fallback());
  Snapshot("前東京後", 3, 3);
  EXPECT_FALSE(Key().suppress_selection_space_fallback());
}

TEST_F(IBusInputTest, SelectionVetoCannotDiscardANewerPrivateReading) {
  using Cmd = commands::SessionCommand;
  Snapshot("前東京後", 1, 3);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  ShowKana();
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& command, const auto&, commands::Output* out) {
        EXPECT_EQ(command.type(), Cmd::RESTRICT_COMPOSITION);
        *out = Kana();
        return true;
      });
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM, 0);
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
  ASSERT_TRUE(::testing::Mock::VerifyAndClearExpectations(mock_));
  // Explicit insertion is independent of the dual-purpose fallback.
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([](const auto&, const commands::Context& context,
                   commands::Output* output) {
        EXPECT_TRUE(context.suppress_selection_space_fallback());
        EXPECT_FALSE(context.has_preceding_text());
        output->set_consumed(true);
        output->mutable_result()->set_type(commands::Result::STRING);
        output->mutable_result()->set_value("あ");
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_Return, 28, 0));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  Snapshot("前あ後", 2, 2);
  EXPECT_FALSE(Key().suppress_selection_space_fallback());
}

TEST_F(IBusInputTest, PrivateTransitionNeverTransfersSelectedText) {
  ShowKana();
  Snapshot("選択", 2, 0);
  using Cmd = commands::SessionCommand;
  EXPECT_CALL(*mock_, SendCommandWithContext(
                          ::testing::Property(&Cmd::type, Cmd::RESET_CONTEXT),
                          _, _))
      .Times(1);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  EXPECT_EQ(TakePreeditSignals(),
            (std::vector<std::string>{"あ", "clear"}));
}

TEST_F(IBusInputTest, PrivateAndVerticalHintsAreIndependent) {
  constexpr uint kPrivateBit = 1u << 11;
  constexpr uint kVerticalBit = 1u << 8;
  Snapshot("文", 1, 1);
  const auto normal = Key();
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               kPrivateBit | kVerticalBit);
  Snapshot("文", 1, 1);
  const auto restricted = Key();
  EXPECT_NE(restricted.revision(), normal.revision());
  EXPECT_TRUE(restricted.is_private_input());
  EXPECT_TRUE(restricted.vertical_writing());
  EXPECT_FALSE(restricted.local_lexicon_normal_input());
  EXPECT_FALSE(restricted.linux_session_feedback_eligible());
  EXPECT_FALSE(restricted.has_preceding_text());
  EXPECT_FALSE(restricted.has_following_text());
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM, 0);
  const auto restored = Key();
  EXPECT_FALSE(restored.is_private_input());
  EXPECT_TRUE(restored.has_vertical_writing());
  EXPECT_FALSE(restored.vertical_writing());
  EXPECT_FALSE(restored.has_preceding_text());
}

TEST_F(IBusInputTest, PasswordAndPinCancelTimersAndDoNotForwardKeys) {
  Snapshot("前", 1, 1);
  commands::Output output;
  auto* callback = output.mutable_callback();
  callback->set_delay_millisec(5000);
  auto* command = callback->mutable_session_command();
  command->set_type(commands::SessionCommand::APPLY_LIVE_CONVERSION);
  command->set_live_conversion_generation(19);
  command->set_live_conversion_key("まち");
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  ASSERT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 1);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  for (uint purpose : {IBUS_INPUT_PURPOSE_PASSWORD, IBUS_INPUT_PURPOSE_PIN}) {
    mozc_engine_->SetContentType(wrapper_.get(), purpose, 0);
    EXPECT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 0);
    Snapshot("x", 1, 1);
    EXPECT_FALSE(mozc_engine_peer().surrounding_().has_value());
    EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
  }
}

TEST_F(IBusInputTest, ObsoleteLiveTimerCannotEraseANewerReading) {
  using Cmd = commands::SessionCommand;
  for (auto type : {Cmd::APPLY_LIVE_CONVERSION, Cmd::APPLY_ZENZ_LIVE_CORRECTION}) {
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    Snapshot("前東京後", 3, 3);
    commands::Output notification;
    auto* callback = notification.mutable_callback();
    callback->set_delay_millisec(1);
    auto* action = callback->mutable_session_command();
    action->set_type(type);
    action->set_live_conversion_key("な");
    action->set_live_conversion_generation(17);
    mozc_engine_peer().UpdateAll(wrapper_.get(), notification);
    ASSERT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 1);
    Snapshot("前東京後", 3, 1);
    Snapshot("前東京後", 3, 3);
    TakePreeditSignals();
    ShowKana();
    ASSERT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});

    // IgnoreStaleDelayedLiveConversion redisplays the *current* reading.
    // An old timer must neither request it nor invalidate it as a stale edit.
    int requests = 0;
    EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
        .WillRepeatedly([&](const Cmd& cmd, const auto&, commands::Output* out) {
          EXPECT_EQ(cmd.type(), type);
          ++requests;
          *out = Kana();
          return true;
        });
    DrainTimers();
    EXPECT_EQ(requests, 0) << type;
    EXPECT_TRUE(PanelAndDocumentSignals().empty()) << type;
    EXPECT_TRUE(TakePreeditSignals().empty()) << type;
    EXPECT_TRUE(mozc_engine_peer().surrounding_().has_value()) << type;
    EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(mock_));
  }
}

TEST_F(IBusInputTest, ClippedLengthChangeRevokesDelayedSelection) {
  const std::string text(300, 'x');
  for (bool changed : {false, true}) {
    Snapshot(text.c_str(), 140, 142);
    QueueResume();
    if (changed) Snapshot((text + "終").c_str(), 140, 142);
    Snapshot(text.c_str(), 140, 142);
    EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
        .Times(changed ? 0 : 1);
    DrainTimers();
    EXPECT_TRUE(PanelAndDocumentSignals().empty());
    EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(mock_));
  }
}

TEST_F(IBusInputTest, LiveTimersCannotInsertPreeditOverANewSelection) {
  using Cmd = commands::SessionCommand;
  const auto trial = [&](Cmd::CommandType type, bool before_dispatch) {
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    Snapshot("前東京後", 3, 3);
    commands::Output notification;
    auto* callback = notification.mutable_callback();
    callback->set_delay_millisec(1);
    auto* action = callback->mutable_session_command();
    action->set_type(type);
    action->set_live_conversion_key("な");
    action->set_live_conversion_generation(17);
    mozc_engine_peer().UpdateAll(wrapper_.get(), notification);
    if (before_dispatch) Snapshot("前東京後", 3, 1);
    PanelAndDocumentSignals();
    if (before_dispatch) {
      EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
    } else {
      EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
          .WillOnce([&](const Cmd& cmd, const auto&, commands::Output* out) {
            EXPECT_EQ(cmd.type(), type);
            // The pre-IPC guard cannot catch a move during the request.
            Snapshot("前東京後", 3, 1);
            out->set_consumed(true);
            auto* segment = out->mutable_preedit()->add_segment();
            segment->set_value("名");
            segment->set_value_length(1);
            segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
            out->mutable_preedit()->set_cursor(1);
            return true;
          });
    }
    DrainTimers();
    EXPECT_TRUE(PanelAndDocumentSignals().empty()) << type;
    for (const auto& text : TakePreeditSignals()) {
      EXPECT_NE(text, "名") << type;
    }
    EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(mock_));
  };
  for (auto type : {Cmd::APPLY_LIVE_CONVERSION, Cmd::APPLY_ZENZ_LIVE_CORRECTION}) {
    trial(type, true);
    trial(type, false);
  }
}

TEST_F(IBusInputTest, TimerRetainsRevisionButNeverAcquiresNewText) {
  Snapshot("文", 1, 1);
  const auto normal = Key();
  commands::Output output;
  auto* callback = output.mutable_callback();
  callback->set_delay_millisec(1);
  auto* cmd = callback->mutable_session_command();
  cmd->set_type(commands::SessionCommand::APPLY_LIVE_CONVERSION);
  cmd->set_live_conversion_key("よみ");
  cmd->set_live_conversion_generation(25);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([&](const commands::SessionCommand& command,
                    const commands::Context& context, auto*) {
        EXPECT_EQ(command.live_conversion_generation(), 25);
        EXPECT_EQ(command.live_conversion_key(), "よみ");
        EXPECT_EQ(context.revision(), normal.revision());
        EXPECT_FALSE(context.has_preceding_text());
        EXPECT_FALSE(context.has_mitsume_context_policy());
        EXPECT_FALSE(context.local_lexicon_normal_input());
        return true;
      });
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  DrainTimers();
}

// A custom key sequence can wait between its first step and the request
// for an edit. Change the field while the GLib timer is still pending.
bool DelayedSpace(const commands::SessionCommand& command,
                  const commands::Context&, commands::Output* out) {
  using Cmd = commands::SessionCommand;
  EXPECT_EQ(command.type(), Cmd::RESUME_COMMAND_SEQUENCE);
  out->set_consumed(true);
  out->mutable_result()->set_type(commands::Result::STRING);
  out->mutable_result()->set_value("　");
  out->mutable_callback()->mutable_session_command()->set_type(
      Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
  return true;
}

TEST_F(IBusInputTest, DelayDoesNotInsertSpaceAfterDeselect) {
  Snapshot("前東京後", 3, 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  QueueResume();
  Snapshot("前東京後", 1, 1);
  DrainTimers();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, DelayDoesNotAdoptANewSelection) {
  Snapshot("前東京後", 1, 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  QueueResume();
  Snapshot("前東京後", 1, 3);
  DrainTimers();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, DelayDoesNotConvertReplacedSelectionAtSameLocation) {
  Snapshot("前東京後", 1, 3);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  QueueResume();
  Snapshot("前仮名後", 1, 3);
  DrainTimers();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, DelayDistinguishesIdenticalBoundedText) {
  const std::string repeated(300, 'x');
  Snapshot(repeated.c_str(), 140, 142);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  QueueResume();
  Snapshot(repeated.c_str(), 151, 153);
  DrainTimers();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, DelayDoesNotRebindOnSecondTimer) {
  Snapshot("前東京後", 3, 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* out) {
        Snapshot("前東京後", 1, 1);
        auto* next = out->mutable_callback()->mutable_session_command();
        next->set_type(commands::SessionCommand::RESUME_COMMAND_SEQUENCE);
        next->set_command_sequence_generation(8);
        return true;
      });
  QueueResume();
  DrainTimers();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, ResumeProtectsServerUndoWithoutAuthorizingTextAccess) {
  for (bool strict : {false, true}) {
    EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([strict](config::Config* cfg) {
      cfg->set_linux_panel_reconversion(true);
      cfg->set_linux_reconversion_only(strict);
      return true;
    });
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    const auto check = [&](bool veto, bool restricted) {
      EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
          .WillOnce([&](const auto& cmd, const auto& ctx, auto* out) {
            EXPECT_EQ(cmd.type(),
                      commands::SessionCommand::RESUME_COMMAND_SEQUENCE);
            EXPECT_EQ(ctx.suppress_selection_space_fallback(), veto);
            EXPECT_EQ(ctx.is_private_input(), restricted);
            EXPECT_FALSE(ctx.has_preceding_text());
            EXPECT_FALSE(ctx.has_following_text());
            EXPECT_FALSE(ctx.local_lexicon_normal_input());
            EXPECT_FALSE(ctx.linux_session_feedback_eligible());
            out->set_consumed(true);
            return true;
          });
      RunResume();
      EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(mock_));
    };
    check(strict, false);  // No report at all.
    Snapshot("前東京後", 1, 1);
    check(strict, false);
    Snapshot("前東京後", 1, 3);
    check(true, false);
    mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                                 1u << 11);
    check(true, true);
    mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM, 0);
    Snapshot("前東京後", 3, 3);
    check(strict, false);
  }
}

TEST_F(IBusInputTest, ObsoleteSequenceDoesNotDiscardLaterInput) {
  Snapshot("前東京後", 3, 1);
  QueueResume();
  Snapshot("前京都後", 3, 1);
  Snapshot("前東京後", 3, 1);
  ShowKana();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  DrainTimers();
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
}

TEST_F(IBusInputTest, DelayAllowsRepeatedSelectionNotification) {
  EnableRetainedPanel();
  Snapshot("前東京後", 1, 3);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce(DelayedSpace)
      .WillOnce([](const auto& cmd, const auto&, commands::Output* out) {
        EXPECT_EQ(cmd.type(), commands::SessionCommand::CONVERT_REVERSE);
        EXPECT_TRUE(cmd.reconversion_source_retained());
        EXPECT_EQ(cmd.text(), "東京");
        out->set_consumed(true);
        auto* segment = out->mutable_preedit()->add_segment();
        segment->set_value("東京");
        segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
        segment->set_value_length(2);
        out->mutable_preedit()->set_cursor(2);
        return true;
      });
  QueueResume();
  Snapshot("前東京後", 1, 3);
  DrainTimers();
  EXPECT_EQ(PanelAndDocumentSignals(),
            std::vector<std::string>{"aux 東京"});
}

TEST_F(IBusInputTest, DelayCannotReplaceNewSelectionWithExplicitSpace) {
  Snapshot("前東京後", 1, 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* out) {
        Snapshot("前東京後", 1, 3);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        return true;
      });
  RunResume();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, DelayKeepsExplicitSpaceForSameSelection) {
  Snapshot("前東京後", 1, 3);
  QueueResume();
  Snapshot("前東京後", 1, 3);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto&, const auto&, commands::Output* out) {
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        return true;
      });
  DrainTimers();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
}

TEST_F(IBusInputTest, DelayFirstCommitReportCannotGrantAnotherSelection) {
  QueueResume("東京");
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  Snapshot("前仮名後", 3, 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  DrainTimers();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, DelayDoesNotRearmAfterNestedReset) {
  EXPECT_CALL(*mock_, LaunchToolWithProtoBuf(_))
      .WillOnce([this](const auto&) {
        mozc_engine_->Reset(wrapper_.get());
        return true;
      });
  commands::Output pending;
  auto* cmd = pending.mutable_callback()->mutable_session_command();
  cmd->set_type(commands::SessionCommand::RESUME_COMMAND_SEQUENCE);
  cmd->set_command_sequence_generation(9);
  mozc_engine_peer().UpdateAll(wrapper_.get(), pending);
  EXPECT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 0);
}

TEST_F(IBusInputTest, KeyResultCannotOverwriteANewSelection) {
  Snapshot("前東京後", 1, 1);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* out) {
        Snapshot("前東京後", 1, 3);
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, SelectionRoundTripRevokesKeyResultAndReading) {
  Snapshot("前東京後", 1, 3);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* out) {
        Snapshot("前京都後", 1, 3);
        Snapshot("前東京後", 1, 3);
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("仮");
        auto* seg = out->mutable_preedit()->add_segment();
        seg->set_value("な");
        seg->set_annotation(commands::Preedit::Segment::UNDERLINE);
        seg->set_value_length(1);
        out->mutable_preedit()->set_cursor(1);
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 30, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, SelectionRoundTripRevokesInlinePreedit) {
  Snapshot("前東京後", 1, 3);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* out) {
        Snapshot("前京都後", 1, 3);
        Snapshot("前東京後", 1, 3);
        out->set_consumed(true);
        auto* seg = out->mutable_preedit()->add_segment();
        seg->set_value("な");
        seg->set_annotation(commands::Preedit::Segment::UNDERLINE);
        seg->set_value_length(1);
        out->mutable_preedit()->set_cursor(1);
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 30, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  for (const auto& text : TakePreeditSignals()) EXPECT_NE(text, "な");
}

TEST_F(IBusInputTest, DelayCannotInsertAfterDeselect) {
  Snapshot("前東京後", 3, 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* out) {
        Snapshot("前東京後", 4, 4);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        return true;
      });
  RunResume();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, KeyAllowsEchoOnTheSameRange) {
  Snapshot("前東京後", 3, 1);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* out) {
        Snapshot("前東京後", 3, 1);
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("仮名");
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 30, 0));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
}

TEST_F(IBusInputTest, DelayKeepsOrdinaryResultDespiteMove) {
  Snapshot("東京", 2, 2);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto&, const auto&, commands::Output* out) {
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("あ");
        return true;
      });
  QueueResume();
  Snapshot("東京", 1, 1);
  DrainTimers();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
}

TEST_F(IBusInputTest, DelayRejectsUndoAfterFirstNotificationAndMove) {
  Snapshot("𠮷田と", 3, 3);
  QueueResume("𠮷田");
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  Snapshot("𠮷田と𠮷田", 5, 5);
  Snapshot("𠮷田と𠮷田", 2, 2);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto&, const auto&, commands::Output* out) {
        out->mutable_callback()->mutable_session_command()->set_type(
            commands::SessionCommand::UNDO);
        return true;
      });
  DrainTimers();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, DelayPermitsUndoAfterOwnCommitNotification) {
  Snapshot("𠮷田と", 3, 3);
  QueueResume("𠮷田");
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  Snapshot("𠮷田と𠮷田", 5, 5);
  Snapshot("𠮷田と𠮷田", 5, 5);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto&, const auto&, commands::Output* out) {
        out->mutable_callback()->mutable_session_command()->set_type(
            commands::SessionCommand::UNDO);
        return true;
      })
      .WillOnce([](const auto& cmd, const auto&, commands::Output* out) {
        EXPECT_EQ(cmd.type(), commands::SessionCommand::UNDO);
        out->mutable_deletion_range()->set_offset(-2);
        out->mutable_deletion_range()->set_length(2);
        return true;
      });
  DrainTimers();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"delete -2 2"});
}

TEST_F(IBusInputTest, ResumeDoesNotReplaceClearedSelection) {
  using Cmd = commands::SessionCommand;
  Snapshot("前東京後", 1, 3);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const auto&, commands::Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        Snapshot("前東京後", 1, 1);
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  RunResume();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, ResumeDoesNotReconvertNewSelection) {
  using Cmd = commands::SessionCommand;
  Snapshot("前東京後", 1, 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const auto&, commands::Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        Snapshot("前東京後", 3, 1);
        out->mutable_callback()->mutable_session_command()->set_type(
            Cmd::CONVERT_REVERSE);
        return true;
      });
  RunResume();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, ResumeDoesNotUndoAnotherOccurrence) {
  Snapshot("𠮷田と", 3, 3);
  using Cmd = commands::SessionCommand;
  commands::Output commit;
  commit.mutable_result()->set_type(commands::Result::STRING);
  commit.mutable_result()->set_value("𠮷田");
  mozc_engine_peer().UpdateAll(wrapper_.get(), commit);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  Snapshot("𠮷田と𠮷田", 5, 5);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const auto&, commands::Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::RESUME_COMMAND_SEQUENCE);
        Snapshot("𠮷田と𠮷田", 2, 2);
        out->mutable_callback()->mutable_session_command()->set_type(Cmd::UNDO);
        return true;
      });
  RunResume();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, ResumeDropsResultAfterFieldBecomesPrivate) {
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* out) {
        mozc_engine_->SetContentType(wrapper_.get(),
                                     IBUS_INPUT_PURPOSE_FREE_FORM, 1u << 11);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("前の欄");
        return true;
      });
  using Cmd = commands::SessionCommand;
  EXPECT_CALL(*mock_, SendCommandWithContext(
                          ::testing::Property(&Cmd::type, Cmd::RESET_CONTEXT),
                          _, _))
      .Times(1);
  RunResume();
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, ResumeFailureCannotClearNewerComposition) {
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output*) {
        ShowKana();
        return false;
      });
  TakePreeditSignals();
  RunResume();
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
}

TEST_F(IBusInputTest, ResumeSuccessCannotOverwriteNewerComposition) {
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* out) {
        ShowKana();
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("旧");
        return true;
      });
  TakePreeditSignals();
  RunResume();
  EXPECT_EQ(PanelAndDocumentSignals(),
            std::vector<std::string>{ComposingSignal()});
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
}

TEST_F(IBusInputTest, ResumeKeepsOrdinaryResultAfterNotification) {
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* out) {
        Snapshot("同じ欄", 3, 3);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("あ");
        return true;
      });
  RunResume();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
}

TEST_F(IBusInputTest, CandidateReplyCannotCommitIntoNextField) {
  commands::Output output;
  auto* window = output.mutable_candidate_window();
  window->set_size(1);
  window->set_focused_index(0);
  window->set_page_size(1);
  window->set_position(0);
  auto* item = window->add_candidate();
  item->set_index(0);
  item->set_id(4);
  item->set_value("候補");
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  PanelAndDocumentSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto& cmd, const auto&, commands::Output* out) {
        EXPECT_EQ(cmd.type(), commands::SessionCommand::SELECT_CANDIDATE);
        mozc_engine_->FocusOut(wrapper_.get());
        mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("候補");
        return true;
      });
  using Cmd = commands::SessionCommand;
  EXPECT_CALL(*mock_, SendCommandWithContext(
                          ::testing::Property(&Cmd::type, Cmd::RESET_CONTEXT),
                          _, _))
      .Times(2);
  mozc_engine_->CandidateClicked(wrapper_.get(), 0, 1, 0);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, DirectModeCommandDoesNotForwardSurroundingText) {
  commands::Output output;
  auto* status = output.mutable_status();
  status->set_activated(false);
  status->set_mode(commands::HIRAGANA);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  Snapshot("前後", 1, 1);
  EXPECT_CALL(*mock_, IsDirectModeCommand(_)).WillOnce(Return(true));
  const auto context = Key();
  EXPECT_FALSE(context.has_preceding_text());
  EXPECT_FALSE(context.has_following_text());
  EXPECT_FALSE(context.local_lexicon_normal_input());
  EXPECT_EQ(context.mitsume_context_policy(),
            commands::Context::MITSUME_BLOCKED);
}

TEST_F(IBusInputTest, FieldTypeRestrictsContextAndLearningEligibility) {
  Snapshot("日本語", 1, 3);
  const auto selected = Key();
  EXPECT_FALSE(selected.local_lexicon_normal_input());
  EXPECT_FALSE(selected.linux_session_feedback_eligible());
  EXPECT_TRUE(selected.suppress_selection_space_fallback());
  EXPECT_EQ(selected.mitsume_context_policy(),
            commands::Context::MITSUME_BLOCKED);
  for (uint purpose : {IBUS_INPUT_PURPOSE_DIGITS, IBUS_INPUT_PURPOSE_NUMBER,
                       IBUS_INPUT_PURPOSE_PHONE}) {
    mozc_engine_->SetContentType(wrapper_.get(), purpose, 0);
    Snapshot("12", 1, 1);
    const auto context = Key();
    EXPECT_EQ(context.input_field_type(), purpose == IBUS_INPUT_PURPOSE_PHONE
                                              ? commands::Context::TEL
                                              : commands::Context::NUMBER);
    EXPECT_FALSE(context.has_preceding_text());
    EXPECT_FALSE(context.local_lexicon_normal_input());
  }
}

TEST_F(IBusInputTest, TimerRejectsUnguardedAndUnrelatedCommands) {
  commands::Output output;
  auto* callback = output.mutable_callback();
  callback->set_delay_millisec(5000);
  auto* cmd = callback->mutable_session_command();
  cmd->set_type(commands::SessionCommand::APPLY_LIVE_CONVERSION);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 0);
  cmd->set_type(commands::SessionCommand::UNDO);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 0);
  callback->set_delay_millisec(0);
  cmd->set_type(commands::SessionCommand::RESUME_COMMAND_SEQUENCE);
  cmd->set_command_sequence_generation(9);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 1);
}

TEST_F(IBusInputTest, NativeConversionStatusFollowsMaterializedPreedit) {
  commands::Output output;
  output.mutable_preedit()->set_cursor(1);
  auto* segment = output.mutable_preedit()->add_segment();
  segment->set_value("文");
  segment->set_key("ぶん");
  segment->set_value_length(1);
  auto update = [&]() {
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    return PanelAndDocumentSignals();
  };
  const auto reading = update();
  ASSERT_EQ(reading.size(), 1);
  EXPECT_TRUE(reading.front() == "aux Composing" ||
              reading.front() == "aux 入力中");
  output.set_live_conversion(true);
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん  Mozc"});
  output.set_zenz_live_correction_pending(true);
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん  AI…"});
  output.set_zenz_live_correction_pending(false);
  output.set_zenz_live_correction_applied(true);
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん  AI"});
  auto* window = output.mutable_candidate_window();
  window->set_focused_index(0);
  window->set_size(1);
  window->set_position(0);
  auto* row = window->add_candidate();
  row->set_id(1);
  row->set_index(0);
  row->set_value("文");
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん"});
  output.clear_candidate_window();
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_TRUE(update().empty());
}

TEST_F(IBusInputTest, IncognitoPreservesReadingWithoutStatusOrActions) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_incognito_mode(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  commands::Output output;
  output.set_live_conversion(true);
  output.set_zenz_live_correction_pending(true);
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(1);
  auto* segment = preedit->add_segment();
  segment->set_value("文");
  segment->set_value_length(1);
  segment->set_key("ぶん");
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux ぶん"});
  EXPECT_TRUE(keys_.empty());
}

TEST_F(IBusInputTest, ReadingAndFooterRespectConfigAndPrivacy) {
  commands::Output output;
  output.set_live_conversion(true);
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(2);
  auto* segment = preedit->add_segment();
  segment->set_value("東京");
  segment->set_value_length(2);
  segment->set_key("とうきょう");
  output.mutable_candidate_window()->mutable_footer()->set_label("変換");
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_EQ(PanelAndDocumentSignals(),
            std::vector<std::string>{"aux とうきょう  Mozc  変換"});
  output.clear_candidate_window();
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  mozc_engine_->FocusOut(wrapper_.get());
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_show_live_conversion_ruby_window(false);
    config->set_show_conversion_status_indicator(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, UndoRequiresAnObservedEditBeforeRollingBackLearning) {
  using Cmd = commands::SessionCommand;
  struct Case {
    const char* before;
    uint32_t cursor;
    uint32_t anchor;
    const char* after;
    uint32_t caret;
    bool accepted;
  };
  constexpr Case kCases[] = {
      // The first post-commit report cannot identify an unknown edit.
      {nullptr, 0, 0, "前東京後", 3, false},
      // The application refused the replacement, then collapsed either
      // selection at the end of a different occurrence of the same word.
      {"前東京京都後", 3, 5, "前東京京都後", 3, false},
      {"前東京京都後", 5, 3, "前東京京都後", 3, false},
      // Matching the predicted caret alone is insufficient. A move over
      // existing text has the wrong length; reselecting identical text
      // and merely collapsing it is indistinguishable from a replacement.
      {"前東京後", 1, 1, "前東京後", 3, false},
      {"前東京後", 1, 3, "前東京後", 3, false},
      // Genuine replacements in both directions, including a length change.
      {"前東京京都後", 3, 5, "前東京東京後", 5, true},
      {"前東京京都後", 5, 3, "前東京東京後", 5, true},
      {"前大阪府後", 4, 1, "前東京後", 3, true},
  };
  for (const auto& test : kCases) {
    SCOPED_TRACE(&test - kCases);
    if (test.before) Snapshot(test.before, test.cursor, test.anchor);
    commands::Output commit;
    commit.mutable_result()->set_type(commands::Result::STRING);
    commit.mutable_result()->set_value("東京");
    mozc_engine_peer().UpdateAll(wrapper_.get(), commit);
    ASSERT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
    Snapshot(test.after, test.caret, test.caret);
    EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
        .WillOnce([](const auto&, const auto&, commands::Output* out) {
          out->set_consumed(true);
          out->mutable_callback()->mutable_session_command()->set_type(Cmd::UNDO);
          return true;
        });
    if (test.accepted) {
      EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
          .WillOnce([](const Cmd& cmd, const auto&, commands::Output* out) {
            EXPECT_EQ(cmd.type(), Cmd::UNDO);
            out->mutable_deletion_range()->set_offset(-2);
            out->mutable_deletion_range()->set_length(2);
            return true;
          });
    } else {
      EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
    }
    ASSERT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_BackSpace,
                                              14, IBUS_CONTROL_MASK));
    if (test.accepted) {
      EXPECT_EQ(PanelAndDocumentSignals(),
                std::vector<std::string>{"delete -2 2"});
    } else {
      EXPECT_TRUE(PanelAndDocumentSignals().empty());
    }
  }
}

TEST_F(IBusInputTest, PreeditUndoCannotRetargetANewSelection) {
  Snapshot("前東京後", 1, 1);
  commands::Output request = Kana();
  request.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::UNDO);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto& command, const auto&, commands::Output* out) {
        EXPECT_EQ(command.type(), commands::SessionCommand::UNDO);
        Snapshot("前東京後", 1, 3);
        *out = Kana();  // A preedit-only Undo has no deletion range.
        return true;
      });
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  EXPECT_EQ(TakePreeditSignals(), (std::vector<std::string>{"あ", "clear"}));
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
}

TEST_F(IBusInputTest, PreeditUndoAllowsIdenticalCaretEcho) {
  Snapshot("前東京後", 1, 1);
  commands::Output request = Kana();
  request.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::UNDO);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto& command, const auto&, commands::Output* out) {
        EXPECT_EQ(command.type(), commands::SessionCommand::UNDO);
        Snapshot("前東京後", 1, 1);
        *out = Kana();
        return true;
      });
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  EXPECT_EQ(TakePreeditSignals(), (std::vector<std::string>{"あ", "あ"}));
  EXPECT_TRUE(mozc_engine_peer().surrounding_());
}

TEST_F(IBusInputTest, StaleUndoNeverMutatesLearningOrDeletesText) {
  Snapshot("", 0, 0);
  commands::Output commit;
  commit.mutable_result()->set_type(commands::Result::STRING);
  commit.mutable_result()->set_value("日本語");
  mozc_engine_peer().UpdateAll(wrapper_.get(), commit);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  commands::Output request;
  request.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::UNDO);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto& cmd, const auto&, auto*) {
        EXPECT_EQ(cmd.type(), commands::SessionCommand::RESET_CONTEXT);
        return true;
      });
  Snapshot("英会話", 3, 3);
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  mozc_engine_->Reset(wrapper_.get());
  Snapshot("日本語", 3, 3);
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, UndoRequiresFreshSnapshotAndValidPrecedingRange) {
  Snapshot("", 0, 0);
  commands::Output commit;
  commit.mutable_result()->set_type(commands::Result::STRING);
  commit.mutable_result()->set_value("𠮷田");
  mozc_engine_peer().UpdateAll(wrapper_.get(), commit);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  commands::Output request;
  request.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::UNDO);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto& cmd, const auto&, commands::Output* output) {
        EXPECT_EQ(cmd.type(), commands::SessionCommand::UNDO);
        auto* range = output->mutable_deletion_range();
        range->set_offset(-2);
        range->set_length(2);
        return true;
      });
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  Snapshot("𠮷田", 0, 2);
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  Snapshot("𠮷田", 2, 2);
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"delete -2 2"});
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, FirstSelectionCannotAuthorizeAnotherOccurrence) {
  CheckPhysicalUndo(/*moved=*/true, /*selected_first=*/true);
}

TEST_F(IBusInputTest, PhysicalUndoRejectsMoveBeforeKey) {
  CheckPhysicalUndo(/*moved=*/true);
}

TEST_F(IBusInputTest, PhysicalUndoAcceptsDuplicateNotification) {
  CheckPhysicalUndo(/*moved=*/false);
}

TEST_F(IBusInputTest, UndoCannotRetargetAnotherOccurrenceOfTheSameWord) {
  using Cmd = commands::SessionCommand;
  // The cursor initially follows the second occurrence. Both positions
  // would pass a check of the committed suffix alone.
  for (const bool during_key : {true, false}) {
    SCOPED_TRACE(during_key);
    Snapshot("𠮷田と", 3, 3);
    commands::Output commit;
    commit.mutable_result()->set_type(commands::Result::STRING);
    commit.mutable_result()->set_value("𠮷田");
    mozc_engine_peer().UpdateAll(wrapper_.get(), commit);
    EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
    Snapshot("𠮷田と𠮷田", 5, 5);
    EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
        .WillOnce([this, during_key](const auto&, const auto&,
                                    commands::Output* out) {
          if (during_key) Snapshot("𠮷田と𠮷田", 2, 2);
          out->set_consumed(true);
          auto* action = out->mutable_callback()->mutable_session_command();
          action->set_type(Cmd::UNDO);
          return true;
        });
    if (during_key) {
      EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
    } else {
      EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
          .WillOnce([this](const Cmd& cmd, const auto&, commands::Output* out) {
            EXPECT_EQ(cmd.type(), Cmd::UNDO);
            Snapshot("𠮷田と𠮷田", 2, 2);
            out->mutable_deletion_range()->set_offset(-2);
            out->mutable_deletion_range()->set_length(2);
            return true;
          });
    }
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_BackSpace,
                                              14, IBUS_CONTROL_MASK));
    EXPECT_TRUE(PanelAndDocumentSignals().empty());
  }
}

TEST_F(IBusInputTest, InvalidDeletionNeverAppliesAccompanyingCommit) {
  commands::Output output;
  output.mutable_result()->set_value("文");
  output.mutable_result()->set_type(commands::Result::NONE);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  output.mutable_result()->set_type(commands::Result::STRING);
  auto* range = output.mutable_deletion_range();
  range->set_offset(-2);
  range->set_length(2);
  Snapshot("文", 1, 1);
  EXPECT_FALSE(mozc_engine_peer().UpdateAll(wrapper_.get(), output));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, PreeditAttributesAndCaretUseDisplayedCodePoints) {
  mozc_engine_->FocusOut(wrapper_.get());
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* cfg) {
    cfg->set_use_custom_preedit_text_color(true);
    cfg->set_preedit_text_color(0x234567);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  TakePreeditSignals();
  commands::Output output;
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(0xffffffffu);
  for (const char* text : {"𠮷", "が", "a"}) {
    auto* part = preedit->add_segment();
    part->set_value(text);
    part->set_value_length(9);  // Stale metadata must not shift later runs.
    part->set_annotation(commands::Preedit::Segment::UNDERLINE);
  }
  const std::vector<Color> expected{
      {IBUS_ATTR_TYPE_FOREGROUND, 0x234567, 0, 1},
      {IBUS_ATTR_TYPE_FOREGROUND, 0x234567, 1, 3},
      {IBUS_ATTR_TYPE_FOREGROUND, 0x234567, 3, 4}};
  for (const bool live : {false, true}) {
    preedit->set_highlighted_position(live ? 0 : 99);
    output.set_live_conversion(live);
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"𠮷がa"});
    EXPECT_EQ(last_preedit_cursor_, 4);
    EXPECT_EQ(colors_, expected);
  }
}

TEST_F(IBusInputTest, PendingRomanUsesKnownBackgroundAndBoundedContrast) {
  commands::Output output;
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(2);
  for (const char* value : {"あ", "k"}) {
    auto* segment = preedit->add_segment();
    segment->set_value(value);
    segment->set_value_length(1);
    segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  }
  preedit->mutable_segment(1)->set_is_pending_roman(true);
  const auto check = [&](std::optional<uint32_t> background, uint32_t dim,
                         std::optional<uint32_t> expected) {
    mozc_engine_->FocusOut(wrapper_.get());
    EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([&](config::Config* cfg) {
      cfg->set_dim_pending_roman_input(true);
      cfg->set_pending_roman_dimness_percent(dim);
      if (background) {
        cfg->set_use_custom_preedit_background_color(true);
        cfg->set_preedit_background_color(*background);
      }
      return true;
    });
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    TakePreeditSignals();
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あk"});
    std::vector<Color> wanted;
    if (background) {
      wanted.push_back({IBUS_ATTR_TYPE_BACKGROUND, *background, 0, 1});
      // The raw letter must also stay legible on a supplied black/white
      // background, regardless of the application's default foreground.
      wanted.push_back({IBUS_ATTR_TYPE_FOREGROUND, *background ^ 0xffffffu, 0, 1});
      wanted.push_back({IBUS_ATTR_TYPE_BACKGROUND, *background, 1, 2});
    }
    if (expected) wanted.push_back({IBUS_ATTR_TYPE_FOREGROUND, *expected, 1, 2});
    EXPECT_EQ(colors_, wanted);
  };
  check(0xffffff, 0, 0x000000);
  check(0xffffff, 50, 0x3b3b3b);
  check(0xffffff, 100, 0x767676);
  check(0x000000, 101, 0x757575);
  check(std::nullopt, 85, std::nullopt);
}

TEST_F(IBusInputTest, HighlightResolvesOnlyTheMissingColorAtConfigRefresh) {
  commands::Output output;
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(2);
  auto* segment = preedit->add_segment();
  segment->set_value("𠮷田");
  segment->set_value_length(2);
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  const auto check = [&](std::optional<uint32_t> fg,
                         std::optional<uint32_t> bg, uint32_t expected_fg,
                         uint32_t expected_bg) {
    mozc_engine_->FocusOut(wrapper_.get());
    EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([&](config::Config* config) {
      if (fg) {
        config->set_use_custom_preedit_target_text_color(true);
        config->set_preedit_target_text_color(*fg);
      }
      if (bg) {
        config->set_use_custom_preedit_target_background_color(true);
        config->set_preedit_target_background_color(*bg);
      }
      return true;
    });
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    TakePreeditSignals();
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"𠮷田"});
    const std::vector<Color> expected = {
        {IBUS_ATTR_TYPE_BACKGROUND, expected_bg, 0, 2},
        {IBUS_ATTR_TYPE_FOREGROUND, expected_fg, 0, 2}};
    EXPECT_EQ(colors_, expected);
  };
  check(std::nullopt, 0xff010203, 0xffffff, 0x010203);
  check(0xffffff, std::nullopt, 0xffffff, 0);
  check(0x123456, std::nullopt, 0x123456, 0xd1eaff);
  check(0x123456, 0x111111, 0x123456, 0x111111);
  check(std::nullopt, std::nullopt, 0, 0xd1eaff);
}

TEST_F(IBusInputTest, WholeScopeStylesAllClausesAndFocusedScopeRestoresInput) {
  using Preedit = commands::Preedit;
  mozc_engine_->FocusOut(wrapper_.get());
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_use_custom_preedit_text_color(true);
    config->set_preedit_text_color(0x123456);
    config->set_use_custom_preedit_target_text_color(true);
    config->set_preedit_target_text_color(0x08090a);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  TakePreeditSignals();
  commands::Output output;
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(2);
  auto* first = preedit->add_segment();
  first->set_value("東");
  first->set_value_length(1);
  first->set_annotation(Preedit::Segment::HIGHLIGHT);
  auto* last = preedit->add_segment();
  last->set_value("へ");
  last->set_value_length(1);
  last->set_annotation(Preedit::Segment::UNDERLINE);
  for (bool whole : {true, false}) {
    preedit->set_transliteration_scope(
        whole ? Preedit::TRANSLITERATION_SCOPE_WHOLE
              : Preedit::TRANSLITERATION_SCOPE_FOCUSED);
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"東へ"});
    const std::vector<Color> expected = {
        {IBUS_ATTR_TYPE_BACKGROUND, 0xd1eaff, 0, 1},
        {IBUS_ATTR_TYPE_FOREGROUND, 0x08090a, 0, 1},
        {IBUS_ATTR_TYPE_FOREGROUND, whole ? 0x08090au : 0x123456u, 1, 2}};
    EXPECT_EQ(colors_, expected);
  }
}

TEST_F(IBusInputTest, CorrectionColorsApplyByCodePointAndSkipPendingRoman) {
  mozc_engine_->FocusOut(wrapper_.get());
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_use_custom_preedit_text_color(true);
    config->set_preedit_text_color(0x123456);
    config->set_use_custom_preedit_target_text_color(true);
    config->set_preedit_target_text_color(0x08090a);
    config->set_use_custom_preedit_target_background_color(true);
    config->set_preedit_target_background_color(0xabcdef);
    config->set_use_custom_zenz_live_correction_text_color(true);
    config->set_zenz_live_correction_text_color(0xff010203);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  commands::Output output;
  output.set_live_conversion(true);
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(3);
  auto* first = preedit->add_segment();
  first->set_annotation(commands::Preedit::Segment::UNDERLINE);
  first->set_is_stable_mozc_clause(true);
  first->set_value("𠮷田");
  first->set_value_length(2);
  auto* last = preedit->add_segment();
  last->set_annotation(commands::Preedit::Segment::UNDERLINE);
  last->set_is_pending_roman(true);
  last->set_value("k");
  last->set_value_length(1);
  for (bool applied : {false, true}) {
    output.set_zenz_live_correction_applied(applied);
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"𠮷田k"});
    const std::vector<Color> expected = {
        {IBUS_ATTR_TYPE_BACKGROUND, 0xabcdef, 0, 2},
        {IBUS_ATTR_TYPE_FOREGROUND, applied ? 0x010203u : 0x08090au, 0, 2},
        {IBUS_ATTR_TYPE_FOREGROUND, 0x123456, 2, 3}};
    EXPECT_EQ(colors_, expected);
  }
}

TEST_F(IBusInputTest, CandidateActionsAreSingleUseAndBoundToVisiblePage) {
  using Cmd = commands::SessionCommand;
  commands::Output output;
  auto* window = output.mutable_candidate_window();
  window->set_size(1);
  window->set_focused_index(0);
  window->set_position(0);
  window->set_pin_reading("かな");
  auto* row = window->add_candidate();
  row->set_value("仮名");
  row->set_index(0);
  row->set_id(17);
  row->set_pin_eligible(true);
  row->mutable_annotation()->set_deletable(true);
  row->mutable_annotation()->set_display_value("表示");
  auto show = [&]() {
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    PanelAndDocumentSignals();
  };
  const auto activate = [&](std::string key) {
    mozc_engine_->PropertyActivate(wrapper_.get(), key.c_str(),
                                   PROP_STATE_UNCHECKED);
    PanelAndDocumentSignals();
  };
  show();
  ASSERT_EQ(keys_.size(), 2);
  const auto old = keys_;
  show();
  ASSERT_EQ(keys_.size(), 2);
  ASSERT_NE(keys_, old);
  std::vector<int> seen;
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .Times(3)
      .WillRepeatedly([&](const Cmd& cmd, const auto&, auto* out) {
        seen.push_back(cmd.type());
        EXPECT_EQ(cmd.id(), 17);
        if (cmd.type() == Cmd::DELETE_CANDIDATE_FROM_HISTORY) {
          EXPECT_FALSE(cmd.has_text());
        } else {
          EXPECT_EQ(cmd.pin_reading(), "かな");
          EXPECT_EQ(cmd.text(), "仮名");
        }
        row->set_pinned(cmd.type() == Cmd::PIN_CANDIDATE);
        *out = output;
        return true;
      });
  activate(old.front());
  const auto current = keys_.front();
  activate(current);
  activate(current);
  ASSERT_EQ(keys_.size(), 2);
  activate(keys_.front());
  ASSERT_EQ(keys_.size(), 2);
  activate(keys_.back());
  ASSERT_EQ(keys_.size(), 2);
  const auto stale = keys_.front();
  Snapshot("文", 1, 1);
  Snapshot("別", 0, 0);
  activate(stale);
  EXPECT_TRUE(keys_.empty());
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const auto&, auto*) {
        EXPECT_EQ(cmd.type(), Cmd::RESET_CONTEXT);
        return true;
      });
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  show();
  EXPECT_TRUE(keys_.empty());
  activate(stale);
  const std::vector<int> expected{Cmd::PIN_CANDIDATE, Cmd::UNPIN_CANDIDATE,
                                  Cmd::DELETE_CANDIDATE_FROM_HISTORY};
  EXPECT_EQ(seen, expected);
}

TEST_F(IBusInputTest, AmbiguousPageClearsOldActionsAndKeepsComposition) {
  commands::Output output;
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(1);
  auto* segment = preedit->add_segment();
  segment->set_value("文");
  segment->set_value_length(1);
  auto* window = output.mutable_candidate_window();
  window->set_size(2);
  window->set_position(0);
  window->set_focused_index(0);
  for (int i = 0; i < 2; ++i) {
    auto* row = window->add_candidate();
    row->set_index(i);
    row->set_id(i - 1);
    row->set_value(i == 0 ? "文" : "分");
    row->mutable_annotation()->set_deletable(true);
  }
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  for (int i = 0; i < 3; ++i) {
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    TakePreeditSignals();
    ASSERT_EQ(keys_.size(), 1);
    const auto stale = keys_[0];
    auto invalid = output;
    auto* page = invalid.mutable_candidate_window();
    if (i == 0) page->mutable_candidate(1)->set_id(-1);
    if (i == 1) page->mutable_candidate(1)->set_index(0);
    if (i == 2) page->set_focused_index(2);
    mozc_engine_peer().UpdateAll(wrapper_.get(), invalid);
    for (const auto& text : TakePreeditSignals()) EXPECT_EQ(text, "文");
    EXPECT_TRUE(keys_.empty());
    mozc_engine_->CandidateClicked(wrapper_.get(), 0, 1, 0);
    mozc_engine_->PageDown(wrapper_.get());
    mozc_engine_->PropertyActivate(wrapper_.get(), stale.c_str(),
                                   PROP_STATE_UNCHECKED);
    EXPECT_TRUE(PanelAndDocumentSignals().empty());
  }
}

static commands::Output PinnedRow() {
  commands::Output output;
  auto* status = output.mutable_status();
  status->set_activated(true);
  status->set_mode(commands::HIRAGANA);
  auto* window = output.mutable_candidate_window();
  window->set_size(1);
  window->set_focused_index(0);
  window->set_position(0);
  window->set_pin_reading("かな");
  auto* row = window->add_candidate();
  row->set_value("仮名");
  row->set_index(0);
  row->set_id(17);
  row->set_pin_eligible(true);
  row->mutable_annotation()->set_display_value("表示");
  return output;
}

TEST_F(IBusInputTest, AlternateCandidateMenuRequiresExactOptInChord) {
  using Config = config::Config;
  const auto focus = [&](Config::LinuxCandidateMenuKey binding) {
    mozc_engine_->FocusOut(wrapper_.get());
    EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([&](Config* cfg) {
      cfg->set_linux_candidate_menu_key(binding);
      return true;
    });
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    Snapshot("本文", 2, 2);
    mozc_engine_peer().UpdateAll(wrapper_.get(), PinnedRow());
    PanelAndDocumentSignals();
  };
  const auto press = [&](uint key, uint mods) {
    return mozc_engine_->ProcessKeyEvent(wrapper_.get(), key, 0, mods);
  };
  const auto normal = [&](uint mods) {
    EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
        .WillOnce([](const auto& key, const auto&, auto* out) {
          EXPECT_EQ(key.special_key(), commands::KeyEvent::F10);
          out->set_consumed(true);
          return true;
        });
    EXPECT_TRUE(press(IBUS_KEY_F10, mods));
  };
  focus(Config::MENU_KEY_ONLY);
  normal(IBUS_SHIFT_MASK);
  focus(Config::NO_CANDIDATE_MENU_KEY);
  EXPECT_FALSE(press(IBUS_KEY_Menu, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_EQ(keys_.size(), 1);
  normal(IBUS_SHIFT_MASK);
  focus(Config::MENU_KEY_OR_SHIFT_F10);
  normal(IBUS_SHIFT_MASK | IBUS_CONTROL_MASK);
  focus(Config::MENU_KEY_OR_SHIFT_F10);
  normal(0);
  focus(Config::MENU_KEY_OR_SHIFT_F10);
  const uint mods = IBUS_SHIFT_MASK | IBUS_LOCK_MASK | IBUS_MOD2_MASK;
  const auto toggle = [&] {
    EXPECT_FALSE(press(IBUS_KEY_Shift_L, 0));
    EXPECT_TRUE(press(IBUS_KEY_F10, mods));
    EXPECT_FALSE(press(IBUS_KEY_F10, mods | IBUS_RELEASE_MASK));
    EXPECT_FALSE(press(IBUS_KEY_Shift_L, mods | IBUS_RELEASE_MASK));
    return PanelAndDocumentSignals();
  };
  const auto open = toggle();
  ASSERT_EQ(open.size(), 1);
  EXPECT_TRUE(open.front().starts_with("aux Menu  P: "));
  EXPECT_EQ(toggle(), std::vector<std::string>{"hide"});
  EXPECT_EQ(keys_.size(), 1);
}

TEST_F(IBusInputTest, MenuKeysUsePropertyOfCurrentDocumentOnly) {
  using Cmd = commands::SessionCommand;
  const auto output = PinnedRow();
  Snapshot("本文", 2, 2);
  const auto show = [&]() {
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    PanelAndDocumentSignals();
  };
  const auto press = [&](uint key) {
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), key, 0, 0));
    return PanelAndDocumentSignals();
  };
  show();
  ASSERT_EQ(keys_.size(), 1);
  const auto key = keys_[0];
  auto signals = press(IBUS_KEY_Menu);
  ASSERT_EQ(signals.size(), 1);
  EXPECT_TRUE(signals.front().starts_with("aux Menu  P: "));
  EXPECT_EQ(signals.front().find("D: "), std::string::npos);
  EXPECT_EQ(press(IBUS_KEY_Escape), std::vector<std::string>{"hide"});
  press(IBUS_KEY_Menu);
  Snapshot("変更", 2, 2);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_TRUE(keys_.empty());
  show();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([&](const Cmd& cmd, const auto&, auto* out) {
        EXPECT_EQ(cmd.type(), Cmd::PIN_CANDIDATE);
        EXPECT_EQ(cmd.text(), "仮名");
        EXPECT_EQ(cmd.pin_reading(), "かな");
        EXPECT_EQ(cmd.id(), 17);
        *out = output;
        return true;
      });
  mozc_engine_->PropertyActivate(wrapper_.get(), key.c_str(),
                                 PROP_STATE_UNCHECKED);
  ASSERT_EQ(keys_.size(), 1);
  const auto before = keys_.front();
  press(IBUS_KEY_Menu);
  press(IBUS_KEY_p);
  ASSERT_EQ(keys_.size(), 1);
  EXPECT_NE(keys_.front(), before);
  mozc_engine_->PropertyActivate(wrapper_.get(), before.c_str(),
                                 PROP_STATE_UNCHECKED);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

static commands::Output UsageRow() {
  commands::Output output;
  output.mutable_status()->set_activated(true);
  output.mutable_status()->set_mode(commands::HIRAGANA);
  auto* window = output.mutable_candidate_window();
  window->set_position(0);
  window->set_size(1);
  window->set_focused_index(0);
  auto* row = window->add_candidate();
  row->set_index(0);
  row->set_id(12);
  row->set_value("上がる");
  row->set_information_id(9);
  auto* list = window->mutable_usages();
  list->set_category(commands::USAGE);
  list->set_focused_index(0);
  auto* entry = list->add_information();
  entry->set_id(9);
  entry->add_candidate_id(12);
  entry->set_description(std::string(32, 'a') + std::string(32, 'b') + "末");
  return output;
}

class IBusUsageDelayTest : public IBusInputTest {
 protected:
  void ShowPending(const char* gloss, bool guide = false) {
    auto output = UsageRow();
    auto* window = output.mutable_candidate_window();
    window->mutable_footer()->set_index_visible(guide);
    auto* usage = window->mutable_usages();
    usage->set_delay(1);
    usage->mutable_information(0)->set_description(gloss);
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  }

  std::vector<std::string> Expire() {
    // Signal collection is synchronous. Dispatch the default context only
    // after the operation under test, with the 1 ms timeout already due.
    g_usleep(2 * G_TIME_SPAN_MILLISECOND);
    while (g_main_context_iteration(nullptr, FALSE)) {}
    return PanelAndDocumentSignals();
  }

  std::vector<std::string> Press(uint key) {
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), key, 0, 0));
    return PanelAndDocumentSignals();
  }
};

TEST_F(IBusUsageDelayTest, OnlyLatestPageAppearsAndEchoKeepsItsTicket) {
  Snapshot("本文", 2, 2);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  ShowPending("前");
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ShowPending("後", true);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux 1/1"});
  ASSERT_EQ(keys_.size(), 1);
  const auto tickets = keys_;
  Snapshot("本文", 2, 2);
  EXPECT_EQ(Expire(), std::vector<std::string>{"aux 1/1  後"});
  EXPECT_EQ(keys_, tickets);
  EXPECT_TRUE(TakePreeditSignals().empty());
}

TEST_F(IBusUsageDelayTest, MenuAndDetailsOwnTheLineUntilClosed) {
  Snapshot("本文", 2, 2);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  ShowPending("用例", true);
  const std::vector<std::string> guide = {"aux 1/1"};
  EXPECT_EQ(PanelAndDocumentSignals(), guide);
  ASSERT_EQ(Press(IBUS_KEY_Menu).size(), 1);
  EXPECT_EQ(Press(IBUS_KEY_Escape), guide);
  ASSERT_EQ(Press(IBUS_KEY_Menu).size(), 1);
  const auto detail = Press(IBUS_KEY_u);
  ASSERT_EQ(detail.size(), 1);
  EXPECT_TRUE(detail.front().ends_with(" 1/1  用例"));
  EXPECT_TRUE(Expire().empty());
  EXPECT_EQ(Press(IBUS_KEY_Escape), std::vector<std::string>{"aux 1/1  用例"});
  ShowPending("新規");
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  ASSERT_EQ(Press(IBUS_KEY_Menu).size(), 1);
  EXPECT_TRUE(Expire().empty());
  EXPECT_EQ(Press(IBUS_KEY_Escape), std::vector<std::string>{"aux 新規"});
  EXPECT_TRUE(TakePreeditSignals().empty());
}

TEST_F(IBusUsageDelayTest, SelectionAndPrivateTransitionRevokePendingText) {
  Snapshot("本文", 2, 2);
  ShowPending("選択前");
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_EQ(keys_.size(), 1);
  Snapshot("本文", 2, 0);
  EXPECT_TRUE(Expire().empty());
  EXPECT_TRUE(keys_.empty());
  Snapshot("本文", 2, 2);
  ShowPending("公開中");
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_EQ(keys_.size(), 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto& command, const auto&, auto*) {
        EXPECT_EQ(command.type(), commands::SessionCommand::RESET_CONTEXT);
        return true;
      });
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  EXPECT_TRUE(Expire().empty());
  EXPECT_TRUE(keys_.empty());
  EXPECT_TRUE(TakePreeditSignals().empty());
}

TEST_F(IBusUsageDelayTest, EarlyCloseRestoresHiddenLineForDefaultDelay) {
  Snapshot("本文", 2, 2);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  // No footer and no explicit delay. Until the main context dispatches the
  // timer, the auxiliary line belongs solely to the on-demand detail view.
  mozc_engine_peer().UpdateAll(wrapper_.get(), UsageRow());
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_EQ(Press(IBUS_KEY_Menu).size(), 1);
  const auto detail = Press(IBUS_KEY_u);
  ASSERT_EQ(detail.size(), 1);
  EXPECT_TRUE(detail.front().ends_with(" 1/3  " + std::string(32, 'a')));
  EXPECT_EQ(Press(IBUS_KEY_Escape), std::vector<std::string>{"hide"});
  EXPECT_TRUE(TakePreeditSignals().empty());
}

TEST_F(IBusUsageDelayTest, FocusOutRevokesPendingText) {
  Snapshot("本文", 2, 2);
  ShowPending("移動前");
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_EQ(keys_.size(), 1);
  mozc_engine_->FocusOut(wrapper_.get());
  EXPECT_TRUE(Expire().empty());
  EXPECT_TRUE(keys_.empty());
  EXPECT_TRUE(TakePreeditSignals().empty());
}

class IBusRendererMenuTest : public IBusInputTest {
 protected:
  void SetUp() override {
    IBusInputTest::SetUp();
    if (HasFatalFailure()) return;
    // Select the external display without connecting to the host desktop.
    mozc_engine_peer().use_mozc_candidate_window_() = true;
    wrapper_->GetEngine()->client_capabilities |= IBUS_CAP_PREEDIT_TEXT;
    ON_CALL(*display_, ExecCommand(_))
        .WillByDefault([this](const commands::RendererCommand& command) {
          rendered_ = command;
          return true;
        });
    Snapshot("本文", 2, 2);
    PanelAndDocumentSignals();
  }

  std::vector<std::string> Press(uint key) {
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), key, 0, 0));
    return PanelAndDocumentSignals();
  }

  commands::RendererCommand rendered_;
};

commands::Output SuggestionPage() {
  commands::Output page;
  page.set_consumed(true);
  auto* window = page.mutable_candidate_window();
  window->set_position(0);
  window->set_size(2);
  window->set_page_size(2);
  window->set_category(commands::SUGGESTION);
  window->set_candidate_page_generation(29);
  for (int i = 0; i < 2; ++i) {
    auto* item = window->add_candidate();
    item->set_index(i);
    item->set_id(18 + i);
    item->set_value(i ? "仮名" : "かな");
  }
  return page;
}

void AddPendingConversion(commands::Output* page) {
  auto* callback = page->mutable_callback();
  callback->set_delay_millisec(5000);
  auto* command = callback->mutable_session_command();
  command->set_type(commands::SessionCommand::APPLY_LIVE_CONVERSION);
  command->set_live_conversion_generation(42);
  command->set_live_conversion_key("かな");
}

TEST_F(IBusRendererMenuTest, OnlyCurrentRendererGestureCommitsSuggestion) {
  using Cmd = commands::SessionCommand;
  auto page = SuggestionPage();
  AddPendingConversion(&page);
  mozc_engine_peer().UpdateAll(wrapper_.get(), page);
  ASSERT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 1);
  PanelAndDocumentSignals();
  ASSERT_TRUE(rendered_.visible());
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const auto& context, auto* out) {
        EXPECT_EQ(cmd.type(), Cmd::SUBMIT_CANDIDATE);
        EXPECT_EQ(cmd.candidate_page_generation(), 29);
        EXPECT_EQ(cmd.id(), 19);
        EXPECT_FALSE(cmd.has_text());
        EXPECT_TRUE(context.has_revision());
        EXPECT_TRUE(context.has_is_private_input());
        EXPECT_FALSE(context.is_private_input());
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("仮名");
        return true;
      });
  for (uint row : {2u, 1u, 1u}) {
    mozc_engine_peer().RendererCandidateClicked(wrapper_.get(), row);
  }
  EXPECT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 0);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
}

TEST_F(IBusRendererMenuTest, NativeAndLegacyRowsRemainSelectionOnly) {
  using Cmd = commands::SessionCommand;
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .Times(5)
      .WillRepeatedly([](const Cmd& cmd, const auto&, auto* out) {
        EXPECT_EQ(cmd.type(), Cmd::SELECT_CANDIDATE);
        EXPECT_EQ(cmd.id(), 18);
        EXPECT_FALSE(cmd.has_candidate_page_generation());
        out->set_consumed(true);
        return true;
      });
  for (int mode : {0, 1, 2, 3, 4}) {
    auto page = SuggestionPage();
    auto* window = page.mutable_candidate_window();
    if (mode == 1) window->clear_candidate_page_generation();
    if (mode == 2) window->set_focused_index(0);
    if (mode == 3) window->set_category(commands::CONVERSION);
    if (mode == 4) Snapshot("本文", 0, 2);
    mozc_engine_peer().UpdateAll(wrapper_.get(), page);
    if (mode == 0) {
      mozc_engine_->CandidateClicked(wrapper_.get(), 0, 1, 0);
    } else {
      mozc_engine_peer().RendererCandidateClicked(wrapper_.get(), 0);
    }
    EXPECT_TRUE(PanelAndDocumentSignals().empty());
  }
}

TEST_F(IBusRendererMenuTest, StaleSuggestionCannotEraseCompositionOrReplay) {
  using Cmd = commands::SessionCommand;
  auto page = Kana();
  *page.mutable_candidate_window() = SuggestionPage().candidate_window();
  AddPendingConversion(&page);
  mozc_engine_peer().UpdateAll(wrapper_.get(), page);
  ASSERT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 1);
  PanelAndDocumentSignals();
  preedits_.clear();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const auto&, auto* out) {
        EXPECT_EQ(cmd.type(), Cmd::SUBMIT_CANDIDATE);
        out->set_consumed(false);
        return true;
      });
  mozc_engine_peer().RendererCandidateClicked(wrapper_.get(), 0);
  mozc_engine_peer().RendererCandidateClicked(wrapper_.get(), 0);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_TRUE(preedits_.empty());
  EXPECT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 1);
  EXPECT_FALSE(rendered_.visible());
}

TEST_F(IBusRendererMenuTest, ChangedSelectionDiscardsSuggestionCommit) {
  using Cmd = commands::SessionCommand;
  mozc_engine_peer().UpdateAll(wrapper_.get(), SuggestionPage());
  PanelAndDocumentSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& cmd, const auto&, auto* out) {
        EXPECT_EQ(cmd.type(), Cmd::SUBMIT_CANDIDATE);
        Snapshot("本文", 0, 2);
        Snapshot("本文", 2, 2);
        out->set_consumed(true);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("かな");
        return true;
      });
  mozc_engine_peer().RendererCandidateClicked(wrapper_.get(), 0);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusRendererMenuTest, ReorientWithoutSendingAKeyOrReplacingThePage) {
  ASSERT_FALSE(writing_.empty());
  const auto ticket = writing_;
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  mozc_engine_->PropertyActivate(wrapper_.get(), ticket.c_str(),
                                 PROP_STATE_CHECKED);
  mozc_engine_peer().UpdateAll(wrapper_.get(), PinnedRow());
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_EQ(writing_, ticket);
  EXPECT_TRUE(vertical_checked_);
  const auto entries = keys_;
  ASSERT_TRUE(rendered_.visible());
  EXPECT_TRUE(rendered_.application_info().composition_target().vertical_writing());
  mozc_engine_->PropertyActivate(wrapper_.get(), ticket.c_str(),
                                 PROP_STATE_UNCHECKED);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_EQ(keys_, entries);
  ASSERT_TRUE(rendered_.visible());
  EXPECT_FALSE(rendered_.application_info().composition_target().vertical_writing());
}

static commands::Output ReadingRow(const std::string& reading) {
  auto output = UsageRow();
  output.mutable_candidate_window()->set_category(commands::CONVERSION);
  auto* preedit = output.mutable_preedit();
  preedit->set_highlighted_position(0);
  preedit->set_cursor(3);
  auto* part = preedit->add_segment();
  part->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  part->set_value("上がる");
  part->set_value_length(3);
  part->set_key(reading);
  return output;
}

TEST_F(IBusRendererMenuTest, ActiveCharacterFormsReadingLeavesWithPage) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_linux_show_focused_reading(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  Snapshot("本文", 2, 2);
  PanelAndDocumentSignals();
  auto output = ReadingRow("あがる");
  auto* window = output.mutable_candidate_window();
  window->clear_usages();
  window->set_category(commands::TRANSLITERATION);
  window->set_display_type(commands::MAIN);
  auto* row = window->mutable_candidate(0);
  row->clear_information_id();
  row->set_id(-2);
  row->set_value("アガル");
  output.mutable_preedit()->mutable_segment(0)->set_value("アガル");
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  ASSERT_TRUE(rendered_.visible());
  EXPECT_FALSE(rendered_.output().has_preedit());
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux あがる"});
  Snapshot("別", 1, 1);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(IBusRendererMenuTest, AutomaticReadingAndOnDemandGlossAreIndependent) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_show_live_conversion_ruby_window(false);
    config->set_linux_show_focused_reading(true);
    config->set_linux_show_usage_preview(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  Snapshot("本文", 2, 2);
  PanelAndDocumentSignals();
  auto output = ReadingRow("あがる");
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  ASSERT_TRUE(rendered_.visible());
  EXPECT_FALSE(rendered_.output().has_preedit());
  EXPECT_FALSE(rendered_.output().candidate_window().has_usages());
  const std::vector<std::string> expected = {"aux あがる"};
  EXPECT_EQ(PanelAndDocumentSignals(), expected);
  ASSERT_EQ(Press(IBUS_KEY_Menu).size(), 1);
  auto detail = Press(IBUS_KEY_u);
  ASSERT_EQ(detail.size(), 1);
  EXPECT_TRUE(detail.front().ends_with(" 1/3  " + std::string(32, 'a')));
  EXPECT_EQ(Press(IBUS_KEY_Escape), expected);
  Snapshot("別", 1, 1);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(IBusRendererMenuTest, LongReadingKeepsClustersAndRevokesOldTickets) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_show_live_conversion_ruby_window(false);
    config->set_linux_show_focused_reading(true);
    config->set_linux_show_usage_preview(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  Snapshot("本文", 2, 2);
  PanelAndDocumentSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  const std::string first = std::string(31, 'x') + "か\u3099";
  const std::string second(32, 'y');
  mozc_engine_peer().UpdateAll(wrapper_.get(), ReadingRow(first + second + "末"));
  const auto preview = PanelAndDocumentSignals();
  EXPECT_EQ(preview, std::vector<std::string>{"aux " + first + "…"});
  ASSERT_EQ(Press(IBUS_KEY_Menu).size(), 1);
  const auto head = Press(IBUS_KEY_r);
  ASSERT_EQ(head.size(), 1);
  EXPECT_TRUE(head[0].ends_with(" 1/3  " + first));
  ASSERT_EQ(keys_.size(), 3);  // Next, last, close.
  const auto next = keys_.front();
  const auto tail = Press(IBUS_KEY_End);
  ASSERT_EQ(tail.size(), 1);
  EXPECT_TRUE(tail[0].ends_with(" 3/3  末"));
  mozc_engine_->PropertyActivate(wrapper_.get(), next.c_str(),
                                 PROP_STATE_UNCHECKED);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_TRUE(Press(IBUS_KEY_Right).empty());
  const auto middle = Press(IBUS_KEY_Page_Up);
  ASSERT_EQ(middle.size(), 1);
  EXPECT_TRUE(middle[0].ends_with(" 2/3  " + second));
  EXPECT_EQ(Press(IBUS_KEY_Home), head);
  ASSERT_EQ(keys_.size(), 3);
  const auto last = keys_[1];
  mozc_engine_->PropertyActivate(wrapper_.get(), last.c_str(),
                                 PROP_STATE_UNCHECKED);
  EXPECT_EQ(PanelAndDocumentSignals(), tail);
  EXPECT_EQ(Press(IBUS_KEY_Menu), preview);
  Snapshot("変更", 2, 2);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_TRUE(keys_.empty());
}

TEST_F(IBusRendererMenuTest, ReadingIsLocalAndDisappearsWithItsPage) {
  auto output = ReadingRow("あがる");
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_FALSE(rendered_.output().has_preedit());
  ASSERT_EQ(keys_.size(), 2);
  const auto stale = keys_.back();
  auto prompt = Press(IBUS_KEY_Menu);
  ASSERT_EQ(prompt.size(), 1);
  EXPECT_NE(prompt.front().find("  R: "), std::string::npos);
  const auto reading = Press(IBUS_KEY_r);
  ASSERT_EQ(reading.size(), 1);
  EXPECT_TRUE(reading.front().ends_with("  あがる"));
  EXPECT_EQ(Press(IBUS_KEY_Escape), std::vector<std::string>{"hide"});
  mozc_engine_->PropertyActivate(wrapper_.get(), stale.c_str(),
                                 PROP_STATE_UNCHECKED);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_EQ(keys_.size(), 2);
  mozc_engine_->PropertyActivate(wrapper_.get(), keys_.back().c_str(),
                                 PROP_STATE_UNCHECKED);
  EXPECT_EQ(PanelAndDocumentSignals(), reading);
  Snapshot("別", 1, 1);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_TRUE(keys_.empty());
}

TEST_F(IBusRendererMenuTest, HideUsesOriginalWordAndRetiresOldProperty) {
  using Cmd = commands::SessionCommand;
  auto output = PinnedRow();
  auto* window = output.mutable_candidate_window();
  window->set_candidate_page_generation(15);
  window->mutable_candidate(0)->mutable_annotation()->set_suppressible(true);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_EQ(keys_.size(), 2);
  const auto first = keys_.back();
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .Times(2)
      .WillRepeatedly([&](const Cmd& cmd, const auto&, auto* out) {
        EXPECT_EQ(cmd.type(), Cmd::SUPPRESS_CANDIDATE);
        EXPECT_EQ(cmd.id(), 17);
        EXPECT_EQ(cmd.text(), "仮名");
        EXPECT_EQ(cmd.pin_reading(), "かな");
        EXPECT_EQ(cmd.candidate_page_generation(),
                  window->candidate_page_generation());
        window->set_candidate_page_generation(
            window->candidate_page_generation() + 1);
        *out = output;
        return true;
      });
  for (int i = 0; i < 2; ++i) {
    mozc_engine_->PropertyActivate(wrapper_.get(), first.c_str(),
                                   PROP_STATE_UNCHECKED);
    EXPECT_TRUE(PanelAndDocumentSignals().empty());
    EXPECT_EQ(window->candidate_page_generation(), 16);
  }
  const auto prompt = Press(IBUS_KEY_Menu);
  ASSERT_EQ(prompt.size(), 1);
  EXPECT_NE(prompt.front().find("  H: "), std::string::npos);
  EXPECT_EQ(prompt.front().find("  D: "), std::string::npos);
  EXPECT_EQ(Press(IBUS_KEY_H), std::vector<std::string>{"hide"});
  EXPECT_EQ(window->candidate_page_generation(), 17);
}

TEST_F(IBusRendererMenuTest, KeyboardActsOnOriginalRowOncePerPage) {
  using Cmd = commands::SessionCommand;
  auto output = PinnedRow();
  auto* row = output.mutable_candidate_window()->mutable_candidate(0);
  row->mutable_annotation()->set_deletable(true);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_TRUE(rendered_.visible());
  const auto& page = rendered_.output().candidate_window();
  ASSERT_EQ(page.candidate_size(), 1);
  EXPECT_EQ(page.candidate(0).id(), 17);
  EXPECT_EQ(page.candidate(0).annotation().display_value(), "表示");
  EXPECT_TRUE(rows_.empty());
  ASSERT_EQ(keys_.size(), 2);
  const auto stale = keys_.front();
  std::vector<int> seen;
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .Times(3)
      .WillRepeatedly([&](const Cmd& cmd, const auto&, auto* out) {
        seen.push_back(cmd.type());
        EXPECT_EQ(cmd.id(), 17);
        if (cmd.type() == Cmd::DELETE_CANDIDATE_FROM_HISTORY) {
          EXPECT_FALSE(cmd.has_text());
        } else {
          EXPECT_EQ(cmd.text(), "仮名");
          EXPECT_EQ(cmd.pin_reading(), "かな");
          row->set_pinned(cmd.type() == Cmd::PIN_CANDIDATE);
        }
        *out = output;
        return true;
      });
  for (uint key : {IBUS_KEY_p, IBUS_KEY_P, IBUS_KEY_d}) {
    const auto prompt = Press(IBUS_KEY_Menu);
    ASSERT_EQ(prompt.size(), 1);
    EXPECT_TRUE(prompt.front().starts_with("aux Menu  P: "));
    EXPECT_NE(prompt.front().find("  D: "), std::string::npos);
    EXPECT_EQ(Press(key), std::vector<std::string>{"hide"});
    const auto& refreshed = rendered_.output().candidate_window();
    ASSERT_EQ(refreshed.candidate_size(), 1);
    EXPECT_EQ(refreshed.candidate(0).id(), 17);
    EXPECT_EQ(refreshed.candidate(0).pinned(), key == IBUS_KEY_p);
    EXPECT_TRUE(rows_.empty());
    mozc_engine_->PropertyActivate(wrapper_.get(), stale.c_str(),
                                   PROP_STATE_UNCHECKED);
    EXPECT_TRUE(PanelAndDocumentSignals().empty());
  }
  EXPECT_EQ(seen, (std::vector<int>{Cmd::PIN_CANDIDATE, Cmd::UNPIN_CANDIDATE,
                                    Cmd::DELETE_CANDIDATE_FROM_HISTORY}));
}

TEST_F(IBusRendererMenuTest, BadgeKeepsReadingLocalAndRetiresOnPrivacy) {
  using Info = commands::RendererCommand::ApplicationInfo;
  wrapper_->GetEngine()->cursor_area = {50, 100, 0, 20};
  commands::Output output;
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(1);
  auto* segment = preedit->add_segment();
  segment->set_value("文");
  segment->set_value_length(1);
  segment->set_key("ぶん");
  output.set_live_conversion(true);
  const auto update = [&] {
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    return PanelAndDocumentSignals();
  };
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん"});
  ASSERT_TRUE(rendered_.visible());
  EXPECT_EQ(rendered_.application_info().linux_conversion_status(), Info::BADGE_MOZC);
  EXPECT_EQ(rendered_.output().ByteSizeLong(), 0);
  Snapshot("別の文書", 4, 4);
  EXPECT_FALSE(rendered_.visible());
  EXPECT_FALSE(rendered_.application_info().has_linux_conversion_status());
  PanelAndDocumentSignals();
  auto* window = output.mutable_candidate_window();
  window->set_category(commands::SUGGESTION);
  window->set_size(1);
  window->set_position(0);
  auto* row = window->add_candidate();
  row->set_id(1);
  row->set_index(0);
  row->set_value("文章");
  output.set_zenz_live_correction_pending(true);
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん"});
  EXPECT_FALSE(rendered_.output().has_preedit());
  EXPECT_TRUE(rendered_.output().has_candidate_window());
  EXPECT_EQ(rendered_.application_info().linux_conversion_status(), Info::BADGE_AI_PENDING);
  window->set_focused_index(0);
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん"});
  EXPECT_FALSE(rendered_.application_info().has_linux_conversion_status());
  window->clear_focused_index();
  output.set_zenz_live_correction_pending(false);
  output.set_zenz_live_correction_applied(true);
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん"});
  EXPECT_EQ(rendered_.application_info().linux_conversion_status(), Info::BADGE_AI);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_FALSE(rendered_.visible());
  EXPECT_FALSE(rendered_.application_info().has_linux_conversion_status());
  EXPECT_TRUE(update().empty());
  EXPECT_FALSE(rendered_.visible());
}

TEST_F(IBusRendererMenuTest, RubyRequiresConsentAndClearsOnTargetChange) {
  wrapper_->GetEngine()->cursor_area = {50, 100, 0, 20};
  commands::Output output;
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(1);
  auto* segment = preedit->add_segment();
  segment->set_value("文");
  segment->set_value_length(1);
  segment->set_key("ぶん");
  output.set_live_conversion(true);
  const auto update = [&] {
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    return PanelAndDocumentSignals();
  };
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん"});
  EXPECT_FALSE(rendered_.application_info().has_linux_live_reading());
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* cfg) {
    cfg->set_linux_ibus_ruby_window(true);
    cfg->set_show_live_conversion_ruby_window(true);
    cfg->set_show_conversion_status_indicator(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  Snapshot("本文", 2, 2);
  PanelAndDocumentSignals();
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん"});
  ASSERT_TRUE(rendered_.visible());
  EXPECT_EQ(rendered_.application_info().linux_live_reading(), "ぶん");
  EXPECT_FALSE(rendered_.application_info().has_linux_candidate_page());
  EXPECT_EQ(rendered_.output().ByteSizeLong(), 0);
  Snapshot("本文", 2, 0);
  EXPECT_FALSE(rendered_.visible());
  EXPECT_FALSE(rendered_.application_info().has_linux_live_reading());
  PanelAndDocumentSignals();
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん"});
  EXPECT_FALSE(rendered_.application_info().has_linux_live_reading());
  Snapshot("本文", 2, 2);
  update();
  EXPECT_TRUE(rendered_.application_info().has_linux_live_reading());
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  EXPECT_FALSE(rendered_.visible());
  EXPECT_FALSE(rendered_.application_info().has_linux_live_reading());
  update();
  EXPECT_FALSE(rendered_.application_info().has_linux_live_reading());
}

TEST_F(IBusRendererMenuTest, StatusStaysInAuxiliaryLineWithoutCaret) {
  wrapper_->GetEngine()->cursor_area = {};
  commands::Output output;
  auto* preedit = output.mutable_preedit();
  preedit->set_cursor(1);
  auto* segment = preedit->add_segment();
  segment->set_value("文");
  segment->set_value_length(1);
  segment->set_key("ぶん");
  const auto update = [&] {
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    return PanelAndDocumentSignals();
  };
  EXPECT_EQ(update(), std::vector<std::string>{ComposingSignal()});
  output.set_live_conversion(true);
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん  Mozc"});
  auto* window = output.mutable_candidate_window();
  window->set_category(commands::SUGGESTION);
  window->set_size(1);
  window->set_position(0);
  auto* row = window->add_candidate();
  row->set_id(1);
  row->set_index(0);
  row->set_value("文章");
  output.set_zenz_live_correction_pending(true);
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん  AI…"});
  ASSERT_TRUE(rendered_.visible());
  EXPECT_FALSE(rendered_.output().has_preedit());
  output.set_zenz_live_correction_pending(false);
  output.set_zenz_live_correction_applied(true);
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん  AI"});
  window->set_focused_index(0);
  EXPECT_EQ(update(), std::vector<std::string>{"aux ぶん"});
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  window->clear_focused_index();
  EXPECT_TRUE(update().empty());
  EXPECT_FALSE(rendered_.visible());
}

TEST_F(IBusRendererMenuTest, ExplicitUsageRestoresHiddenAuxiliaryLine) {
  mozc_engine_peer().UpdateAll(wrapper_.get(), UsageRow());
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_TRUE(rendered_.visible());
  EXPECT_TRUE(rows_.empty());
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  const auto prompt = Press(IBUS_KEY_Menu);
  ASSERT_EQ(prompt.size(), 1);
  EXPECT_TRUE(prompt.front().starts_with("aux Menu  U: "));
  const auto first = Press(IBUS_KEY_u);
  ASSERT_EQ(first.size(), 1);
  EXPECT_TRUE(first.front().ends_with(" 1/3  " + std::string(32, 'a')));
  const auto last = Press(IBUS_KEY_End);
  ASSERT_EQ(last.size(), 1);
  EXPECT_TRUE(last.front().ends_with(" 3/3  末"));
  EXPECT_EQ(Press(IBUS_KEY_Escape), std::vector<std::string>{"hide"});
  ASSERT_EQ(keys_.size(), 1);
  // The panel may also open usage directly, without a preceding Menu key.
  const std::string property = keys_.front();
  mozc_engine_->PropertyActivate(wrapper_.get(), property.c_str(),
                                 PROP_STATE_UNCHECKED);
  EXPECT_EQ(PanelAndDocumentSignals(), first);
  Snapshot("別", 1, 1);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_TRUE(keys_.empty());
  EXPECT_FALSE(rendered_.visible());
  EXPECT_FALSE(
      mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_Menu, 0, 0));
}

TEST_F(IBusRendererMenuTest, PrivateReadingRetiresPageAndDelayedCommands) {
  using Cmd = commands::SessionCommand;
  auto page = PinnedRow();
  *page.mutable_preedit() = Kana().preedit();
  auto* callback = page.mutable_callback();
  callback->set_delay_millisec(5000);
  auto* resume = callback->mutable_session_command();
  resume->set_type(Cmd::RESUME_COMMAND_SEQUENCE);
  resume->set_command_sequence_generation(23);
  mozc_engine_peer().UpdateAll(wrapper_.get(), page);
  TakePreeditSignals();
  ASSERT_TRUE(rendered_.visible());
  ASSERT_EQ(keys_.size(), 1);
  const auto stale = keys_.front();
  ASSERT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([&](const Cmd& command, const auto&, commands::Output* out) {
        EXPECT_EQ(command.type(), Cmd::RESTRICT_COMPOSITION);
        EXPECT_FALSE(rendered_.visible());
        EXPECT_FALSE(mozc_engine_peer().surrounding_().has_value());
        EXPECT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 0);
        *out = Kana();
        return true;
      });
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  EXPECT_EQ(TakePreeditSignals(), std::vector<std::string>{"あ"});
  EXPECT_TRUE(keys_.empty());
  mozc_engine_->PropertyActivate(wrapper_.get(), stale.c_str(),
                                 PROP_STATE_UNCHECKED);
  mozc_engine_->CandidateClicked(wrapper_.get(), 0, 1, 0);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusRendererMenuTest, PrivateTransitionRevokesKeyboardChoices) {
  mozc_engine_peer().UpdateAll(wrapper_.get(), PinnedRow());
  ASSERT_TRUE(rendered_.visible());
  ASSERT_EQ(Press(IBUS_KEY_Menu).size(), 1);
  ASSERT_EQ(keys_.size(), 1);
  const auto stale = keys_.front();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto& cmd, const auto&, auto*) {
        EXPECT_EQ(cmd.type(), commands::SessionCommand::RESET_CONTEXT);
        return true;
      });
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_TRUE(keys_.empty());
  EXPECT_FALSE(rendered_.visible());
  mozc_engine_->PropertyActivate(wrapper_.get(), stale.c_str(),
                                 PROP_STATE_UNCHECKED);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, EndpointKeysRetainNormalBindingsOutsideUnmodifiedUsage) {
  const auto output = UsageRow();
  Snapshot("本文", 2, 2);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  PanelAndDocumentSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([&](const auto& key, auto&, auto* out) {
        EXPECT_EQ(key.special_key(), commands::KeyEvent::HOME);
        *out = output;
        out->set_consumed(true);
        return true;
      })
      .WillOnce([&](const auto& key, auto&, auto* out) {
        EXPECT_EQ(key.special_key(), commands::KeyEvent::END);
        out->set_consumed(true);
        return true;
      });
  ASSERT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_Home, 0, 0));
  PanelAndDocumentSignals();
  ASSERT_EQ(keys_.size(), 1);
  const auto open = keys_.front();
  mozc_engine_->PropertyActivate(wrapper_.get(), open.c_str(),
                                 PROP_STATE_UNCHECKED);
  const auto visible = PanelAndDocumentSignals();
  ASSERT_EQ(visible.size(), 1);
  EXPECT_NE(visible.front().find(" 1/3 "), std::string::npos);
  ASSERT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_End, 0,
                                            IBUS_SHIFT_MASK));
}

TEST_F(IBusInputTest, FullWidthSenseNavigationStaysInsideUsage) {
  auto output = UsageRow();
  auto* usage = output.mutable_candidate_window()->mutable_usages();
  usage->mutable_information(0)->set_description("１．　動作\n２．　状態");
  Snapshot("本文", 2, 2);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  PanelAndDocumentSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  const auto press = [&](uint key) {
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), key, 0, 0));
    return PanelAndDocumentSignals();
  };
  press(IBUS_KEY_Menu);
  press(IBUS_KEY_u);
  const auto second = press(IBUS_KEY_Down);
  ASSERT_EQ(second.size(), 1);
  EXPECT_NE(second[0].find("２．　状態"), std::string::npos);
  const auto first = press(IBUS_KEY_Up);
  ASSERT_EQ(first.size(), 1);
  EXPECT_NE(first[0].find("１．　動作"), std::string::npos);
}

TEST_F(IBusInputTest, HeadingKeysRequireAnOpenNumberedUsageAndNoModifiers) {
  auto output = UsageRow();
  auto* usage = output.mutable_candidate_window()->mutable_usages();
  usage->mutable_information(0)->set_description("1. 甲\n2. 乙");
  Snapshot("本文", 2, 2);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  PanelAndDocumentSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([&](const auto& key, auto&, auto* out) {
        EXPECT_EQ(key.special_key(), commands::KeyEvent::DOWN);
        *out = UsageRow();
        out->set_consumed(true);
        return true;
      })
      .WillOnce([&](const auto& key, auto&, auto* out) {
        EXPECT_EQ(key.special_key(), commands::KeyEvent::UP);
        *out = output;
        out->set_consumed(true);
        return true;
      })
      .WillOnce([](const auto& key, auto&, auto* out) {
        EXPECT_EQ(key.special_key(), commands::KeyEvent::DOWN);
        out->set_consumed(true);
        return true;
      });
  const auto press = [&](uint key, uint modifiers = 0) {
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), key, 0, modifiers));
    return PanelAndDocumentSignals();
  };
  press(IBUS_KEY_Down);  // Preview only.
  press(IBUS_KEY_Menu);
  press(IBUS_KEY_u);
  press(IBUS_KEY_Up);  // Unnumbered.
  const auto prompt = press(IBUS_KEY_Menu);
  ASSERT_EQ(prompt.size(), 1);
  EXPECT_NE(prompt[0].find("↑↓"), std::string::npos);
  press(IBUS_KEY_u);
  press(IBUS_KEY_Down, IBUS_SHIFT_MASK);
}

TEST_F(IBusRendererMenuTest, SenseIndexUsesOnlyCurrentSlotsAndHeadings) {
  auto output = UsageRow();
  auto* usage = output.mutable_candidate_window()->mutable_usages();
  std::string text = "1. " + std::string(38, 'x');
  for (int n = 2; n <= 20; ++n) text += "\n" + std::to_string(n) + ". 例";
  usage->mutable_information(0)->set_description(text);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_EQ(keys_.size(), 2);
  const auto open = keys_[1];
  const auto prompt = Press(IBUS_KEY_Menu);
  ASSERT_EQ(prompt.size(), 1);
  EXPECT_NE(prompt[0].find("  S: "), std::string::npos);
  const auto first = Press(IBUS_KEY_s);
  ASSERT_EQ(first.size(), 1);
  EXPECT_TRUE(first[0].ends_with("→ 1 2 3 4 5 6 7 8 9"));
  ASSERT_EQ(keys_.size(), 12);  // Next, last, nine senses, close.
  const auto stale = keys_[2];
  const auto tail = Press(IBUS_KEY_End);
  ASSERT_EQ(tail.size(), 1);
  EXPECT_TRUE(tail[0].ends_with("← 1→19 2→20"));
  EXPECT_TRUE(Press(IBUS_KEY_0).empty());
  EXPECT_TRUE(Press(IBUS_KEY_KP_9).empty());
  mozc_engine_->PropertyActivate(wrapper_.get(), stale.c_str(),
                                 PROP_STATE_UNCHECKED);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_EQ(Press(IBUS_KEY_Home), first);
  ASSERT_EQ(Press(IBUS_KEY_Page_Down).size(), 1);
  const auto selected = Press(IBUS_KEY_KP_2);
  ASSERT_EQ(selected.size(), 1);
  // The first sense wraps, so heading #11 starts on usage page 12.
  EXPECT_NE(selected[0].find(" 11/20 "), std::string::npos);
  EXPECT_TRUE(selected[0].ends_with(" 12/21  11. 例 "));
  EXPECT_EQ(Press(IBUS_KEY_Escape), std::vector<std::string>{"hide"});
  mozc_engine_->PropertyActivate(wrapper_.get(), open.c_str(),
                                 PROP_STATE_UNCHECKED);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_EQ(keys_.size(), 2);
  const auto current = keys_[1];
  mozc_engine_->PropertyActivate(wrapper_.get(), current.c_str(),
                                 PROP_STATE_UNCHECKED);
  EXPECT_EQ(PanelAndDocumentSignals(), first);
  ASSERT_EQ(keys_.size(), 12);
  const auto number = keys_[3];  // Second heading.
  mozc_engine_->PropertyActivate(wrapper_.get(), number.c_str(),
                                 PROP_STATE_UNCHECKED);
  const auto detail = PanelAndDocumentSignals();
  ASSERT_EQ(detail.size(), 1);
  EXPECT_TRUE(detail[0].ends_with(" 3/21  2. 例 "));
  EXPECT_EQ(Press(IBUS_KEY_Escape), std::vector<std::string>{"hide"});
  ASSERT_EQ(Press(IBUS_KEY_Menu).size(), 1);
  EXPECT_EQ(Press(IBUS_KEY_s), first);
  EXPECT_EQ(Press(IBUS_KEY_Return), std::vector<std::string>{"hide"});
}

TEST_F(IBusInputTest, UsageHeadingsUseOnlyCurrentPageTickets) {
  auto output = UsageRow();
  auto* usage = output.mutable_candidate_window()->mutable_usages();
  usage->set_delay(0);  // Closing details restores an already visible preview.
  const std::string first = "1. " + std::string(38, 'a');
  usage->mutable_information(0)->set_description(first + "\n2. 次\n3. 末");
  Snapshot("本文", 2, 2);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  const auto preview = PanelAndDocumentSignals();
  const auto press = [&](uint key) {
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), key, 0, 0));
    return PanelAndDocumentSignals();
  };
  const auto activate = [&](std::string key) {
    mozc_engine_->PropertyActivate(wrapper_.get(), key.c_str(),
                                   PROP_STATE_UNCHECKED);
    return PanelAndDocumentSignals();
  };
  ASSERT_EQ(keys_.size(), 2);  // Usage and sense index.
  const auto head = activate(keys_.front());
  ASSERT_EQ(head.size(), 1);
  EXPECT_TRUE(head.front().ends_with(" 1/4  " + first.substr(0, 32)));
  EXPECT_TRUE(press(IBUS_KEY_Up).empty());
  ASSERT_EQ(keys_.size(), 4);  // Next page, last page, next heading, close.
  const auto next = keys_[2];
  const auto middle = activate(next);
  ASSERT_EQ(middle.size(), 1);
  EXPECT_TRUE(middle.front().ends_with(" 3/4  2. 次 "));
  EXPECT_TRUE(activate(next).empty());
  EXPECT_EQ(press(IBUS_KEY_Up), head);
  const auto continuation = press(IBUS_KEY_Right);
  ASSERT_EQ(continuation.size(), 1);
  EXPECT_TRUE(continuation.front().ends_with(" 2/4  " + first.substr(32) + " "));
  EXPECT_EQ(press(IBUS_KEY_Up), head);
  EXPECT_EQ(press(IBUS_KEY_Down), middle);
  const auto last = press(IBUS_KEY_Down);
  ASSERT_EQ(last.size(), 1);
  EXPECT_TRUE(last.front().ends_with(" 4/4  3. 末"));
  EXPECT_TRUE(press(IBUS_KEY_Down).empty());
  EXPECT_EQ(press(IBUS_KEY_Escape), preview);
}

TEST_F(IBusInputTest, UsageNavigationIsLocalSingleUseAndBoundToDocument) {
  auto output = UsageRow();
  output.mutable_candidate_window()->mutable_usages()->set_delay(0);
  const std::string first(32, 'a'), second(32, 'b');
  Snapshot("本文", 2, 2);
  const auto show = [&]() {
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    return PanelAndDocumentSignals();
  };
  const auto activate = [&](std::string key) {
    mozc_engine_->PropertyActivate(wrapper_.get(), key.c_str(),
                                   PROP_STATE_UNCHECKED);
    return PanelAndDocumentSignals();
  };
  const auto press = [&](uint key) {
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), key, 0, 0));
    return PanelAndDocumentSignals();
  };
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  const auto preview = show();
  EXPECT_EQ(preview, std::vector<std::string>{
                         "aux " + first + second.substr(0, 16) + "…"});
  ASSERT_EQ(keys_.size(), 1);
  const auto open = keys_[0];
  auto page = activate(open);
  ASSERT_EQ(page.size(), 1);
  EXPECT_TRUE(page[0].ends_with(" 1/3  " + first));
  const auto head = page;
  ASSERT_EQ(keys_.size(), 3);  // Next, last and close.
  EXPECT_TRUE(activate(open).empty());
  EXPECT_TRUE(press(IBUS_KEY_Home).empty());
  const auto stale_last = keys_[1];
  const auto next = keys_[0];
  page = activate(next);
  ASSERT_EQ(page.size(), 1);
  EXPECT_TRUE(page[0].ends_with(" 2/3  " + second));
  ASSERT_EQ(keys_.size(), 3);
  EXPECT_TRUE(activate(next).empty());
  EXPECT_TRUE(activate(stale_last).empty());
  page = activate(keys_[1]);
  ASSERT_EQ(page.size(), 1);
  EXPECT_TRUE(page[0].ends_with(" 3/3  末"));
  const auto tail = page;
  ASSERT_EQ(keys_.size(), 3);  // Previous, first and close.
  EXPECT_TRUE(press(IBUS_KEY_End).empty());
  EXPECT_EQ(press(IBUS_KEY_Home), head);
  EXPECT_EQ(press(IBUS_KEY_End), tail);
  ASSERT_EQ(keys_.size(), 3);
  EXPECT_EQ(activate(keys_[1]), head);
  ASSERT_EQ(keys_.size(), 3);
  EXPECT_EQ(activate(keys_[1]), tail);
  ASSERT_EQ(keys_.size(), 3);
  page = activate(keys_[0]);
  ASSERT_EQ(page.size(), 1);
  EXPECT_TRUE(page[0].ends_with(" 2/3  " + second));
  ASSERT_EQ(keys_.size(), 3);
  // On page two both endpoints use the existing adjacent-page tickets.
  EXPECT_EQ(press(IBUS_KEY_End), tail);
  EXPECT_EQ(press(IBUS_KEY_Left), page);
  EXPECT_EQ(press(IBUS_KEY_Home), head);
  EXPECT_EQ(press(IBUS_KEY_Right), page);
  ASSERT_EQ(keys_.size(), 3);
  EXPECT_EQ(activate(keys_.back()), preview);
  ASSERT_EQ(keys_.size(), 1);
  const auto old = keys_[0];
  Snapshot("変更", 2, 2);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_TRUE(keys_.empty());
  EXPECT_TRUE(activate(old).empty());
  // The permission change itself must reset the session exactly once.
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto& command, const auto&, auto*) {
        EXPECT_EQ(command.type(), commands::SessionCommand::RESET_CONTEXT);
        return true;
      });
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  EXPECT_TRUE(show().empty());
  EXPECT_TRUE(keys_.empty());
}

TEST_F(IBusInputTest, NativeTableUsesDisplayTextAndRejectsSecondaryClick) {
  commands::Output output;
  auto* window = output.mutable_candidate_window();
  window->set_size(2);
  window->set_focused_index(0);
  window->set_position(0);
  auto* first = window->add_candidate();
  first->set_index(0);
  first->set_id(42);
  first->set_value(" ");
  first->set_pinned(true);
  first->mutable_annotation()->set_display_value("_");
  first->mutable_annotation()->set_description("半角");
  auto* second = window->add_candidate();
  second->set_index(1);
  second->set_id(-2);
  second->set_value("カナ");
  second->mutable_annotation()->set_shortcut("2");
  auto* list = window->mutable_usages();
  list->set_delay(0);
  list->set_category(commands::USAGE);
  list->set_focused_index(0);
  auto* entry = list->add_information();
  entry->set_id(3);
  entry->set_description("用例");
  entry->add_candidate_id(42);
  window->mutable_candidate(0)->set_information_id(3);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux 用例"});
  ASSERT_EQ(rows_.size(), 2);
  EXPECT_EQ(rows_[0].first, mozc_engine_peer().japanese_labels_() ? "固" : "Pin");
  EXPECT_EQ(rows_[0].second, "_  半角");
  EXPECT_EQ(rows_[1].first, "2");
  EXPECT_EQ(rows_[1].second, "カナ");
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto& command, const auto&, auto* response) {
        EXPECT_EQ(command.type(), commands::SessionCommand::HIGHLIGHT_CANDIDATE);
        EXPECT_EQ(command.id(), -2);
        return true;
      });
  mozc_engine_->CandidateClicked(wrapper_.get(), 0, 3, 0);
  mozc_engine_->CandidateClicked(wrapper_.get(), 0, 2, 0);
  mozc_engine_->CursorDown(wrapper_.get());
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(IBusInputTest, ChangingDocumentRetiresWholePageButNotEcho) {
  commands::Output page;
  auto* window = page.mutable_candidate_window();
  window->set_position(0);
  window->set_size(2);
  window->set_page_size(2);
  window->set_focused_index(0);
  for (int i : {0, 1}) {
    auto* row = window->add_candidate();
    row->set_id(10 + i);
    row->set_index(i);
    row->set_value(i ? "仮名" : "かな");
  }
  auto show = [&] {
    mozc_engine_peer().UpdateAll(wrapper_.get(), page);
    PanelAndDocumentSignals();
    EXPECT_EQ(rows_.size(), 2);
  };
  auto use_old_page = [&] {
    mozc_engine_->CandidateClicked(wrapper_.get(), 0, 1, 0);
    mozc_engine_->CursorUp(wrapper_.get());
    mozc_engine_->CursorDown(wrapper_.get());
    mozc_engine_->PageUp(wrapper_.get());
    mozc_engine_->PageDown(wrapper_.get());
  };
  // The bus can omit the previous document after an engine reset. A page
  // shown before the first notification has no evidence of continuity.
  show();
  Snapshot("文書", 2, 2);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  use_old_page();
  for (const auto& event : PanelAndDocumentSignals()) EXPECT_EQ(event, "hide");
  ASSERT_TRUE(::testing::Mock::VerifyAndClearExpectations(mock_));
  show();
  Snapshot("文書", 2, 2);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([&](const auto& cmd, const auto&, auto* out) {
        EXPECT_EQ(cmd.type(), commands::SessionCommand::SELECT_CANDIDATE);
        Snapshot("文書", 2, 2);
        *out = page;
        return true;
      });
  mozc_engine_->CandidateClicked(wrapper_.get(), 0, 1, 0);
  Snapshot("文書", 0, 2);
  Snapshot("文書", 2, 2);
  use_old_page();
  show();
  Snapshot("別文", 2, 2);
  use_old_page();
  show();
  Snapshot("別文", 0, 0);
  use_old_page();
  show();
  Snapshot("別文", 50, 50);
  use_old_page();
  show();
  mozc_engine_->SetCapabilities(wrapper_.get(), 0);
  use_old_page();
}

TEST_F(IBusInputTest, ReplacedPageRejectsReplyAtUnchangedTextPosition) {
  Snapshot("原文", 2, 2);
  commands::Output page;
  auto* window = page.mutable_candidate_window();
  window->set_position(0);
  window->set_size(1);
  window->set_focused_index(0);
  auto* row = window->add_candidate();
  row->set_id(12);
  row->set_index(0);
  row->set_value("仮名");
  mozc_engine_peer().UpdateAll(wrapper_.get(), page);
  PanelAndDocumentSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([&](const auto& cmd, const auto&, commands::Output* reply) {
        EXPECT_EQ(cmd.id(), 12);
        row->set_id(13);
        row->set_value("カナ");
        mozc_engine_peer().UpdateAll(wrapper_.get(), page);
        reply->mutable_result()->set_type(commands::Result::STRING);
        reply->mutable_result()->set_value("仮名");
        return true;
      });
  mozc_engine_->CandidateClicked(wrapper_.get(), 0, 1, 0);
  for (const auto& event : PanelAndDocumentSignals()) {
    EXPECT_EQ(event, "hide");
  }
}

TEST_F(IBusInputTest, CandidateReplyCannotCommitAcrossSelectionChange) {
  commands::Output page;
  auto* window = page.mutable_candidate_window();
  window->set_position(0);
  window->set_size(1);
  window->set_focused_index(0);
  auto* row = window->add_candidate();
  row->set_id(25);
  row->set_index(0);
  row->set_value("仮名");
  Snapshot("原文", 2, 2);
  mozc_engine_peer().UpdateAll(wrapper_.get(), page);
  PanelAndDocumentSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([&](const auto&, const auto&, auto* reply) {
        Snapshot("原文", 0, 2);
        reply->mutable_result()->set_type(commands::Result::STRING);
        reply->mutable_result()->set_value("仮名");
        return true;
      });
  mozc_engine_->CandidateClicked(wrapper_.get(), 0, 1, 0);
  mozc_engine_->CandidateClicked(wrapper_.get(), 0, 1, 0);
  for (const auto& event : PanelAndDocumentSignals()) {
    EXPECT_EQ(event, "hide");
  }
}

TEST_F(IBusInputTest, PanelUsesActualIdsAndInvalidatesHiddenCandidates) {
  using Cmd = commands::SessionCommand;
  commands::Output output;
  auto* window = output.mutable_candidate_window();
  window->set_size(3);
  window->set_focused_index(1);
  window->set_page_size(1);
  window->set_position(0);
  auto* visible = window->add_candidate();
  visible->set_index(1);
  visible->set_id(-1);
  visible->set_value("カナ");
  auto* all = output.mutable_all_candidate_words();
  all->set_focused_index(1);
  for (int id : {24, -1, 92}) all->add_candidates()->set_id(id);
  std::vector<std::pair<int, int>> events;
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .Times(5)
      .WillRepeatedly([&](const Cmd& command, const commands::Context& context,
                          commands::Output* response) {
        EXPECT_TRUE(context.has_revision());
        events.emplace_back(command.type(), command.id());
        *response = output;
        return true;
      });
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  mozc_engine_->CursorUp(wrapper_.get());
  mozc_engine_->CursorDown(wrapper_.get());
  mozc_engine_->PageUp(wrapper_.get());
  mozc_engine_->PageDown(wrapper_.get());
  mozc_engine_->CandidateClicked(wrapper_.get(), 0, 1, 0);
  mozc_engine_->CandidateClicked(wrapper_.get(), 1, 1, 0);
  mozc_engine_peer().UpdateAll(wrapper_.get(), commands::Output());
  mozc_engine_->CandidateClicked(wrapper_.get(), 0, 1, 0);
  mozc_engine_->CursorDown(wrapper_.get());
  mozc_engine_->PageUp(wrapper_.get());
  const std::vector<std::pair<int, int>> expected = {
      {Cmd::HIGHLIGHT_CANDIDATE, 24},
      {Cmd::HIGHLIGHT_CANDIDATE, 92},
      {Cmd::CONVERT_PREV_PAGE, 0},
      {Cmd::CONVERT_NEXT_PAGE, 0},
      {Cmd::SELECT_CANDIDATE, -1}};
  EXPECT_EQ(events, expected);
}

TEST_F(IBusInputTest, SelectionOnlyBridgeVetoesReplacementWithoutTextAccess) {
  using Kind = EngineInterface::FocusKind;
  using Cmd = commands::SessionCommand;
  Snapshot("前後", 1, 1);
  EXPECT_EQ(Key().preceding_text(), "前");
  mozc_engine_->FocusIn(wrapper_.get(), Kind::kSelectionOnly);
  PanelAndDocumentSignals();
  commands::Output output;
  output.mutable_result()->set_type(commands::Result::STRING);
  output.mutable_result()->set_value("　");
  output.mutable_callback()->mutable_session_command()->set_type(
      Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  for (uint cursor : {1u, 4u}) {
    Snapshot("前日本語後", cursor, 5 - cursor);
    EXPECT_FALSE(mozc_engine_peer().surrounding_());
    const auto key = Key();
    EXPECT_TRUE(key.is_private_input());
    EXPECT_FALSE(key.has_preceding_text());
    EXPECT_FALSE(key.has_following_text());
    EXPECT_FALSE(key.local_lexicon_normal_input());
    EXPECT_FALSE(key.linux_session_feedback_eligible());
    EXPECT_EQ(key.mitsume_context_policy(), commands::Context::MITSUME_BLOCKED);
    EXPECT_TRUE(key.suppress_selection_space_fallback());
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    EXPECT_TRUE(PanelAndDocumentSignals().empty());
  }
  Snapshot("前日本語後", 4, 4);
  const auto collapsed = Key();
  EXPECT_FALSE(collapsed.suppress_selection_space_fallback());
  EXPECT_FALSE(collapsed.has_preceding_text());
  EXPECT_TRUE(collapsed.is_private_input());
}

TEST_F(IBusInputTest, SelectionOnlyVetoSurvivesResetButNotFocusTransfer) {
  using Kind = EngineInterface::FocusKind;
  mozc_engine_->FocusIn(wrapper_.get(), Kind::kSelectionOnly);
  Snapshot("試験", 2, 0);
  mozc_engine_->Reset(wrapper_.get());
  EXPECT_TRUE(Key().suppress_selection_space_fallback());
  mozc_engine_->FocusIn(wrapper_.get(), Kind::kSelectionOnly);
  EXPECT_FALSE(Key().suppress_selection_space_fallback());
  mozc_engine_->FocusIn(wrapper_.get(), Kind::kInput);
  Snapshot("前後", 1, 1);
  const auto key = Key();
  EXPECT_FALSE(key.is_private_input());
  EXPECT_TRUE(key.local_lexicon_normal_input());
  EXPECT_EQ(key.preceding_text(), "前");
}

TEST_F(IBusInputTest, SelectionOnlySensitiveHintRevokesSubscription) {
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kSelectionOnly);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_PASSWORD, 0);
  Snapshot("例", 1, 0);
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
  EXPECT_EQ(TakeRequests(), 0);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  Snapshot("例", 1, 0);
  EXPECT_FALSE(Key().suppress_selection_space_fallback());
  EXPECT_EQ(TakeRequests(), 0);
}

TEST_F(IBusInputTest, PartialKanaDoesNotReconvertOrInsertFallback) {
  commands::Output output;
  output.mutable_result()->set_type(commands::Result::STRING);
  output.mutable_result()->set_value("　");
  output.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  for (uint32_t cursor : {1u, 2u}) {
    Snapshot("前か\u3099後", cursor, 3 - cursor);
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    EXPECT_TRUE(PanelAndDocumentSignals().empty());
  }
}

TEST_F(IBusInputTest, ProfilePrivacyWithholdsTextAndKeepsSelectionVeto) {
  Snapshot("以前の文", 1, 1);
  EXPECT_TRUE(Key().has_preceding_text());
  for (bool loaded : {true, false}) {
    EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([loaded](config::Config* cfg) {
      cfg->set_incognito_mode(loaded);
      return loaded;
    });
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
    for (uint anchor : {1u, 3u}) {
      Snapshot("前仮名後", 1, anchor);
      const auto ctx = Key();
      EXPECT_TRUE(ctx.is_private_input());
      EXPECT_FALSE(ctx.has_preceding_text());
      EXPECT_FALSE(ctx.has_following_text());
      EXPECT_FALSE(ctx.local_lexicon_normal_input());
      EXPECT_FALSE(ctx.linux_session_feedback_eligible());
      EXPECT_EQ(ctx.mitsume_context_policy(), commands::Context::MITSUME_BLOCKED);
      EXPECT_EQ(ctx.suppress_selection_space_fallback(), anchor != 1);
    }
  }
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce(Return(true));
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  EXPECT_FALSE(Key().has_preceding_text());
  Snapshot("新規", 1, 1);
  EXPECT_EQ(Key().preceding_text(), "新");
}

TEST_F(IBusInputTest, ExplicitPanelRequestProtectsUnreportedSelection) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* cfg) {
    cfg->set_linux_panel_reconversion(true);
    cfg->set_linux_reconversion_only(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  for (uint hint : {0u, 1u << 11}) {
    mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                                 hint);
    EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
    EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
    commands::Output request;
    request.set_consumed(true);
    request.mutable_callback()->mutable_session_command()->set_type(
        commands::SessionCommand::CONVERT_REVERSE);
    mozc_engine_peer().UpdateAll(wrapper_.get(), request);
    const auto signals = PanelAndDocumentSignals();
    ASSERT_EQ(signals.size(), 1);
    EXPECT_TRUE(signals.front().starts_with("aux "));
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_Return, 28, 0));
    EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
    EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(mock_));
  }
}

TEST_F(IBusInputTest, PanelWithoutSelectionKeepsSpaceAndEarlierMacroResult) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* cfg) {
    cfg->set_linux_panel_reconversion(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  using Cmd = commands::SessionCommand;
  for (auto type :
       {Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE, Cmd::CONVERT_REVERSE}) {
    commands::Output output;
    output.set_consumed(true);
    output.mutable_result()->set_type(commands::Result::STRING);
    output.mutable_result()->set_value(
        type == Cmd::CONVERT_REVERSE ? "文" : "　");
    output.mutable_callback()->mutable_session_command()->set_type(type);
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  }
}

// The retained source belongs to the document. The confirmation belongs
// to the current input field and need not carry a single character.
class PanelInterruptionTest : public IBusInputTest {
 protected:
  void SetUp() override {
    IBusInputTest::SetUp();
    ON_CALL(*mock_, GetConfig(_)).WillByDefault([](config::Config* cfg) {
      cfg->set_linux_panel_reconversion(true);
      cfg->set_linux_panel_over_selection(true);
      cfg->set_show_conversion_status_indicator(false);
      return true;
    });
    Focus();
    TakePreeditSignals();
  }

  void Focus() {
    mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  }

  void Privacy(bool enabled) {
    mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                                 enabled ? 1u << 11 : 0u);
  }

  static commands::Output ReverseRequest() {
    commands::Output request;
    request.set_consumed(true);
    request.mutable_callback()->mutable_session_command()->set_type(
        commands::SessionCommand::CONVERT_REVERSE);
    return request;
  }

  void Request() {
    mozc_engine_peer().UpdateAll(wrapper_.get(), ReverseRequest());
  }

  template <typename Interrupt>
  void RequestWithInterrupt(Interrupt interrupt,
                            const commands::Output& output = ReverseRequest()) {
    EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
        .WillOnce([&](const auto&, const auto&, commands::Output* out) {
          interrupt();
          *out = output;
          return true;
        });
    // A reset may reach the server, but a stale callback must never send
    // either the old or the new selection.
    EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
        .WillRepeatedly([](const auto& cmd, const auto&, auto*) {
          EXPECT_TRUE(cmd.type() == commands::SessionCommand::RESET_CONTEXT ||
                      cmd.type() == commands::SessionCommand::REVERT);
          EXPECT_FALSE(cmd.has_text());
          return true;
        });
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(
        wrapper_.get(), IBUS_R, 19, IBUS_CONTROL_MASK | IBUS_SHIFT_MASK));
  }

  void StartConversion() {
    Snapshot("前東京後", 3, 1);
    EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
        .WillOnce([](const auto& cmd, const auto&, commands::Output* out) {
          EXPECT_TRUE(cmd.reconversion_source_retained());
          EXPECT_EQ(cmd.text(), "東京");
          *out = Kana();
          return true;
        });
    Request();
    EXPECT_TRUE(::testing::Mock::VerifyAndClearExpectations(mock_));
    EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux あ"});
  }

  std::string NoticeLabel() {
    unix_frontend::ReconversionNotice notice;
    return std::string("aux ") + notice.Show(mozc_engine_peer().japanese_labels_());
  }

  void CheckRecoveryDismissal() {
    // Recovery first clears the old UI and reissues the fixed refusal.
    // The same Enter must then close it, without a preedit or an edit.
    EXPECT_TRUE(Enter());
    EXPECT_EQ(PanelAndDocumentSignals(),
              (std::vector<std::string>{"hide", NoticeLabel(), "hide"}));
    EXPECT_TRUE(TakePreeditSignals().empty());
  }

  void CheckNotice() {
    const std::string label = NoticeLabel();
    const auto events = PanelAndDocumentSignals();
    ASSERT_FALSE(events.empty());
    for (const auto& event : events) {
      EXPECT_TRUE(event == "hide" || event == label) << event;
    }
    EXPECT_EQ(events.back(), label);
    EXPECT_TRUE(TakePreeditSignals().empty());
  }

  bool Enter() {
    return mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_Return, 28, 0);
  }
};

TEST_F(PanelInterruptionTest, ClippedLengthChangeRetiresRetainedSelection) {
  const std::string text = "前東京後" + std::string(150, 'x');
  Snapshot(text.c_str(), 3, 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto& cmd, const auto&, commands::Output* out) {
        EXPECT_TRUE(cmd.reconversion_source_retained());
        EXPECT_EQ(cmd.text(), "東京");
        *out = Kana();
        return true;
      });
  Request();
  ASSERT_TRUE(::testing::Mock::VerifyAndClearExpectations(mock_));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux あ"});
  Snapshot(text.c_str(), 3, 1);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  Snapshot((text + "終").c_str(), 3, 1);
  CheckNotice();
  CheckRecoveryDismissal();
}

TEST_F(PanelInterruptionTest, ClippedSameLengthChangeRevokesBeforeDigit) {
  const std::string text = "前東京後" + std::string(150, 'x');
  Snapshot((text + "甲").c_str(), 3, 1);
  ShowKana();
  ASSERT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux あ"});
  Snapshot((text + "甲").c_str(), 3, 1);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  // Same selection, caret, visible context, byte length and character count.
  Snapshot((text + "乙").c_str(), 3, 1);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  ::testing::InSequence order;
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto& cmd, const auto&, auto*) {
        EXPECT_EQ(cmd.type(), commands::SessionCommand::RESET_CONTEXT);
        EXPECT_FALSE(cmd.has_text());
        return true;
      });
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([](const auto&, const auto&, commands::Output* out) {
        out->set_consumed(true);
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_1, 2, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(PanelInterruptionTest, FirstReplyAfterPrivateSwitchCannotLoseEnter) {
  Snapshot("前東京後", 1, 3);
  RequestWithInterrupt([this] { Privacy(true); });
  CheckNotice();
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  EXPECT_TRUE(Enter());
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(PanelInterruptionTest, FirstReplyAfterReplacementCannotTargetEitherRange) {
  Snapshot("前東京後", 3, 1);
  RequestWithInterrupt([this] { Snapshot("前京都後", 3, 1); });
  CheckNotice();
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  CheckRecoveryDismissal();
}

TEST_F(PanelInterruptionTest, InterruptedSequenceKeepsOnlyConfirmation) {
  Snapshot("前東京後", 3, 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto& cmd, const auto&, commands::Output* out) {
        EXPECT_EQ(cmd.type(), commands::SessionCommand::RESUME_COMMAND_SEQUENCE);
        wrapper_->GetEngine()->client_capabilities = 0;
        mozc_engine_->SetCapabilities(wrapper_.get(), 0);
        *out = ReverseRequest();
        return true;
      })
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  RunResume();
  CheckNotice();
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  CheckRecoveryDismissal();
}

TEST_F(PanelInterruptionTest, FirstReplyCannotReclaimEnterAfterNewCaret) {
  Snapshot("前東京後", 1, 3);
  RequestWithInterrupt([this] { Snapshot("前東京後", 3, 3); });
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(true));
  EXPECT_FALSE(Enter());
}

TEST_F(PanelInterruptionTest, FirstReplyCannotReclaimEnterAfterFocusRoundTrip) {
  Snapshot("前東京後", 1, 3);
  RequestWithInterrupt([this] {
    Focus();
    Snapshot("前京都後", 1, 3);
  });
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(true));
  EXPECT_FALSE(Enter());
}

TEST_F(PanelInterruptionTest, FirstReplyCannotReclaimEnterAfterExplicitReset) {
  Snapshot("前東京後", 1, 3);
  RequestWithInterrupt([this] { mozc_engine_->Reset(wrapper_.get()); });
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(true));
  EXPECT_FALSE(Enter());
}

TEST_F(PanelInterruptionTest, FirstReplyCannotReplaceNewOrdinaryReading) {
  Snapshot("前東京後", 1, 3);
  RequestWithInterrupt([this] { ShowKana(); });
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux あ"});
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(true));
  EXPECT_FALSE(Enter());
}

TEST_F(PanelInterruptionTest, FirstReplyWithMacroResultDoesNotClaimEnter) {
  Snapshot("前東京後", 1, 3);
  auto output = ReverseRequest();
  output.mutable_result()->set_type(commands::Result::STRING);
  output.mutable_result()->set_value("　");
  RequestWithInterrupt([this] { Privacy(true); }, output);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(true));
  EXPECT_FALSE(Enter());
}

TEST_F(PanelInterruptionTest, UnconsumedConfirmationCannotInsertNewline) {
  StartConversion();
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([](const auto&, const auto&, commands::Output* out) {
        out->set_consumed(false);
        return true;
      });
  EXPECT_TRUE(Enter());
  CheckNotice();
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  CheckRecoveryDismissal();
}

TEST_F(PanelInterruptionTest, UnconsumedConfirmationAfterPrivateSwitch) {
  StartConversion();
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* out) {
        Privacy(true);
        out->set_consumed(false);
        return true;
      });
  EXPECT_TRUE(Enter());
  CheckNotice();
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
}

TEST_F(PanelInterruptionTest, ModifiedEnterIsNotAConfirmation) {
  StartConversion();
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(true));
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_Return,
                                             28, IBUS_CONTROL_MASK));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(PanelInterruptionTest, FirstReplyCannotCrossPasswordRoundTrip) {
  Snapshot("前東京後", 1, 3);
  RequestWithInterrupt([this] {
    mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_PASSWORD, 0);
    Privacy(false);
    Snapshot("前京都後", 1, 3);
  });
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(true));
  EXPECT_FALSE(Enter());
}

TEST_F(PanelInterruptionTest, DualPurposeFirstReplyCannotClaimEnter) {
  Snapshot("前東京後", 1, 3);
  auto output = ReverseRequest();
  output.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
  RequestWithInterrupt([this] { Privacy(true); }, output);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(true));
  EXPECT_FALSE(Enter());
}

TEST_F(PanelInterruptionTest, PrivateSwitchRetiresReadingButKeepsConfirmation) {
  StartConversion();
  // A later ordinary key can update the same reading.
  ShowKana();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux あ"});
  Privacy(true);
  CheckNotice();
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_TRUE(Enter());
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(PanelInterruptionTest, UnreportedSelectionCannotLoseConfirmationOnReturn) {
  Privacy(true);
  Request();
  CheckNotice();
  Privacy(false);
  CheckNotice();
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  EXPECT_TRUE(Enter());
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(PanelInterruptionTest, PrivateChangeDuringRequestDiscardsLateReading) {
  Snapshot("前東京後", 1, 3);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto& cmd, const auto&, commands::Output* out) {
        EXPECT_TRUE(cmd.reconversion_source_retained());
        Privacy(true);
        *out = Kana();
        return true;
      })
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  Request();
  CheckNotice();
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  EXPECT_TRUE(Enter());
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(PanelInterruptionTest, CapabilityLossAndFailedRecoveryKeepConfirmation) {
  StartConversion();
  wrapper_->GetEngine()->client_capabilities = 0;
  mozc_engine_->SetCapabilities(wrapper_.get(), 0);
  CheckNotice();
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).WillOnce(Return(false));
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  EXPECT_TRUE(Enter());
  const auto events = PanelAndDocumentSignals();
  ASSERT_FALSE(events.empty());
  EXPECT_EQ(events.back(), "hide");
  for (const auto& event : events) {
    EXPECT_TRUE(event == "hide" || event.starts_with("aux ")) << event;
  }
}

TEST_F(PanelInterruptionTest, LostConfirmationReplyCannotInsertNewline) {
  StartConversion();
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(false));
  EXPECT_TRUE(Enter());
  CheckNotice();
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).WillOnce(Return(true));
  EXPECT_TRUE(Enter());
  auto events = PanelAndDocumentSignals();
  ASSERT_FALSE(events.empty());
  EXPECT_EQ(events.back(), "hide");
  for (const auto& event : events) {
    EXPECT_TRUE(event == "hide" || event.starts_with("aux ")) << event;
  }
}

TEST_F(PanelInterruptionTest, LostConfirmationDuringPrivateChangeIsConsumed) {
  StartConversion();
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, auto*) {
        Privacy(true);
        return false;
      });
  EXPECT_TRUE(Enter());
  CheckNotice();
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
}

TEST_F(PanelInterruptionTest, LostOrdinaryPanelReplyDoesNotClaimEnter) {
  Snapshot("前東京後", 1, 3);
  ShowKana();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux あ"});
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(false));
  EXPECT_FALSE(Enter());
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(PanelInterruptionTest, LostEditingKeyIsNotAConfirmation) {
  StartConversion();
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(false));
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
  CheckNotice();
}

TEST_F(PanelInterruptionTest, NewFieldRefusalCannotClaimEarlierOrdinaryEnter) {
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, auto*) {
        Focus();
        Request();
        return false;
      });
  EXPECT_FALSE(Enter());
  CheckNotice();
  EXPECT_TRUE(Enter());
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(PanelInterruptionTest, NewCaretReleasesInterruptedPanel) {
  StartConversion();
  Snapshot("前京都後", 3, 1);
  CheckNotice();
  Snapshot("前京都後", 3, 3);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(true));
  EXPECT_FALSE(Enter());
}

TEST_F(PanelInterruptionTest, ConfirmationCannotCrossResetFocusOrPassword) {
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .Times(3).WillRepeatedly(Return(true));
  Request();
  CheckNotice();
  mozc_engine_->Reset(wrapper_.get());
  EXPECT_FALSE(Enter());
  Request();
  CheckNotice();
  Focus();
  EXPECT_FALSE(Enter());
  Request();
  CheckNotice();
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_PASSWORD, 0);
  EXPECT_FALSE(Enter());
  Privacy(false);
  EXPECT_FALSE(Enter());
}

TEST_F(PanelInterruptionTest, OrdinaryTypingDoesNotClaimConfirmation) {
  Snapshot("前東京後", 1, 3);
  ShowKana();
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux あ"});
  Privacy(true);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(true));
  EXPECT_FALSE(Enter());
}

TEST_F(IBusInputTest, PrivatePanelRefusalRetainsConfirmation) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* cfg) {
    cfg->set_linux_panel_reconversion(true);
    cfg->set_linux_reconversion_only(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                               1u << 11);
  Snapshot("前仮名後", 3, 1);
  TakePreeditSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  commands::Output request;
  request.set_consumed(true);
  request.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::CONVERT_REVERSE);
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  const auto signals = PanelAndDocumentSignals();
  ASSERT_EQ(signals.size(), 1);
  EXPECT_TRUE(signals.front().starts_with("aux "));
  // Neither a repeated selection nor an unconfirmed collapse is an
  // acknowledgment. Enter must not replace the selection with a newline.
  Snapshot("前仮名後", 3, 1);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_F7, 65, 0));
  Snapshot("前仮名後", 1, 3);
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_Return, 28, 0));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(IBusInputTest, PanelRefusalConsumesConfirmationWithoutEdit) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* cfg) {
    cfg->set_linux_panel_reconversion(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  Snapshot("前仮名後", 3, 1);
  TakePreeditSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const auto& cmd, auto&, commands::Output* out) {
        EXPECT_TRUE(cmd.reconversion_source_retained());
        out->set_consumed(true);
        return true;
      });
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  commands::Output request;
  request.set_consumed(true);
  request.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::CONVERT_REVERSE);
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  const auto signals = PanelAndDocumentSignals();
  ASSERT_EQ(signals.size(), 1);
  EXPECT_TRUE(signals.front().starts_with("aux "));
  // Neither a repeated selection nor an unconfirmed collapse is an
  // acknowledgment. Enter must not replace the selection with a newline.
  Snapshot("前仮名後", 3, 1);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_F7, 65, 0));
  Snapshot("前仮名後", 1, 3);
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_Return, 28, 0));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(IBusInputTest, ReconversionOnlyVetoesUnreportedSelection) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_linux_panel_reconversion(true);
    config->set_linux_reconversion_only(true);
    config->set_show_conversion_status_indicator(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  Snapshot("前日本語後", 4, 4);
  TakePreeditSignals();
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([](const auto&, const commands::Context& ctx,
                   commands::Output* out) {
        EXPECT_TRUE(ctx.suppress_selection_space_fallback());
        out->set_consumed(true);
        // Even a server that returns its old fallback cannot write it.
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("　");
        out->mutable_callback()->mutable_session_command()->set_type(
            commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  ASSERT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_space,
                                           57, 0));
  auto signals = PanelAndDocumentSignals();
  ASSERT_EQ(signals.size(), 1);
  EXPECT_EQ(signals.front().find("aux "), 0);
  EXPECT_EQ(signals.front().find("日本語"), std::string::npos);
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_Return,
                                            28, 0));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
}

TEST_F(IBusInputTest, UnavailablePanelDismissesWithoutEditing) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_linux_panel_reconversion(true);
    config->set_show_conversion_status_indicator(false);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  commands::Output request;
  request.set_consumed(true);
  request.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
  // The two explicit resets must reach the server. Neither the notice
  // nor the dismissal may send a conversion command or surrounding text.
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .Times(2)
      .WillRepeatedly([](const commands::SessionCommand& cmd,
                         const commands::Context& context, auto*) {
        EXPECT_EQ(cmd.type(), commands::SessionCommand::RESET_CONTEXT);
        EXPECT_TRUE(context.preceding_text().empty());
        EXPECT_TRUE(context.following_text().empty());
        return true;
      });
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  for (bool new_target : {false, true}) {
    Snapshot("前日本語後", 4, 1);
    mozc_engine_->Reset(wrapper_.get());
    TakePreeditSignals();
    mozc_engine_peer().UpdateAll(wrapper_.get(), request);
    auto signals = PanelAndDocumentSignals();
    ASSERT_EQ(signals.size(), 1);
    EXPECT_EQ(signals.front().find("aux "), 0);
    EXPECT_EQ(signals.front().find("日本語"), std::string::npos);
    if (new_target) {
      Snapshot("別の場所", 0, 0);
    } else {
      EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_F7,
                                                65, 0));
      EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_KEY_Return,
                                                28, 0));
    }
    EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  }
}

TEST_F(IBusInputTest, PanelReconversionLeavesSelectionUntilCommit) {
  using Cmd = commands::SessionCommand;
  EnableRetainedPanel();
  commands::Output output;
  output.mutable_result()->set_type(commands::Result::STRING);
  output.mutable_result()->set_value(" ");
  output.mutable_callback()->mutable_session_command()->set_type(
      Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .Times(1)
      .WillRepeatedly([](const Cmd& cmd, const auto&, commands::Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::CONVERT_REVERSE);
        EXPECT_EQ(cmd.text(), "𠮷田");
        EXPECT_TRUE(cmd.reconversion_source_retained());
        out->set_consumed(true);
        auto* preedit = out->mutable_preedit();
        preedit->set_cursor(2);
        auto* segment = preedit->add_segment();
        segment->set_value("吉田");
        segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
        segment->set_value_length(2);
        return true;
      });
  Snapshot("前𠮷田後", 3, 1);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"aux 吉田"});
  Snapshot("前𠮷田後", 3, 1);
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  commands::Output accept;
  accept.set_consumed(true);
  accept.mutable_result()->set_type(commands::Result::STRING);
  accept.mutable_result()->set_value("吉田");
  mozc_engine_peer().UpdateAll(wrapper_.get(), accept);
  EXPECT_EQ(PanelAndDocumentSignals(),
            (std::vector<std::string>{"commit", "hide"}));
}

TEST_F(IBusInputTest, NoPanelNeverSubmitsOrDeletesEitherSelectionDirection) {
  using Cmd = commands::SessionCommand;
  commands::Output output;
  output.mutable_result()->set_type(commands::Result::STRING);
  output.mutable_result()->set_value(" ");
  output.mutable_callback()->mutable_session_command()->set_type(
      Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  for (const bool forward : {true, false}) {
    Snapshot("前𠮷田後", forward ? 1 : 3, forward ? 3 : 1);
    mozc_engine_peer().UpdateAll(wrapper_.get(), output);
    const auto signals = PanelAndDocumentSignals();
    ASSERT_EQ(signals.size(), 1);
    EXPECT_EQ(signals.front().find("aux Enable retained selection"), 0);
    EXPECT_TRUE(TakePreeditSignals().empty());
    EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(
        wrapper_.get(), forward ? IBUS_Return : IBUS_Escape, 0, 0));
    EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  }
}

TEST_F(IBusInputTest, UnconfirmedSelectionEditOnlyVetoesSpaceFallback) {
  using Cmd = commands::SessionCommand;
  commands::Output request;
  request.mutable_result()->set_type(commands::Result::STRING);
  request.mutable_result()->set_value("　");
  request.mutable_callback()->mutable_session_command()->set_type(
      Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
  Snapshot("前東京後", 3, 1);
  commands::Output replace;
  replace.mutable_result()->set_type(commands::Result::STRING);
  replace.mutable_result()->set_value("とうきょう");
  mozc_engine_peer().UpdateAll(wrapper_.get(), replace);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  // Neither the replacement nor a later commit proves deselection.
  enum class Step { kAfterReplacement, kAfterCommit, kInvalidReport };
  for (const Step step : {Step::kAfterReplacement, Step::kAfterCommit,
                          Step::kInvalidReport}) {
    SCOPED_TRACE(static_cast<int>(step));
    if (step == Step::kAfterCommit) {
      commands::Output result;
      result.mutable_result()->set_type(commands::Result::STRING);
      result.mutable_result()->set_value("とうきょう");
      mozc_engine_peer().UpdateAll(wrapper_.get(), result);
      EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
    } else if (step == Step::kInvalidReport) {
      // Equal but out-of-bounds positions cannot prove deselection either.
      Snapshot("前", 9, 9);
    }
    EXPECT_FALSE(mozc_engine_peer().surrounding_().has_value());
    const auto context = Key();
    EXPECT_TRUE(context.suppress_selection_space_fallback());
    EXPECT_FALSE(context.has_preceding_text());
    EXPECT_FALSE(context.has_following_text());
    EXPECT_FALSE(context.linux_session_feedback_eligible());
    EXPECT_EQ(context.mitsume_context_policy(),
              commands::Context::MITSUME_BLOCKED);
    mozc_engine_peer().UpdateAll(wrapper_.get(), request);
    EXPECT_TRUE(PanelAndDocumentSignals().empty());
  }
  Snapshot("前後", 1, 1);
  EXPECT_FALSE(Key().suppress_selection_space_fallback());
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
}

TEST_F(IBusInputTest, SelectionChangesDuringConversionNeverDeleteNewText) {
  EnableRetainedPanel();
  using Cmd = commands::SessionCommand;
  commands::Output request;
  request.mutable_result()->set_type(commands::Result::STRING);
  request.mutable_result()->set_value("　");
  request.mutable_callback()->mutable_session_command()->set_type(
      Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const Cmd& command, const auto&, commands::Output* out) {
        EXPECT_EQ(command.text(), "東京");
        Snapshot("前京都後", 1, 3);
        out->set_consumed(true);
        out->mutable_preedit()->add_segment()->set_value("東京");
        return true;
      });
  Snapshot("前東京後", 1, 3);
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  ExpectRefusal();
}

TEST_F(IBusInputTest, FailedIpcDropsPendingWorkUntilResetSucceeds) {
  using Cmd = commands::SessionCommand;
  Snapshot("前", 1, 1);
  commands::Output output;
  auto* callback = output.mutable_callback();
  callback->set_delay_millisec(5000);
  auto* resume = callback->mutable_session_command();
  resume->set_type(Cmd::RESUME_COMMAND_SEQUENCE);
  resume->set_command_sequence_generation(5);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  ASSERT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 1);
  ::testing::InSequence order;
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(false));
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce(Return(false))
      .WillOnce([](const Cmd& cmd, const auto&, auto*) {
        EXPECT_EQ(cmd.type(), Cmd::RESET_CONTEXT);
        return true;
      });
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
  EXPECT_FALSE(mozc_engine_peer().surrounding_().has_value());
  EXPECT_EQ(mozc_engine_peer().delayed_commands_().pending_count(), 0);
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
  EXPECT_FALSE(Key().has_preceding_text());
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, RevokedCapabilityCannotAuthorizeFallbackSpace) {
  using Cmd = commands::SessionCommand;
  auto* object = wrapper_->GetEngine();
  commands::Output fallback;
  fallback.set_consumed(true);
  fallback.mutable_result()->set_type(commands::Result::STRING);
  fallback.mutable_result()->set_value("　");
  fallback.mutable_callback()->mutable_session_command()->set_type(
      Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);

  for (uint cursor : {1u, 3u}) {
    Snapshot("前東京後", cursor, 4 - cursor);
    object->client_capabilities = 0;
    mozc_engine_->SetCapabilities(wrapper_.get(), 0);
    Snapshot("前東京後", cursor, cursor);  // Not authorized to observe.
    EXPECT_FALSE(mozc_engine_peer().surrounding_());
    const auto blocked = Key();
    EXPECT_TRUE(blocked.suppress_selection_space_fallback());
    EXPECT_FALSE(blocked.has_preceding_text());
    EXPECT_FALSE(blocked.has_following_text());
    EXPECT_FALSE(blocked.linux_session_feedback_eligible());
    mozc_engine_peer().UpdateAll(wrapper_.get(), fallback);
    EXPECT_TRUE(PanelAndDocumentSignals().empty());

    object->client_capabilities = IBUS_CAP_SURROUNDING_TEXT;
    mozc_engine_->SetCapabilities(wrapper_.get(), IBUS_CAP_SURROUNDING_TEXT);
    EXPECT_TRUE(Key().suppress_selection_space_fallback());
    EXPECT_FALSE(mozc_engine_peer().surrounding_());
    Snapshot("前東京後", cursor, cursor);
    EXPECT_FALSE(Key().suppress_selection_space_fallback());
    mozc_engine_peer().UpdateAll(wrapper_.get(), fallback);
    EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  }
}

TEST_F(IBusInputTest, ReconversionOnlyProtectsSpaceAcrossFailedReset) {
  EXPECT_CALL(*mock_, GetConfig(_)).WillOnce([](config::Config* config) {
    config->set_linux_panel_reconversion(true);
    config->set_linux_reconversion_only(true);
    return true;
  });
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  // No selection notification. A failed recovery must not let the host
  // apply the unmodified Space to a selection this engine cannot see.
  ::testing::InSequence order;
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(false));
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .Times(3)
      .WillRepeatedly(Return(false));
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57,
                                             IBUS_SHIFT_MASK));
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, LostKeyReplyProtectsOnlyReportedSelection) {
  Snapshot("前東京後", 1, 3);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(false));
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, LostReplyAndFailedResetStillProtectSelection) {
  Snapshot("前東京後", 3, 1);
  ::testing::InSequence order;
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(false));
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce(Return(false))
      .WillOnce(Return(false))
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([](const auto&, const commands::Context& context,
                   commands::Output* output) {
        EXPECT_FALSE(context.has_preceding_text());
        EXPECT_FALSE(context.has_following_text());
        EXPECT_FALSE(context.local_lexicon_normal_input());
        output->set_consumed(true);
        output->mutable_result()->set_type(commands::Result::STRING);
        output->mutable_result()->set_value("　");
        output->mutable_callback()->mutable_session_command()->set_type(
            commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  const auto space = [&] {
    return mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0);
  };
  EXPECT_TRUE(space());  // Reply lost.
  EXPECT_FALSE(mozc_engine_peer().surrounding_().has_value());
  EXPECT_TRUE(space());  // Recovery RPC fails.
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57,
                                            IBUS_SHIFT_MASK));
  EXPECT_TRUE(space());  // Reconnected, no new surrounding notification.
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, ResetRetainsOnlySelectionVetoWithinSameField) {
  commands::Output fallback;
  fallback.set_consumed(true);
  fallback.mutable_result()->set_type(commands::Result::STRING);
  fallback.mutable_result()->set_value("　");
  fallback.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
  for (int cursor : {1, 3}) {
    Snapshot("前𠮷田後", cursor, 4 - cursor);
    mozc_engine_->Reset(wrapper_.get());
    EXPECT_FALSE(mozc_engine_peer().surrounding_().has_value());
    mozc_engine_peer().UpdateAll(wrapper_.get(), fallback);
    EXPECT_TRUE(PanelAndDocumentSignals().empty());
    Snapshot("前𠮷田後", cursor, cursor);
    mozc_engine_peer().UpdateAll(wrapper_.get(), fallback);
    EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  }
  Snapshot("前𠮷田後", 3, 1);
  mozc_engine_->FocusOut(wrapper_.get());
  mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
  mozc_engine_peer().UpdateAll(wrapper_.get(), fallback);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
}

TEST_F(IBusInputTest, LostSpaceReplyHonorsVetoAcquiredDuringReset) {
  Snapshot("前東京後", 1, 1);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, auto*) {
        Snapshot("前東京後", 1, 3);
        mozc_engine_->SetContentType(wrapper_.get(), IBUS_INPUT_PURPOSE_FREE_FORM,
                                     1u << 11);
        return false;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_FALSE(mozc_engine_peer().surrounding_());
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, LateResetSuccessCannotUnlockFailedFocusReset) {
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, auto*) {
        mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
        Snapshot("前東京後", 3, 1);
        return true;
      })
      .WillOnce(Return(false))
      .WillOnce(Return(false));
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  mozc_engine_->Reset(wrapper_.get());
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, InterruptedRecoveryNeverForwardsToPasswordField) {
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce(Return(false))
      .WillOnce([this](const auto&, const auto&, auto*) {
        mozc_engine_->SetContentType(wrapper_.get(),
                                     IBUS_INPUT_PURPOSE_PASSWORD, 0);
        return true;
      })
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  mozc_engine_->Reset(wrapper_.get());
  EXPECT_FALSE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, InterruptedRecoveryPreservesNewSelectionVeto) {
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce(Return(false))
      .WillOnce([this](const auto&, const auto&, auto*) {
        mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
        Snapshot("前東京後", 3, 1);
        return true;
      })
      .WillOnce(Return(true));
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  mozc_engine_->Reset(wrapper_.get());
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_TRUE(mozc_engine_peer().surrounding_());
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, LostSpaceReplyWithoutSelectionStillPassesThrough) {
  Snapshot("前東京後", 1, 1);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).WillOnce(Return(false));
  EXPECT_FALSE(
      mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, SelectedSpaceRespectsPassThroughAndExplicitInsertion) {
  Snapshot("前東京後", 1, 3);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce(Return(true))
      .WillOnce([](const auto&, const auto&, commands::Output* output) {
        output->set_consumed(true);
        output->mutable_result()->set_type(commands::Result::STRING);
        output->mutable_result()->set_value(" ");
        return true;
      });
  EXPECT_FALSE(
      mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
}

TEST_F(IBusInputTest, SelectionClearedDuringKeyRpcNeverReceivesFallback) {
  Snapshot("前東京後", 1, 3);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* output) {
        Snapshot("前東京後", 1, 1);
        output->set_consumed(true);
        output->mutable_result()->set_type(commands::Result::STRING);
        output->mutable_result()->set_value("　");
        output->mutable_callback()->mutable_session_command()->set_type(
            commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, ExplicitReverseDoesNotTargetNewSelection) {
  Snapshot("前東京後", 1, 3);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* output) {
        Snapshot("前京都後", 1, 3);
        output->set_consumed(true);
        output->mutable_callback()->mutable_session_command()->set_type(
            commands::SessionCommand::CONVERT_REVERSE);
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(
      wrapper_.get(), IBUS_R, 19, IBUS_CONTROL_MASK | IBUS_SHIFT_MASK));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
}

TEST_F(IBusInputTest, FocusChangeDuringKeyRpcRejectsLateSpaceResult) {
  Snapshot("前東京後", 3, 1);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([this](const auto&, const auto&, commands::Output* output) {
        mozc_engine_->FocusOut(wrapper_.get());
        mozc_engine_->FocusIn(wrapper_.get(), EngineInterface::FocusKind::kInput);
        Snapshot("別欄", 2, 2);
        output->set_consumed(true);
        output->mutable_result()->set_type(commands::Result::STRING);
        output->mutable_result()->set_value("　");
        output->mutable_callback()->mutable_session_command()->set_type(
            commands::SessionCommand::RECONVERT_SELECTION_OR_INSERT_SPACE);
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_space, 57, 0));
  EXPECT_TRUE(PanelAndDocumentSignals().empty());
  ASSERT_TRUE(mozc_engine_peer().surrounding_().has_value());
  EXPECT_EQ(mozc_engine_peer().surrounding_()->preceding_text, "別欄");
}

TEST_F(IBusInputTest, RejectedReversePreeditCannotCommitOnNextEnter) {
  EnableRetainedPanel();
  using Cmd = commands::SessionCommand;
  Snapshot("前東京後", 1, 3);
  commands::Output request;
  request.mutable_callback()->mutable_session_command()->set_type(
      Cmd::CONVERT_REVERSE);
  // Simulate an engine that entered conversion, but returned a malformed
  // second segment. It will submit its unseen candidate unless reset.
  bool composing = false;
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([&](const Cmd& cmd, const auto&, commands::Output* out) {
        EXPECT_EQ(cmd.type(), Cmd::CONVERT_REVERSE);
        composing = true;
        out->set_consumed(true);
        auto* preedit = out->mutable_preedit();
        preedit->set_cursor(2);
        auto* first = preedit->add_segment();
        first->set_value("東");
        first->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
        first->set_value_length(1);
        auto* last = preedit->add_segment();
        last->set_value("\n");
        last->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
        last->set_value_length(1);
        return true;
      })
      .WillOnce([&](const Cmd& cmd, const auto&, auto*) {
        EXPECT_EQ(cmd.type(), Cmd::RESET_CONTEXT);
        composing = false;
        return true;
      });
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _)).Times(0);
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  ExpectRefusal();
  // The next key first recovers the session and restores the notice.
  // Enter dismisses it locally and cannot submit the unseen candidate.
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_Return, 28, 0));
  EXPECT_FALSE(composing);
  EXPECT_EQ(PanelAndDocumentSignals(),
            (std::vector<std::string>{
                "hide", "aux Selection unavailable. Press Enter or Esc to dismiss.",
                "hide"}));
}

TEST_F(IBusInputTest, UnsafeReverseReplyPreservesOriginal) {
  EnableRetainedPanel();
  using Cmd = commands::SessionCommand;
  Snapshot("前日本語後", 4, 1);
  commands::Output request;
  request.mutable_result()->set_type(commands::Result::STRING);
  request.mutable_result()->set_value("　");
  request.mutable_callback()->mutable_session_command()->set_type(
      Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& cmd, const auto&, commands::Output* out) {
        EXPECT_EQ(cmd.text(), "日本語");
        out->set_consumed(true);
        auto* preedit = out->mutable_preedit();
        preedit->set_cursor(3);
        auto* segment = preedit->add_segment();
        segment->set_value(std::string("日\0語", 7));
        segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
        segment->set_value_length(3);
        return true;
      });
  mozc_engine_peer().UpdateAll(wrapper_.get(), request);
  ExpectRefusal();
  EXPECT_TRUE(TakePreeditSignals().empty());
}

TEST_F(IBusInputTest, FailedReconversionNeverAppliesFallbackToSelection) {
  EnableRetainedPanel();
  using Cmd = commands::SessionCommand;
  commands::Output output;
  output.mutable_result()->set_type(commands::Result::STRING);
  output.mutable_result()->set_value(" ");
  output.mutable_callback()->mutable_session_command()->set_type(
      Cmd::RECONVERT_SELECTION_OR_INSERT_SPACE);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& command, const auto&, commands::Output* out) {
        EXPECT_EQ(command.type(), Cmd::CONVERT_REVERSE);
        EXPECT_EQ(command.text(), "東京");
        out->set_consumed(true);
        return true;
      });
  Snapshot("前東京後", 1, 3);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  ExpectRefusal();
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_Escape, 1, 0));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_TRUE(mozc_engine_peer().surrounding_().has_value());
  Snapshot("前\uFFFC後", 2, 1);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  ExpectRefusal();
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_Escape, 1, 0));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_FALSE(mozc_engine_peer().surrounding_().has_value());
  Snapshot(std::string(600, 'x').c_str(), 0, 600);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  ExpectRefusal();
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_Escape, 1, 0));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_FALSE(mozc_engine_peer().surrounding_().has_value());
  Snapshot("文", 2, 1);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  ExpectRefusal();
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_Escape, 1, 0));
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"hide"});
  EXPECT_FALSE(mozc_engine_peer().surrounding_().has_value());
  Snapshot("前後", 1, 1);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_EQ(PanelAndDocumentSignals(), std::vector<std::string>{"commit"});
  EXPECT_FALSE(mozc_engine_peer().surrounding_().has_value());
}

TEST_F(IBusInputTest, TemporaryAsciiKeepsLogicalModeAndAllowsExplicitReturn) {
  commands::Output output;
  auto* status = output.mutable_status();
  status->set_activated(true);
  status->set_mode(commands::HALF_ASCII);
  status->set_comeback_mode(commands::HIRAGANA);
  mozc_engine_peer().UpdateAll(wrapper_.get(), output);
  EXPECT_CALL(*mock_, SendKeyWithContext(_, _, _))
      .WillOnce([&](const commands::KeyEvent& key, const auto&,
                    commands::Output* reply) {
        EXPECT_EQ(key.mode(), commands::HIRAGANA);
        *reply = output;
        reply->set_consumed(true);
        return true;
      });
  EXPECT_TRUE(mozc_engine_->ProcessKeyEvent(wrapper_.get(), IBUS_a, 38, 0));
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce(
          [](const commands::SessionCommand& command, const auto&, auto*) {
            EXPECT_EQ(command.type(),
                      commands::SessionCommand::SWITCH_COMPOSITION_MODE);
            EXPECT_EQ(command.composition_mode(), commands::HIRAGANA);
            return true;
          });
  mozc_engine_->PropertyActivate(wrapper_.get(), "InputMode.Hiragana",
                                 PROP_STATE_CHECKED);
}

TEST_F(IBusInputTest, ModeMenuAppliesCommitAndUsesTurnOnFromDirect) {
  using Cmd = commands::SessionCommand;
  Snapshot("文", 1, 1);
  EXPECT_CALL(*mock_, SendCommandWithContext(_, _, _))
      .WillOnce([](const Cmd& command, const auto&, commands::Output* out) {
        EXPECT_EQ(command.type(), Cmd::TURN_OFF_IME);
        out->mutable_status()->set_activated(false);
        out->mutable_status()->set_mode(commands::HIRAGANA);
        out->mutable_result()->set_type(commands::Result::STRING);
        out->mutable_result()->set_value("文");
        return true;
      })
      .WillOnce([](const Cmd& command, const auto&, commands::Output* out) {
        EXPECT_EQ(command.type(), Cmd::TURN_ON_IME);
        EXPECT_EQ(command.composition_mode(), commands::FULL_KATAKANA);
        out->mutable_status()->set_activated(true);
        out->mutable_status()->set_mode(commands::FULL_KATAKANA);
        return true;
      });
  mozc_engine_->PropertyActivate(wrapper_.get(), "InputMode.Direct",
                                 PROP_STATE_CHECKED);
  EXPECT_EQ(PanelAndDocumentSignals(), (std::vector<std::string>{
      "commit", mozc_engine_peer().japanese_labels_() ? "aux 直接入力"
                                                      : "aux Direct input"}));
  EXPECT_FALSE(mozc_engine_peer().surrounding_().has_value());
  mozc_engine_->PropertyActivate(wrapper_.get(), "InputMode.Katakana",
                                 PROP_STATE_CHECKED);
}

// clang-format off
TEST(MozcEngineTest, CanUseMozcCandidateWindowTest_X11) {
  // Default enabled
  EXPECT_TRUE(CallCanUseMozcCandidateWindow(R"(
    mozc_renderer {
    }
  )", {})) << "mozc_renderer is enabled by default";

  EXPECT_TRUE(CallCanUseMozcCandidateWindow(R"(
    mozc_renderer {
      enabled : True
    }
  )", {}));

  EXPECT_FALSE(CallCanUseMozcCandidateWindow(R"(
    mozc_renderer {
      enabled : False
    }
  )", {}));

  EXPECT_FALSE(CallCanUseMozcCandidateWindow(R"(
    mozc_renderer {
      enabled : True
    }
  )", {
    {"MOZC_IBUS_CANDIDATE_WINDOW", "ibus"}
  })) << "MOZC_IBUS_CANDIDATE_WINDOW=ibus is still supported.";
}

TEST(MozcEngineTest, CanUseMozcCandidateWindowTest_Wayland) {
  EXPECT_FALSE(CallCanUseMozcCandidateWindow(R"(
    mozc_renderer {
      enabled : True
    }
  )", {
    {"WAYLAND_DISPLAY", "wayland-0"},
  }));

  EXPECT_FALSE(CallCanUseMozcCandidateWindow(R"(
    mozc_renderer {
      enabled : True
      compatible_wayland_desktop_names : []
    }
  )", {
    {"WAYLAND_DISPLAY", "wayland-0"},
    {"XDG_CURRENT_DESKTOP", "GNOME"}
  }));

  EXPECT_TRUE(CallCanUseMozcCandidateWindow(R"(
    mozc_renderer {
      enabled : True
      compatible_wayland_desktop_names : ["GNOME"]
    }
  )", {
    {"WAYLAND_DISPLAY", "wayland-0"},
    {"XDG_CURRENT_DESKTOP", "GNOME"}
  }));

  EXPECT_TRUE(CallCanUseMozcCandidateWindow(R"(
    mozc_renderer {
      enabled : True
      compatible_wayland_desktop_names : ["GNOME"]
    }
  )", {
    {"WAYLAND_DISPLAY", "wayland-0"},
    {"XDG_CURRENT_DESKTOP", "KDE:GNOME"}
  }));

  EXPECT_FALSE(CallCanUseMozcCandidateWindow(R"(
    mozc_renderer {
      enabled : True
      compatible_wayland_desktop_names : ["GNOME"]
    }
  )", {
    {"WAYLAND_DISPLAY", "wayland-0"},
    {"XDG_CURRENT_DESKTOP", "KDE"}
  }));

  EXPECT_FALSE(CallCanUseMozcCandidateWindow(R"(
    mozc_renderer {
      enabled : True
      compatible_wayland_desktop_names : ["GNOME"]
    }
  )", {
    {"WAYLAND_DISPLAY", "wayland-0"},
  }));

  EXPECT_TRUE(CallCanUseMozcCandidateWindow(R"(
    mozc_renderer {
      enabled : True
      compatible_wayland_desktop_names : ["GNOME", "KDE"]
    }
  )", {
    {"WAYLAND_DISPLAY", "wayland-0"},
    {"XDG_CURRENT_DESKTOP", "KDE"}
  }));
}
// clang-format on

}  // namespace ibus
}  // namespace mozc
