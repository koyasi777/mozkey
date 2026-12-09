// Copyright 2026 The Mozkey Authors.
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

#include "typing_sound/typing_sound_request.h"

#include "protocol/commands.pb.h"
#include "testing/gunit.h"

namespace mozc::typing_sound {
namespace {
using commands::Input;
using commands::KeyEvent;

Input MakeRequest() {
  Input input;
  input.set_type(Input::SEND_KEY);
  input.mutable_key()->set_key_code('a');
  input.mutable_key()->set_activated(true);
  input.mutable_key()->set_mode(commands::HIRAGANA);
  input.mutable_context()->set_request_typing_sound(true);
  return input;
}

TEST(TypingSoundRequestTest, TakesOnlyOnceAndPreservesContext) {
  Input input = MakeRequest();
  input.mutable_context()->set_preceding_text("unchanged");
  EXPECT_TRUE(TakeRequest(input));
  EXPECT_FALSE(input.context().has_request_typing_sound());
  EXPECT_EQ(input.context().preceding_text(), "unchanged");
  EXPECT_FALSE(TakeRequest(input));
  Input empty;
  ClearRequest(empty);
  EXPECT_FALSE(empty.has_context());
}

TEST(TypingSoundRequestTest, RejectsTestCommandAndSensitiveContext) {
  for (auto type : {Input::TEST_SEND_KEY, Input::SEND_COMMAND}) {
    Input input = MakeRequest();
    input.set_type(type);
    EXPECT_FALSE(TakeRequest(input));
    EXPECT_FALSE(input.context().has_request_typing_sound());
  }
  Input password = MakeRequest();
  password.mutable_context()->set_input_field_type(commands::Context::PASSWORD);
  EXPECT_FALSE(TakeRequest(password));
  Input private_input = MakeRequest();
  private_input.mutable_context()->set_is_private_input(true);
  EXPECT_FALSE(TakeRequest(private_input));
  Input off = MakeRequest();
  off.mutable_context()->set_request_typing_sound(false);
  EXPECT_FALSE(TakeRequest(off));
}

TEST(TypingSoundRequestTest, RejectsDirectModifiersAndModeKeys) {
  for (auto modifier : {KeyEvent::CTRL, KeyEvent::ALT, KeyEvent::LEFT_CTRL,
                        KeyEvent::RIGHT_CTRL, KeyEvent::LEFT_ALT,
                        KeyEvent::RIGHT_ALT, KeyEvent::KEY_UP}) {
    Input input = MakeRequest();
    input.mutable_key()->add_modifier_keys(modifier);
    EXPECT_FALSE(TakeRequest(input));
  }
  Input direct = MakeRequest();
  direct.mutable_key()->set_mode(commands::DIRECT);
  EXPECT_FALSE(TakeRequest(direct));
  Input inactive = MakeRequest();
  inactive.mutable_key()->set_activated(false);
  EXPECT_FALSE(TakeRequest(inactive));
  Input missing = MakeRequest();
  missing.mutable_key()->clear_activated();
  EXPECT_FALSE(TakeRequest(missing));
  Input mode_key = MakeRequest();
  mode_key.mutable_key()->set_special_key(KeyEvent::ON);
  EXPECT_FALSE(TakeRequest(mode_key));
}

TEST(TypingSoundRequestTest, AcceptsTextAndTypingSpecialKeys) {
  Input shifted = MakeRequest();
  shifted.mutable_key()->add_modifier_keys(KeyEvent::SHIFT);
  EXPECT_TRUE(TakeRequest(shifted));
  for (auto special : {KeyEvent::SPACE, KeyEvent::ENTER, KeyEvent::BACKSPACE,
                       KeyEvent::TAB}) {
    Input input = MakeRequest();
    input.mutable_key()->clear_key_code();
    input.mutable_key()->set_special_key(special);
    EXPECT_TRUE(TakeRequest(input));
  }
  Input no_key = MakeRequest();
  no_key.clear_key();
  EXPECT_FALSE(TakeRequest(no_key));
}
}  // namespace
}  // namespace mozc::typing_sound
