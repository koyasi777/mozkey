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

#include "renderer/renderer_server.h"

#include <atomic>
#include <memory>
#include <string>

#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "config/config_handler.h"
#include "ipc/ipc.h"
#include "ipc/ipc_test_util.h"
#include "protocol/config.pb.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/renderer_client.h"
#include "renderer/renderer_interface.h"
#include "renderer/renderer_style_handler.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace renderer {
namespace {

class TestRenderer : public RendererInterface {
 public:
  bool Activate() override { return true; }

  bool IsAvailable() const override { return true; }

  bool ExecCommand(const commands::RendererCommand& command) override {
    if (finished_.load(std::memory_order_acquire)) {
      return false;
    }
    counter_.fetch_add(1, std::memory_order_relaxed);
    return true;
  }

  void Reset() { counter_.store(0, std::memory_order_relaxed); }

  int counter() const { return counter_.load(std::memory_order_relaxed); }

  void Shutdown() { finished_.store(true, std::memory_order_release); }

 private:
  std::atomic<int> counter_ = 0;
  std::atomic<bool> finished_ = false;
};

class TestRendererServer : public RendererServer {
 public:
  TestRendererServer() : RendererServer(true /* for_testing */) {}

  int StartMessageLoop() override { return 0; }

  // Not async for testing
  bool AsyncExecCommand(absl::string_view proto_message) override {
    commands::RendererCommand command;
    command.ParseFromString(proto_message);
    return ExecCommandInternal(command);
  }
};

// A renderer launcher which does nothing.
class DummyRendererLauncher : public RendererLauncherInterface {
 public:
  void StartRenderer(
      absl::string_view name, absl::string_view renderer_path,
      bool disable_renderer_path_check,
      IPCClientFactoryInterface* ipc_client_factory_interface) override {
    LOG(INFO) << name << " " << renderer_path;
  }

  bool ForceTerminateRenderer(absl::string_view name) override { return true; }

  void OnFatal(RendererErrorType type) override {
    LOG(ERROR) << static_cast<int>(type);
  }

  bool IsAvailable() const override { return true; }

  bool CanConnect() const override { return true; }

  void SetPendingCommand(const commands::RendererCommand& command) override {}

  void set_suppress_error_dialog(bool suppress) override {}
};

class RendererServerTest : public testing::TestWithTempUserProfile {};

TEST_F(RendererServerTest, CustomDecorationFollowsPaletteNotSelectionMode) {
  using Config = config::Config;
  Config input = config::ConfigHandler::DefaultConfig();
  input.set_candidate_window_color_theme(Config::RENDERER_WINDOW_COLOR_CUSTOM);
  input.set_suggest_window_color_theme(Config::RENDERER_WINDOW_COLOR_FOLLOW_CANDIDATE);
  auto* candidate = input.mutable_candidate_window_presentation();
  candidate->set_selection_color(0);  // Explicit black is not absence.
  candidate->set_selection_style(Config::CandidatePresentation::SELECTION_ACCENT);
  auto* suggestion = input.mutable_suggest_window_presentation();
  suggestion->set_selection_color(0xff0000);
  suggestion->set_selection_style(Config::CandidatePresentation::SELECTION_OUTLINE);
  suggestion->set_spacing_adjustment(3);
  config::ConfigHandler::SetConfig(input);
  TestRendererServer server;
  RendererStyle c, s;
  ASSERT_TRUE(RendererStyleHandler::GetRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kCandidate, &c));
  ASSERT_TRUE(RendererStyleHandler::GetRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kSuggestion, &s));
  EXPECT_TRUE(c.has_candidate_selection_color());
  EXPECT_TRUE(s.has_candidate_selection_color());
  EXPECT_EQ(0u, c.candidate_selection_color());
  EXPECT_EQ(0u, s.candidate_selection_color());
  EXPECT_EQ(2, s.candidate_selection_style());
  EXPECT_EQ(3, s.candidate_spacing_adjustment());
  EXPECT_EQ(0xff0000u, config::ConfigHandler::GetSharedConfig()
                         ->suggest_window_presentation().selection_color());
}

TEST_F(RendererServerTest, StandardThemeDoesNotApplyStoredCustomDecoration) {
  using Config = config::Config;
  Config input = config::ConfigHandler::DefaultConfig();
  input.set_candidate_window_color_theme(Config::RENDERER_WINDOW_COLOR_DARK);
  input.set_suggest_window_color_theme(Config::RENDERER_WINDOW_COLOR_CUSTOM);
  input.mutable_candidate_window_presentation()->set_selection_color(0xff0000);
  input.mutable_suggest_window_presentation()->set_selection_color(0x008800);
  config::ConfigHandler::SetConfig(input);
  TestRendererServer server;
  RendererStyle c, s;
  ASSERT_TRUE(RendererStyleHandler::GetRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kCandidate, &c));
  ASSERT_TRUE(RendererStyleHandler::GetRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kSuggestion, &s));
  EXPECT_FALSE(c.has_candidate_selection_color());
  EXPECT_TRUE(s.has_candidate_selection_color());
  EXPECT_EQ(0x008800u, s.candidate_selection_color());
  EXPECT_EQ(0xff0000u, config::ConfigHandler::GetSharedConfig()
                         ->candidate_window_presentation().selection_color());
}

TEST_F(RendererServerTest, LegacyCustomPaletteKeepsDecorationFallback) {
  using Config = config::Config;
  Config input = config::ConfigHandler::DefaultConfig();
  input.set_candidate_window_color_theme(Config::RENDERER_WINDOW_COLOR_CUSTOM);
  input.set_suggest_window_color_theme(Config::RENDERER_WINDOW_COLOR_FOLLOW_CANDIDATE);
  input.mutable_candidate_window_presentation()->clear_selection_color();
  input.mutable_suggest_window_presentation()->set_selection_color(0xff0000);
  config::ConfigHandler::SetConfig(input);
  TestRendererServer server;
  RendererStyle c, s;
  ASSERT_TRUE(RendererStyleHandler::GetRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kCandidate, &c));
  ASSERT_TRUE(RendererStyleHandler::GetRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kSuggestion, &s));
  EXPECT_FALSE(c.has_candidate_selection_color());
  EXPECT_FALSE(s.has_candidate_selection_color());
}

TEST_F(RendererServerTest, UsesRubySpacingDefaultsWhenFieldsAreAbsent) {
  config::Config input = config::ConfigHandler::DefaultConfig();
  input.clear_ruby_window_custom_corner_radius();
  input.clear_ruby_window_horizontal_padding();
  input.clear_ruby_window_vertical_padding();
  input.clear_ruby_window_composition_gap();
  config::ConfigHandler::SetConfig(input);

  TestRendererServer server;

  const RendererStyleHandler::RubyWindowStyle style =
      RendererStyleHandler::GetRubyWindowStyle();
  EXPECT_EQ(16u, style.corner_radius);
  EXPECT_EQ(16u, style.horizontal_padding);
  EXPECT_EQ(3u, style.vertical_padding);
  EXPECT_EQ(8u, style.composition_gap);
  EXPECT_EQ(600u, style.font_weight);
}

TEST_F(RendererServerTest,
       UsesLiveConversionRubyVisibilityDefaultWhenFieldIsAbsent) {
  config::Config input = config::ConfigHandler::DefaultConfig();
  input.clear_show_live_conversion_ruby_window();
  config::ConfigHandler::SetConfig(input);

  TestRendererServer server;
  EXPECT_TRUE(RendererStyleHandler::GetRubyWindowStyle().enabled);
}

TEST_F(RendererServerTest, AppliesLiveConversionRubyVisibilityConfig) {
  config::Config input = config::ConfigHandler::DefaultConfig();
  input.set_show_live_conversion_ruby_window(false);
  config::ConfigHandler::SetConfig(input);

  TestRendererServer server;
  EXPECT_FALSE(RendererStyleHandler::GetRubyWindowStyle().enabled);
}

TEST_F(RendererServerTest, EnablesLiveConversionRubyWhenExplicitlyRequested) {
  config::Config input = config::ConfigHandler::DefaultConfig();
  input.set_show_live_conversion_ruby_window(true);
  config::ConfigHandler::SetConfig(input);

  TestRendererServer server;
  EXPECT_TRUE(RendererStyleHandler::GetRubyWindowStyle().enabled);
}

TEST_F(RendererServerTest, UsesFontWeightDefaultsWhenFieldsAreAbsent) {
  config::Config input = config::ConfigHandler::DefaultConfig();
  input.clear_candidate_window_font_weight();
  input.clear_suggest_window_font_weight();
  input.clear_ruby_window_font_weight();
  config::ConfigHandler::SetConfig(input);

  TestRendererServer server;

  RendererStyle candidate_style;
  RendererStyle suggestion_style;
  ASSERT_TRUE(RendererStyleHandler::GetRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kCandidate,
      &candidate_style));
  ASSERT_TRUE(RendererStyleHandler::GetRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kSuggestion,
      &suggestion_style));
  EXPECT_EQ(400, candidate_style.candidate_style().font_weight());
  EXPECT_EQ(400, suggestion_style.candidate_style().font_weight());
  EXPECT_EQ(600u, RendererStyleHandler::GetRubyWindowStyle().font_weight);
}

TEST_F(RendererServerTest, AppliesIndependentFontWeightsWithNormalization) {
  config::Config input = config::ConfigHandler::DefaultConfig();
  input.set_candidate_window_font_weight(149);
  input.set_suggest_window_font_weight(650);
  input.set_ruby_window_font_weight(999);
  config::ConfigHandler::SetConfig(input);

  TestRendererServer server;

  RendererStyle candidate_style;
  RendererStyle suggestion_style;
  ASSERT_TRUE(RendererStyleHandler::GetRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kCandidate,
      &candidate_style));
  ASSERT_TRUE(RendererStyleHandler::GetRendererStyleForWindowType(
      RendererStyleHandler::RendererStyleType::kSuggestion,
      &suggestion_style));
  EXPECT_EQ(100, candidate_style.candidate_style().font_weight());
  EXPECT_EQ(700, suggestion_style.candidate_style().font_weight());
  EXPECT_EQ(900u, RendererStyleHandler::GetRubyWindowStyle().font_weight);
}

TEST_F(RendererServerTest, UsesWindowEffectDefaultsWhenFieldsAreAbsent) {
  config::Config input = config::ConfigHandler::DefaultConfig();
  input.clear_candidate_window_shadow_size();
  input.clear_candidate_window_shadow_opacity_percent();
  input.clear_candidate_window_shadow_angle_degrees();
  input.clear_candidate_window_shadow_distance();
  input.clear_suggest_window_shadow_size();
  input.clear_suggest_window_shadow_opacity_percent();
  input.clear_suggest_window_shadow_angle_degrees();
  input.clear_suggest_window_shadow_distance();
  input.clear_ruby_window_shadow_size();
  input.clear_ruby_window_shadow_opacity_percent();
  input.clear_ruby_window_shadow_angle_degrees();
  input.clear_ruby_window_shadow_distance();
  config::ConfigHandler::SetConfig(input);

  TestRendererServer server;

  const auto candidate_effect =
      RendererStyleHandler::GetCandidateWindowEffectStyle(
          RendererStyleHandler::RendererStyleType::kCandidate);
  EXPECT_EQ(5u, candidate_effect.shadow.size);
  EXPECT_EQ(10u, candidate_effect.shadow.opacity_percent);
  EXPECT_EQ(45u, candidate_effect.shadow.angle_degrees);
  EXPECT_EQ(6u, candidate_effect.shadow.distance);

  const auto suggestion_effect =
      RendererStyleHandler::GetCandidateWindowEffectStyle(
          RendererStyleHandler::RendererStyleType::kSuggestion);
  EXPECT_EQ(5u, suggestion_effect.shadow.size);
  EXPECT_EQ(10u, suggestion_effect.shadow.opacity_percent);
  EXPECT_EQ(45u, suggestion_effect.shadow.angle_degrees);
  EXPECT_EQ(6u, suggestion_effect.shadow.distance);

  const RendererStyleHandler::RubyWindowStyle ruby =
      RendererStyleHandler::GetRubyWindowStyle();
  EXPECT_EQ(5u, ruby.shadow.size);
  EXPECT_EQ(8u, ruby.shadow.opacity_percent);
  EXPECT_EQ(45u, ruby.shadow.angle_degrees);
  EXPECT_EQ(3u, ruby.shadow.distance);
}

TEST_F(RendererServerTest, AppliesWindowEffectsWithClamping) {
  config::Config input = config::ConfigHandler::DefaultConfig();
  input.set_candidate_window_custom_corner_radius(999);
  input.set_suggest_window_custom_corner_radius(23);
  input.set_ruby_window_custom_corner_radius(999);
  input.set_candidate_window_opacity_percent(0);
  input.set_suggest_window_opacity_percent(999);
  input.set_ruby_window_opacity_percent(1);
  input.set_candidate_window_shadow_size(999);
  input.set_candidate_window_shadow_opacity_percent(999);
  input.set_candidate_window_shadow_angle_degrees(725);
  input.set_candidate_window_shadow_distance(999);
  input.set_suggest_window_shadow_size(0);
  input.set_suggest_window_shadow_opacity_percent(0);
  input.set_suggest_window_shadow_angle_degrees(450);
  input.set_suggest_window_shadow_distance(17);
  input.set_ruby_window_shadow_size(11);
  input.set_ruby_window_shadow_opacity_percent(37);
  input.set_ruby_window_shadow_angle_degrees(999);
  input.set_ruby_window_shadow_distance(999);
  config::ConfigHandler::SetConfig(input);

  TestRendererServer server;

  EXPECT_EQ(24u, RendererStyleHandler::GetCandidateWindowCornerRadius(
                     RendererStyleHandler::RendererStyleType::kCandidate));
  EXPECT_EQ(23u, RendererStyleHandler::GetCandidateWindowCornerRadius(
                     RendererStyleHandler::RendererStyleType::kSuggestion));

  const auto candidate_effect =
      RendererStyleHandler::GetCandidateWindowEffectStyle(
          RendererStyleHandler::RendererStyleType::kCandidate);
  EXPECT_EQ(20u, candidate_effect.opacity_percent);
  EXPECT_EQ(96u, candidate_effect.shadow.size);
  EXPECT_EQ(100u, candidate_effect.shadow.opacity_percent);
  EXPECT_EQ(5u, candidate_effect.shadow.angle_degrees);
  EXPECT_EQ(96u, candidate_effect.shadow.distance);

  const auto suggestion_effect =
      RendererStyleHandler::GetCandidateWindowEffectStyle(
          RendererStyleHandler::RendererStyleType::kSuggestion);
  EXPECT_EQ(100u, suggestion_effect.opacity_percent);
  EXPECT_EQ(0u, suggestion_effect.shadow.size);
  EXPECT_EQ(0u, suggestion_effect.shadow.opacity_percent);
  EXPECT_EQ(90u, suggestion_effect.shadow.angle_degrees);
  EXPECT_EQ(17u, suggestion_effect.shadow.distance);

  const RendererStyleHandler::RubyWindowStyle ruby =
      RendererStyleHandler::GetRubyWindowStyle();
  EXPECT_EQ(24u, ruby.corner_radius);
  EXPECT_EQ(20u, ruby.opacity_percent);
  EXPECT_EQ(11u, ruby.shadow.size);
  EXPECT_EQ(37u, ruby.shadow.opacity_percent);
  EXPECT_EQ(279u, ruby.shadow.angle_degrees);
  EXPECT_EQ(96u, ruby.shadow.distance);
}

TEST_F(RendererServerTest, AppliesRubySpacingConfigWithClamping) {
  config::Config input = config::ConfigHandler::DefaultConfig();
  input.set_ruby_window_horizontal_padding(999);
  input.set_ruby_window_vertical_padding(23);
  input.set_ruby_window_composition_gap(999);
  config::ConfigHandler::SetConfig(input);

  TestRendererServer server;

  const RendererStyleHandler::RubyWindowStyle style =
      RendererStyleHandler::GetRubyWindowStyle();
  EXPECT_EQ(40u, style.horizontal_padding);
  EXPECT_EQ(23u, style.vertical_padding);
  EXPECT_EQ(32u, style.composition_gap);
}

TEST_F(RendererServerTest, IPCTest) {
  mozc::IPCClientFactoryOnMemory on_memory_client_factory;

  auto server = std::make_unique<TestRendererServer>();
  TestRenderer renderer;
  server->SetRendererInterface(&renderer);
#ifdef __APPLE__
  server->SetMachPortManager(on_memory_client_factory.OnMemoryPortManager());
#endif  // __APPLE__
  renderer.Reset();

  // listening event
  server->StartServer();
  absl::SleepFor(absl::Seconds(1));

  DummyRendererLauncher launcher;
  std::unique_ptr<RendererClient> client = RendererClient::CreateForTesting(
      server->GetServiceName(), &on_memory_client_factory, &launcher,
      RendererClient::RendererPathCheckMode::DISABLED);

  commands::RendererCommand command;
  command.set_type(commands::RendererCommand::NOOP);

  // renderer is called via IPC
  client->ExecCommand(command);
  EXPECT_EQ(renderer.counter(), 1);

  client->ExecCommand(command);
  client->ExecCommand(command);
  client->ExecCommand(command);
  EXPECT_EQ(renderer.counter(), 4);

  // Gracefully shutdown the server.
  renderer.Shutdown();
  client->ExecCommand(command);
  server->Wait();
}

}  // namespace
}  // namespace renderer
}  // namespace mozc
