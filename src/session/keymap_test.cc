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

// Keymap utils of Mozc interface.

#include "session/keymap.h"

#include <istream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "base/config_file_stream.h"
#include "composer/key_parser.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/test_peer.h"

namespace mozc {
namespace keymap {
namespace {
config::Config GetDefaultConfig(config::Config::SessionKeymap keymap) {
  config::Config config;
  config.set_session_keymap(keymap);
  return config;
}
}  // namespace

class KeyMapManagerTestPeer : public testing::TestPeer<KeyMapManager> {
 public:
  explicit KeyMapManagerTestPeer(KeyMapManager& manager)
      : testing::TestPeer<KeyMapManager>(manager) {}

  PEER_METHOD(AddCommand);
  PEER_METHOD(Reset);
  PEER_METHOD(LoadStream);
  PEER_METHOD(LoadStreamWithErrors);
  PEER_METHOD(ParseCommandDirect);
  PEER_METHOD(ParseCommandPrecomposition);
  PEER_METHOD(ParseCommandComposition);
  PEER_METHOD(ParseCommandConversion);
};

class KeyMapTest : public testing::TestWithTempUserProfile {
 protected:
  bool isCompositionModeXCommandSupported() const {
    return KeyMapManager::kCompositionModeXCommandSupported;
  }
};

TEST_F(KeyMapTest, AddRule) {
  KeyMap<PrecompositionState> keymap;
  commands::KeyEvent key_event;
  // 'a'
  key_event.set_key_code(97);
  EXPECT_TRUE(keymap.AddRule(key_event, PrecompositionState::INSERT_CHARACTER));

  // 0 is treated as null input
  key_event.set_key_code(0);
  EXPECT_TRUE(keymap.AddRule(key_event, PrecompositionState::INSERT_CHARACTER));

  // 1 to 31 should be rejected.
  key_event.set_key_code(1);
  EXPECT_FALSE(
      keymap.AddRule(key_event, PrecompositionState::INSERT_CHARACTER));
  key_event.set_key_code(31);
  EXPECT_FALSE(
      keymap.AddRule(key_event, PrecompositionState::INSERT_CHARACTER));

  // 32 (space) is also invalid input.
  key_event.set_key_code(32);
  EXPECT_FALSE(
      keymap.AddRule(key_event, PrecompositionState::INSERT_CHARACTER));

  // 33 (!) is a valid input.
  key_event.set_key_code(33);
  EXPECT_TRUE(keymap.AddRule(key_event, PrecompositionState::INSERT_CHARACTER));

  // 8bit char is a valid input.
  key_event.set_key_code(127);
  EXPECT_TRUE(keymap.AddRule(key_event, PrecompositionState::INSERT_CHARACTER));
  key_event.set_key_code(255);
  EXPECT_TRUE(keymap.AddRule(key_event, PrecompositionState::INSERT_CHARACTER));
}

TEST_F(KeyMapTest, GetCommand) {
  {
    KeyMap<PrecompositionState> keymap;
    commands::KeyEvent init_key_event;
    init_key_event.set_key_code(97);
    EXPECT_TRUE(
        keymap.AddRule(init_key_event, PrecompositionState::INSERT_CHARACTER));

    commands::KeyEvent key_event;
    PrecompositionState::Commands command;
    key_event.set_key_code(97);
    EXPECT_TRUE(keymap.GetCommand(key_event, &command));
    EXPECT_EQ(command, PrecompositionState::INSERT_CHARACTER);

    key_event.Clear();
    key_event.set_key_code(98);
    EXPECT_FALSE(keymap.GetCommand(key_event, &command));
  }
  {
    KeyMap<PrecompositionState> keymap;
    commands::KeyEvent init_key_event;
    init_key_event.set_special_key(commands::KeyEvent::TEXT_INPUT);
    EXPECT_TRUE(
        keymap.AddRule(init_key_event, PrecompositionState::INSERT_CHARACTER));

    commands::KeyEvent key_event;
    PrecompositionState::Commands command;
    key_event.set_key_string("hoge");
    EXPECT_TRUE(keymap.GetCommand(key_event, &command));
    EXPECT_EQ(command, PrecompositionState::INSERT_CHARACTER);
  }
  {
    KeyMap<CompositionState> keymap;
    commands::KeyEvent init_key_event;
    init_key_event.set_key_code(97);
    EXPECT_TRUE(
        keymap.AddRule(init_key_event, CompositionState::INSERT_CHARACTER));

    commands::KeyEvent key_event;
    CompositionState::Commands command;
    key_event.set_key_code(97);
    EXPECT_TRUE(keymap.GetCommand(key_event, &command));
    EXPECT_EQ(command, CompositionState::INSERT_CHARACTER);

    key_event.Clear();
    key_event.set_key_code(98);
    EXPECT_FALSE(keymap.GetCommand(key_event, &command));
  }
  {
    KeyMap<CompositionState> keymap;
    commands::KeyEvent init_key_event;
    init_key_event.set_special_key(commands::KeyEvent::ENTER);
    EXPECT_TRUE(keymap.AddRule(init_key_event, CompositionState::COMMIT));

    init_key_event.Clear();
    init_key_event.set_special_key(commands::KeyEvent::DEL);
    init_key_event.add_modifier_keys(commands::KeyEvent::CTRL);
    init_key_event.add_modifier_keys(commands::KeyEvent::ALT);
    EXPECT_TRUE(keymap.AddRule(init_key_event, CompositionState::IME_OFF));

    commands::KeyEvent key_event;
    CompositionState::Commands command;

    // ENTER
    key_event.Clear();
    key_event.set_special_key(commands::KeyEvent::ENTER);
    EXPECT_TRUE(keymap.GetCommand(key_event, &command));
    EXPECT_EQ(command, CompositionState::COMMIT);

    // CTRL-ALT-DELETE
    key_event.Clear();
    key_event.set_special_key(commands::KeyEvent::DEL);
    key_event.add_modifier_keys(commands::KeyEvent::CTRL);
    key_event.add_modifier_keys(commands::KeyEvent::ALT);
    EXPECT_TRUE(keymap.GetCommand(key_event, &command));
    EXPECT_EQ(command, CompositionState::IME_OFF);
  }
}

TEST_F(KeyMapTest, GetCommandSequence) {
  KeyMap<CompositionState> keymap;

  commands::KeyEvent init_key_event;
  init_key_event.set_special_key(commands::KeyEvent::ENTER);

  EXPECT_TRUE(keymap.AddRule(
      init_key_event, CompositionState::COMMIT,
      CommandSequence{"Commit", "IMEOff"}));

  commands::KeyEvent key_event;
  key_event.set_special_key(commands::KeyEvent::ENTER);

  CompositionState::Commands command;
  EXPECT_TRUE(keymap.GetCommand(key_event, &command));
  EXPECT_EQ(command, CompositionState::COMMIT);

  CommandSequence sequence;
  EXPECT_TRUE(keymap.GetCommandSequence(key_event, &sequence));
  ASSERT_EQ(sequence.size(), 2);
  EXPECT_EQ(sequence[0], "Commit");
  EXPECT_EQ(sequence[1], "IMEOff");
}

#if defined(__linux__) && !defined(__ANDROID__)
TEST_F(KeyMapTest, LinuxShiftShortcutFallbackRespectsExplicitUpperCase) {
  KeyMapManager manager;
  KeyMapManagerTestPeer peer(manager);
  ASSERT_TRUE(peer.AddCommand("Precomposition", "Ctrl Shift r", "Reconvert"));
  commands::KeyEvent key;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Shift R", &key));
  PrecompositionState::Commands action;
  ASSERT_TRUE(manager.GetCommandPrecomposition(key, &action));
  EXPECT_EQ(action, PrecompositionState::RECONVERT);
  ASSERT_TRUE(peer.AddCommand("Precomposition", "Ctrl Shift R", "IMEOff"));
  ASSERT_TRUE(manager.GetCommandPrecomposition(key, &action));
  EXPECT_EQ(action, PrecompositionState::IME_OFF);
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Shift r", &key));
  ASSERT_TRUE(manager.GetCommandPrecomposition(key, &action));
  EXPECT_EQ(action, PrecompositionState::RECONVERT);
}
#endif

TEST_F(KeyMapTest, AddCommandSequence) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);

  EXPECT_TRUE(manager_peer.AddCommand(
      "Composition", "Ctrl Enter", "Convert|ConvertNext|Commit"));

  commands::KeyEvent key_event;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Enter", &key_event));

  CompositionState::Commands first_command;
  EXPECT_TRUE(manager.GetCommandComposition(key_event, &first_command));
  EXPECT_EQ(first_command, CompositionState::CONVERT);

  CommandSequence sequence;
  EXPECT_TRUE(manager.GetCommandSequenceComposition(key_event, &sequence));
  ASSERT_EQ(sequence.size(), 3);
  EXPECT_EQ(sequence[0], "Convert");
  EXPECT_EQ(sequence[1], "ConvertNext");
  EXPECT_EQ(sequence[2], "Commit");
}

TEST_F(KeyMapTest, ExplicitCancelLastLearningIsPrecompositionOnly) {
  KeyMapManager manager;
  KeyMapManagerTestPeer peer(manager);
  EXPECT_TRUE(peer.AddCommand("Precomposition", "Ctrl Shift Backspace",
                              "CancelLastLearning"));
  EXPECT_FALSE(peer.AddCommand("Composition", "Ctrl Shift Backspace",
                               "CancelLastLearning"));
  EXPECT_FALSE(peer.AddCommand("Conversion", "Ctrl Shift Backspace",
                               "CancelLastLearning"));

  commands::KeyEvent key;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Shift Backspace", &key));
  PrecompositionState::Commands action;
  ASSERT_TRUE(manager.GetCommandPrecomposition(key, &action));
  EXPECT_EQ(action, PrecompositionState::CANCEL_LAST_LEARNING);
  CommandSequence sequence;
  ASSERT_TRUE(manager.GetCommandSequencePrecomposition(key, &sequence));
  ASSERT_EQ(sequence.size(), 1);
  EXPECT_EQ(sequence.front(), "CancelLastLearning");
}

TEST_F(KeyMapTest, ZenzManualCommandAndDelayGrammar) {
  KeyMapManager manager;
  KeyMapManagerTestPeer peer(manager);

  EXPECT_TRUE(peer.AddCommand(
      "Precomposition", "Ctrl Shift Space",
      "ReconvertSelectionOrInsertSpace|Delay(700)|ForceZenzLiveCorrection"));
  EXPECT_TRUE(peer.AddCommand(
      "Composition", "Ctrl Shift Enter",
      "ForceZenzLiveCorrection"));
  EXPECT_TRUE(peer.AddCommand(
      "Conversion", "Ctrl Shift Enter",
      "ForceZenzLiveCorrection"));
  EXPECT_TRUE(peer.AddCommand(
      "Composition", "Ctrl Shift Space",
      "ForceZenzLiveCorrectionWithoutFeedback"));
  EXPECT_TRUE(peer.AddCommand(
      "Conversion", "Ctrl Shift Space",
      "ForceZenzLiveCorrectionWithoutFeedback"));

  commands::KeyEvent key;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Shift Space", &key));
  CommandSequence seq;
  ASSERT_TRUE(manager.GetCommandSequencePrecomposition(key, &seq));
  ASSERT_EQ(seq.size(), 3);
  EXPECT_EQ(seq[1], "Delay(700)");
  EXPECT_EQ(seq[2], "ForceZenzLiveCorrection");

  EXPECT_FALSE(peer.AddCommand("Composition", "Ctrl Enter",
                               "Convert|Delay(-1)|Commit"));
  EXPECT_FALSE(peer.AddCommand("Composition", "Ctrl Enter",
                               "Convert|Delay(5001)|Commit"));
  EXPECT_FALSE(peer.AddCommand("Composition", "Ctrl Enter",
                               "Convert|Delay(2.85)|Commit"));
  EXPECT_TRUE(peer.AddCommand("Composition", "Ctrl Enter",
                              "Convert|Delay(0)|Commit"));
  EXPECT_TRUE(peer.AddCommand("Composition", "Ctrl Enter",
                              "Convert|Delay(5000)|Commit"));
  EXPECT_FALSE(peer.AddCommand("Composition", "Ctrl Shift F11",
                                "ForceZenzLiveCorrection|Delay(700)|Commit"));
  EXPECT_FALSE(peer.AddCommand("Conversion", "Ctrl Shift F11",
                                "ConvertNext|ForceZenzLiveCorrection|Commit"));
  EXPECT_FALSE(peer.AddCommand(
      "Conversion", "Ctrl Shift F11",
      "ConvertNext|ForceZenzLiveCorrectionWithoutFeedback|Commit"));
  EXPECT_TRUE(peer.AddCommand("Composition", "Ctrl Shift F11",
                               "Convert|Delay(700)|ForceZenzLiveCorrection"));
  EXPECT_FALSE(peer.AddCommand("Composition", "Ctrl Enter",
                               "Delay(700)|Commit"));
}

TEST_F(KeyMapTest, ZenzConversionOverridesAndInheritsConversion) {
  KeyMapManager manager;
  KeyMapManagerTestPeer peer(manager);
  EXPECT_TRUE(peer.AddCommand("Conversion", "Space", "ConvertNext"));
  EXPECT_TRUE(peer.AddCommand("Conversion", "Ctrl Enter", "Commit"));
  EXPECT_TRUE(peer.AddCommand("ZenzConversion", "Space", "RevertZenzToMozc"));
  EXPECT_FALSE(peer.AddCommand("UnknownZenzState", "Space", "Commit"));
  EXPECT_FALSE(peer.AddCommand("ZenzConversion", "Space", "NoSuchCommand"));
  EXPECT_FALSE(peer.AddCommand("ZenzConversion", "Alt Space",
                               "RevertZenzToMozc|IMEOff"));

  commands::KeyEvent space;
  ASSERT_TRUE(KeyParser::ParseKey("Space", &space));
  CommandSequence sequence;
  ASSERT_TRUE(manager.GetCommandSequenceConversion(space, &sequence));
  ASSERT_EQ(sequence.size(), 1);
  EXPECT_EQ(sequence[0], "ConvertNext");

  ASSERT_TRUE(manager.GetCommandSequenceZenzConversion(space, &sequence));
  ASSERT_EQ(sequence.size(), 1);
  EXPECT_EQ(sequence[0], "RevertZenzToMozc");

  commands::KeyEvent enter;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Enter", &enter));
  ASSERT_TRUE(manager.GetCommandSequenceZenzConversion(enter, &sequence));
  ASSERT_EQ(sequence.size(), 1);
  EXPECT_EQ(sequence[0], "Commit");
}

TEST_F(KeyMapTest, ExplicitSuggestionDoesNotInheritComposition) {
  KeyMapManager manager(GetDefaultConfig(config::Config::MSIME));
  commands::KeyEvent key;
  CommandSequence sequence;
  ASSERT_TRUE(KeyParser::ParseKey("Shift Enter", &key));
  ASSERT_TRUE(manager.GetCommandSequenceExplicitSuggestion(key, &sequence));
  ASSERT_EQ(sequence.size(), 1);
  EXPECT_EQ(sequence.front(), "CommitFirstSuggestion");

  ConversionState::Commands command;
  ASSERT_TRUE(manager.ResolveConversionCommandName("CommitFirstSuggestion",
                                                   &command));
  EXPECT_EQ(command, ConversionState::COMMIT_FIRST_SUGGESTION);

  ASSERT_TRUE(KeyParser::ParseKey("Enter", &key));
  EXPECT_FALSE(manager.GetCommandSequenceExplicitSuggestion(key, &sequence));
  ASSERT_TRUE(manager.GetCommandSequenceSuggestion(key, &sequence));
  EXPECT_EQ(sequence.front(), "Commit");
}

TEST_F(KeyMapTest, LiveAndZenzConversionPrecedenceAndFallback) {
  KeyMapManager manager;
  KeyMapManagerTestPeer peer(manager);
  peer.Reset();
  EXPECT_TRUE(peer.AddCommand("Conversion", "Backspace", "Cancel"));
  EXPECT_TRUE(peer.AddCommand("Conversion", "Ctrl Enter", "Commit"));
  EXPECT_TRUE(peer.AddCommand("LiveConversion", "Backspace", "Backspace"));
  EXPECT_TRUE(peer.AddCommand("ZenzConversion", "Backspace", "IMEOff"));

  commands::KeyEvent key;
  ASSERT_TRUE(KeyParser::ParseKey("Backspace", &key));
  CommandSequence sequence;
  bool specialized = false;
  ASSERT_TRUE(manager.GetCommandSequenceLiveConversion(key, &sequence,
                                                       &specialized));
  EXPECT_TRUE(specialized);
  ASSERT_EQ(sequence.size(), 1);
  EXPECT_EQ(sequence[0], "Backspace");

  ASSERT_TRUE(manager.GetCommandSequenceZenzLiveConversion(
      key, &sequence, &specialized));
  EXPECT_TRUE(specialized);
  ASSERT_EQ(sequence.size(), 1);
  EXPECT_EQ(sequence[0], "IMEOff");

  key.Clear();
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Enter", &key));
  ASSERT_TRUE(manager.GetCommandSequenceZenzLiveConversion(
      key, &sequence, &specialized));
  EXPECT_FALSE(specialized);
  ASSERT_EQ(sequence.size(), 1);
  EXPECT_EQ(sequence[0], "Commit");

  EXPECT_FALSE(peer.AddCommand("LiveConverion", "Space", "ConvertNext"));
}

TEST_F(KeyMapTest, ZenzLiveInheritsLiveWhileManualZenzInheritsOrdinary) {
  KeyMapManager manager;
  KeyMapManagerTestPeer peer(manager);
  peer.Reset();
  EXPECT_TRUE(peer.AddCommand("Conversion", "Backspace", "Cancel"));
  EXPECT_TRUE(peer.AddCommand("LiveConversion", "Backspace", "Backspace"));
  commands::KeyEvent key;
  ASSERT_TRUE(KeyParser::ParseKey("Backspace", &key));
  CommandSequence sequence;
  bool specialized = false;
  ASSERT_TRUE(manager.GetCommandSequenceZenzLiveConversion(
      key, &sequence, &specialized));
  EXPECT_TRUE(specialized);
  EXPECT_EQ(sequence.front(), "Backspace");
  ASSERT_TRUE(manager.GetCommandSequenceZenzConversion(
      key, &sequence, &specialized));
  EXPECT_FALSE(specialized);
  EXPECT_EQ(sequence.front(), "Cancel");
}

TEST_F(KeyMapTest, BuiltinKeymapsExplicitlyBindZenzSpaceRevert) {
  commands::KeyEvent space;
  ASSERT_TRUE(KeyParser::ParseKey("Space", &space));
  for (const config::Config::SessionKeymap kind :
       {config::Config::ATOK, config::Config::MSIME, config::Config::KOTOERI,
        config::Config::MOBILE, config::Config::CHROMEOS}) {
    KeyMapManager manager(GetDefaultConfig(kind));
    CommandSequence ordinary;
    ASSERT_TRUE(manager.GetCommandSequenceConversion(space, &ordinary));
    ASSERT_EQ(ordinary.size(), 1);
    EXPECT_EQ(ordinary.front(), "ConvertNext");

    CommandSequence zenz;
    ASSERT_TRUE(manager.GetCommandSequenceZenzConversion(space, &zenz));
    ASSERT_EQ(zenz.size(), 1);
    EXPECT_EQ(zenz.front(), "RevertZenzToMozc");
  }
}

TEST_F(KeyMapTest, BuiltinKeymapsBindZenzCtrlDeleteSeparately) {
  commands::KeyEvent key;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Delete", &key));
  for (const config::Config::SessionKeymap kind :
       {config::Config::ATOK, config::Config::MSIME, config::Config::KOTOERI,
        config::Config::MOBILE, config::Config::CHROMEOS}) {
    KeyMapManager manager(GetDefaultConfig(kind));
    CommandSequence ordinary;
    ASSERT_TRUE(manager.GetCommandSequenceConversion(key, &ordinary));
    ASSERT_EQ(ordinary.size(), 1);
    EXPECT_EQ(ordinary.front(), "DeleteSelectedCandidate");

    CommandSequence zenz;
    bool specialized = false;
    ASSERT_TRUE(manager.GetCommandSequenceZenzConversion(
        key, &zenz, &specialized));
    EXPECT_TRUE(specialized);
    ASSERT_EQ(zenz.size(), 1);
    EXPECT_EQ(zenz.front(), "BlockVisibleZenzCorrection");
    ASSERT_TRUE(manager.GetCommandSequenceZenzLiveConversion(
        key, &zenz, &specialized));
    EXPECT_TRUE(specialized);
    EXPECT_EQ(zenz.front(), "BlockVisibleZenzCorrection");
  }
}

TEST_F(KeyMapTest, ZenzBlockMustBeStandalone) {
  KeyMapManager manager;
  KeyMapManagerTestPeer peer(manager);
  EXPECT_TRUE(peer.AddCommand("ZenzConversion", "Ctrl Delete",
                              "BlockVisibleZenzCorrection"));
  EXPECT_FALSE(peer.AddCommand("ZenzConversion", "Ctrl Shift Delete",
                               "BlockVisibleZenzCorrection|Commit"));
  EXPECT_FALSE(peer.AddCommand("Conversion", "Ctrl Alt Delete",
                               "Commit|BlockVisibleZenzCorrection"));
}

TEST_F(KeyMapTest, BuiltinKeymapsInheritZenzBackspaceFromOrigin) {
  commands::KeyEvent backspace;
  ASSERT_TRUE(KeyParser::ParseKey("Backspace", &backspace));
  for (const config::Config::SessionKeymap kind :
       {config::Config::ATOK, config::Config::MSIME, config::Config::KOTOERI,
        config::Config::MOBILE, config::Config::CHROMEOS}) {
    KeyMapManager manager(GetDefaultConfig(kind));
    CommandSequence ordinary;
    ASSERT_TRUE(manager.GetCommandSequenceConversion(backspace, &ordinary));
    EXPECT_EQ(ordinary.front(), "Cancel");
    CommandSequence live;
    ASSERT_TRUE(manager.GetCommandSequenceLiveConversion(backspace, &live));
    EXPECT_EQ(live.front(), "Backspace");
    CommandSequence zenz;
    bool specialized = true;
    ASSERT_TRUE(manager.GetCommandSequenceZenzConversion(
        backspace, &zenz, &specialized));
    EXPECT_FALSE(specialized);
    EXPECT_EQ(zenz.front(), "Cancel");
    ASSERT_TRUE(manager.GetCommandSequenceZenzLiveConversion(
        backspace, &zenz, &specialized));
    EXPECT_TRUE(specialized);
    EXPECT_EQ(zenz.front(), "Backspace");
  }
}

TEST_F(KeyMapTest, ZenzConversionBackspaceCommandAndOverrideFlag) {
  KeyMapManager manager;
  KeyMapManagerTestPeer peer(manager);
  // Start from a known-empty keymap; platform defaults can bind Ctrl Enter.
  peer.Reset();
  EXPECT_TRUE(peer.AddCommand("Conversion", "Backspace", "Cancel"));
  EXPECT_TRUE(peer.AddCommand("ZenzConversion", "Space", "Backspace"));
  EXPECT_TRUE(peer.AddCommand("ZenzConversion", "Backspace", "Commit"));

  commands::KeyEvent key;
  CommandSequence sequence;
  bool overridden = false;
  ASSERT_TRUE(KeyParser::ParseKey("Space", &key));
  ASSERT_TRUE(manager.GetCommandSequenceZenzConversion(key, &sequence,
                                                       &overridden));
  EXPECT_TRUE(overridden);
  ASSERT_EQ(sequence.size(), 1);
  EXPECT_EQ(sequence.front(), "Backspace");

  key.Clear();
  ASSERT_TRUE(KeyParser::ParseKey("Backspace", &key));
  ASSERT_TRUE(manager.GetCommandSequenceZenzConversion(key, &sequence,
                                                       &overridden));
  EXPECT_TRUE(overridden);
  ASSERT_EQ(sequence.size(), 1);
  EXPECT_EQ(sequence.front(), "Commit");

  key.Clear();
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Enter", &key));
  EXPECT_FALSE(manager.GetCommandSequenceZenzConversion(key, &sequence,
                                                        &overridden));
  EXPECT_FALSE(overridden);

  EXPECT_TRUE(peer.AddCommand("Conversion", "Ctrl Enter", "Commit"));
  ASSERT_TRUE(manager.GetCommandSequenceZenzConversion(key, &sequence,
                                                       &overridden));
  EXPECT_FALSE(overridden);
  ASSERT_EQ(sequence.size(), 1);
  EXPECT_EQ(sequence.front(), "Commit");
}

TEST_F(KeyMapTest, AddCommandSequenceRejectsInvalidFirstCommand) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);

  // ConvertNext is a Conversion-state command. It must not be accepted as the
  // first command of a Composition-state binding.
  EXPECT_FALSE(manager_peer.AddCommand(
      "Composition", "Ctrl Enter", "ConvertNext|Commit"));
}

TEST_F(KeyMapTest, AddCommandSequenceRejectsUnknownLaterCommand) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);

  EXPECT_FALSE(manager_peer.AddCommand(
      "Composition", "Ctrl Enter", "Convert|NoSuchCommand|Commit"));
}

TEST_F(KeyMapTest, GetCommandForKeyString) {
  KeyMap<PrecompositionState> keymap;

  // When a key event is not registered, GetCommand should return false.
  {
    commands::KeyEvent key_event;
    PrecompositionState::Commands command;
    key_event.set_key_code(97);
    EXPECT_FALSE(keymap.GetCommand(key_event, &command));
  }

  // When a key event is not registered, GetCommand should return false even if
  // the key event has |key_string|. See also b/9684668
  {
    commands::KeyEvent key_event;
    PrecompositionState::Commands command;
    key_event.set_key_code(97);
    key_event.set_key_string("a");
    EXPECT_FALSE(keymap.GetCommand(key_event, &command));
  }

  // Special case for b/4170089. VK_PACKET on Windows will be encoded as
  // {
  //   key_code: (empty)
  //   key_string: (the Unicode string to be input)
  // }
  // We always treat such key events as INSERT_CHARACTER command.
  {
    commands::KeyEvent key_event;
    PrecompositionState::Commands command;
    key_event.set_key_string("a");
    EXPECT_FALSE(keymap.GetCommand(key_event, &command));
  }

  // After adding the rule of TEXT_INPUT -> INSERT_CHARACTER, the above cases
  // should return INSERT_CHARACTER.
  commands::KeyEvent text_input_key_event;
  text_input_key_event.set_special_key(commands::KeyEvent::TEXT_INPUT);
  keymap.AddRule(text_input_key_event, PrecompositionState::INSERT_CHARACTER);

  // key_code = 97, key_string = empty
  {
    commands::KeyEvent key_event;
    PrecompositionState::Commands command;
    key_event.set_key_code(97);
    EXPECT_TRUE(keymap.GetCommand(key_event, &command));
    EXPECT_EQ(command, PrecompositionState::INSERT_CHARACTER);
  }

  // key_code = 97, key_string = "a"
  {
    commands::KeyEvent key_event;
    PrecompositionState::Commands command;
    key_event.set_key_code(97);
    key_event.set_key_string("a");
    EXPECT_TRUE(keymap.GetCommand(key_event, &command));
    EXPECT_EQ(command, PrecompositionState::INSERT_CHARACTER);
  }

  // key_code = empty, key_string = "a"
  {
    commands::KeyEvent key_event;
    PrecompositionState::Commands command;
    key_event.set_key_string("a");
    EXPECT_TRUE(keymap.GetCommand(key_event, &command));
    EXPECT_EQ(command, PrecompositionState::INSERT_CHARACTER);
  }
}

TEST_F(KeyMapTest, GetCommandKeyStub) {
  KeyMap<PrecompositionState> keymap;
  commands::KeyEvent init_key_event;
  init_key_event.set_special_key(commands::KeyEvent::TEXT_INPUT);
  EXPECT_TRUE(
      keymap.AddRule(init_key_event, PrecompositionState::INSERT_CHARACTER));

  PrecompositionState::Commands command;
  commands::KeyEvent key_event;
  key_event.set_key_code(97);
  EXPECT_TRUE(keymap.GetCommand(key_event, &command));
  EXPECT_EQ(command, PrecompositionState::INSERT_CHARACTER);
}

TEST_F(KeyMapTest, GetCommand_overlay) {
  config::Config config;
  config.set_session_keymap(config::Config::MSIME);
  config.add_overlay_keymaps(
      config::Config::OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF);
  KeyMapManager manager(config);
  {
    commands::KeyEvent key_event;
    key_event.set_special_key(commands::KeyEvent::HENKAN);
    DirectInputState::Commands command;
    EXPECT_TRUE(manager.GetCommandDirect(key_event, &command));
    // MSIME defines HENKAN as Reconvert, but the overlay defines it as IME_ON.
    EXPECT_EQ(command, DirectInputState::Commands::IME_ON);
  }
}

TEST_F(KeyMapTest, GetKeyMapFileName) {
  EXPECT_STREQ("system://atok.tsv",
               KeyMapManager::GetKeyMapFileName(config::Config::ATOK));
  EXPECT_STREQ("system://mobile.tsv",
               KeyMapManager::GetKeyMapFileName(config::Config::MOBILE));
  EXPECT_STREQ("system://ms-ime.tsv",
               KeyMapManager::GetKeyMapFileName(config::Config::MSIME));
  EXPECT_STREQ("system://kotoeri.tsv",
               KeyMapManager::GetKeyMapFileName(config::Config::KOTOERI));
  EXPECT_STREQ("system://chromeos.tsv",
               KeyMapManager::GetKeyMapFileName(config::Config::CHROMEOS));
  EXPECT_STREQ("user://keymap.tsv",
               KeyMapManager::GetKeyMapFileName(config::Config::CUSTOM));
}

TEST_F(KeyMapTest, DefaultKeyBindings) {
  KeyMapManager manager;

  std::istringstream iss("", std::istringstream::in);
  EXPECT_TRUE(KeyMapManagerTestPeer(manager).LoadStream(&iss));

  {  // Check key bindings of TextInput.
    commands::KeyEvent key_event;
    KeyParser::ParseKey("TextInput", &key_event);

    PrecompositionState::Commands fund_command;
    EXPECT_TRUE(manager.GetCommandPrecomposition(key_event, &fund_command));
    EXPECT_EQ(fund_command, PrecompositionState::INSERT_CHARACTER);

    CompositionState::Commands composition_command;
    EXPECT_TRUE(manager.GetCommandComposition(key_event, &composition_command));
    EXPECT_EQ(composition_command, CompositionState::INSERT_CHARACTER);

    ConversionState::Commands conv_command;
    EXPECT_TRUE(manager.GetCommandConversion(key_event, &conv_command));
    EXPECT_EQ(conv_command, ConversionState::INSERT_CHARACTER);
  }

  {  // Check key bindings of Shift.
    commands::KeyEvent key_event;
    KeyParser::ParseKey("Shift", &key_event);

    PrecompositionState::Commands fund_command;
    EXPECT_FALSE(manager.GetCommandPrecomposition(key_event, &fund_command));

    CompositionState::Commands composition_command;
    EXPECT_TRUE(manager.GetCommandComposition(key_event, &composition_command));
    EXPECT_EQ(composition_command, CompositionState::INSERT_CHARACTER);

    ConversionState::Commands conv_command;
    EXPECT_FALSE(manager.GetCommandConversion(key_event, &conv_command));
  }
}

TEST_F(KeyMapTest, LoadStreamWithErrors) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);

  std::vector<std::string> errors;
  std::unique_ptr<std::istream> is(
      ConfigFileStream::OpenReadText("system://atok.tsv"));
  EXPECT_TRUE(manager_peer.LoadStreamWithErrors(is.get(), &errors));
  EXPECT_TRUE(errors.empty());

  errors.clear();
  is = ConfigFileStream::OpenReadText("system://ms-ime.tsv");
  EXPECT_TRUE(manager_peer.LoadStreamWithErrors(is.get(), &errors));
  EXPECT_TRUE(errors.empty());

  errors.clear();
  is = ConfigFileStream::OpenReadText("system://kotoeri.tsv");
  EXPECT_TRUE(manager_peer.LoadStreamWithErrors(is.get(), &errors));
  EXPECT_TRUE(errors.empty());

  errors.clear();
  is = ConfigFileStream::OpenReadText("system://mobile.tsv");
  EXPECT_TRUE(manager_peer.LoadStreamWithErrors(is.get(), &errors));
  EXPECT_TRUE(errors.empty());
}

TEST_F(KeyMapTest, GetName) {
  KeyMapManager manager;
  {
    // Direct
    std::string name;
    EXPECT_TRUE(
        manager.GetNameFromCommandDirect(DirectInputState::IME_ON, &name));
    EXPECT_EQ(name, "IMEOn");
    EXPECT_TRUE(
        manager.GetNameFromCommandDirect(DirectInputState::RECONVERT, &name));
    EXPECT_EQ(name, "Reconvert");

    if (isCompositionModeXCommandSupported()) {
      EXPECT_TRUE(manager.GetNameFromCommandDirect(
          DirectInputState::COMPOSITION_MODE_HIRAGANA, &name));
      EXPECT_EQ(name, "CompositionModeHiragana");
      EXPECT_TRUE(manager.GetNameFromCommandDirect(
          DirectInputState::COMPOSITION_MODE_FULL_KATAKANA, &name));
      EXPECT_EQ(name, "CompositionModeFullKatakana");
      EXPECT_TRUE(manager.GetNameFromCommandDirect(
          DirectInputState::COMPOSITION_MODE_HALF_KATAKANA, &name));
      EXPECT_EQ(name, "CompositionModeHalfKatakana");
      EXPECT_TRUE(manager.GetNameFromCommandDirect(
          DirectInputState::COMPOSITION_MODE_FULL_ALPHANUMERIC, &name));
      EXPECT_EQ(name, "CompositionModeFullAlphanumeric");
      EXPECT_TRUE(manager.GetNameFromCommandDirect(
          DirectInputState::COMPOSITION_MODE_HALF_ALPHANUMERIC, &name));
      EXPECT_EQ(name, "CompositionModeHalfAlphanumeric");
    }
  }
  {
    // Precomposition
    std::string name;
    EXPECT_TRUE(manager.GetNameFromCommandPrecomposition(
        PrecompositionState::IME_OFF, &name));
    EXPECT_EQ(name, "IMEOff");
    EXPECT_TRUE(manager.GetNameFromCommandPrecomposition(
        PrecompositionState::IME_ON, &name));
    EXPECT_EQ(name, "IMEOn");
    EXPECT_TRUE(manager.GetNameFromCommandPrecomposition(
        PrecompositionState::INSERT_CHARACTER, &name));
    EXPECT_EQ(name, "InsertCharacter");
    EXPECT_TRUE(manager.GetNameFromCommandPrecomposition(
        PrecompositionState::RECONVERT, &name));
    EXPECT_EQ(name, "Reconvert");

    if (isCompositionModeXCommandSupported()) {
      EXPECT_TRUE(manager.GetNameFromCommandPrecomposition(
          PrecompositionState::COMPOSITION_MODE_HIRAGANA, &name));
      EXPECT_EQ(name, "CompositionModeHiragana");
      EXPECT_TRUE(manager.GetNameFromCommandPrecomposition(
          PrecompositionState::COMPOSITION_MODE_FULL_KATAKANA, &name));
      EXPECT_EQ(name, "CompositionModeFullKatakana");
      EXPECT_TRUE(manager.GetNameFromCommandPrecomposition(
          PrecompositionState::COMPOSITION_MODE_HALF_KATAKANA, &name));
      EXPECT_EQ(name, "CompositionModeHalfKatakana");
      EXPECT_TRUE(manager.GetNameFromCommandPrecomposition(
          PrecompositionState::COMPOSITION_MODE_FULL_ALPHANUMERIC, &name));
      EXPECT_EQ(name, "CompositionModeFullAlphanumeric");
      EXPECT_TRUE(manager.GetNameFromCommandPrecomposition(
          PrecompositionState::COMPOSITION_MODE_HALF_ALPHANUMERIC, &name));
      EXPECT_EQ(name, "CompositionModeHalfAlphanumeric");
      EXPECT_TRUE(manager.GetNameFromCommandPrecomposition(
          PrecompositionState::COMPOSITION_MODE_SWITCH_KANA_TYPE, &name));
      EXPECT_EQ(name, "CompositionModeSwitchKanaType");
    }
  }
  {
    // Composition
    std::string name;
    EXPECT_TRUE(manager.GetNameFromCommandComposition(CompositionState::IME_OFF,
                                                      &name));
    EXPECT_EQ(name, "IMEOff");
    EXPECT_TRUE(
        manager.GetNameFromCommandComposition(CompositionState::IME_ON, &name));
    EXPECT_EQ(name, "IMEOn");
    EXPECT_TRUE(manager.GetNameFromCommandComposition(
        CompositionState::INSERT_CHARACTER, &name));
    EXPECT_EQ(name, "InsertCharacter");

    if (isCompositionModeXCommandSupported()) {
      EXPECT_TRUE(manager.GetNameFromCommandComposition(
          CompositionState::COMPOSITION_MODE_HIRAGANA, &name));
      EXPECT_EQ(name, "CompositionModeHiragana");
      EXPECT_TRUE(manager.GetNameFromCommandComposition(
          CompositionState::COMPOSITION_MODE_FULL_KATAKANA, &name));
      EXPECT_EQ(name, "CompositionModeFullKatakana");
      EXPECT_TRUE(manager.GetNameFromCommandComposition(
          CompositionState::COMPOSITION_MODE_HALF_KATAKANA, &name));
      EXPECT_EQ(name, "CompositionModeHalfKatakana");
      EXPECT_TRUE(manager.GetNameFromCommandComposition(
          CompositionState::COMPOSITION_MODE_FULL_ALPHANUMERIC, &name));
      EXPECT_EQ(name, "CompositionModeFullAlphanumeric");
      EXPECT_TRUE(manager.GetNameFromCommandComposition(
          CompositionState::COMPOSITION_MODE_HALF_ALPHANUMERIC, &name));
      EXPECT_EQ(name, "CompositionModeHalfAlphanumeric");
    }
  }
  {
    // Conversion
    std::string name;
    EXPECT_TRUE(
        manager.GetNameFromCommandConversion(ConversionState::IME_OFF, &name));
    EXPECT_EQ(name, "IMEOff");
    EXPECT_TRUE(
        manager.GetNameFromCommandConversion(ConversionState::IME_ON, &name));
    EXPECT_EQ(name, "IMEOn");
    EXPECT_TRUE(manager.GetNameFromCommandConversion(
        ConversionState::INSERT_CHARACTER, &name));
    EXPECT_EQ(name, "InsertCharacter");

    if (isCompositionModeXCommandSupported()) {
      EXPECT_TRUE(manager.GetNameFromCommandConversion(
          ConversionState::COMPOSITION_MODE_HIRAGANA, &name));
      EXPECT_EQ(name, "CompositionModeHiragana");
      EXPECT_TRUE(manager.GetNameFromCommandConversion(
          ConversionState::COMPOSITION_MODE_FULL_KATAKANA, &name));
      EXPECT_EQ(name, "CompositionModeFullKatakana");
      EXPECT_TRUE(manager.GetNameFromCommandConversion(
          ConversionState::COMPOSITION_MODE_HALF_KATAKANA, &name));
      EXPECT_EQ(name, "CompositionModeHalfKatakana");
      EXPECT_TRUE(manager.GetNameFromCommandConversion(
          ConversionState::COMPOSITION_MODE_FULL_ALPHANUMERIC, &name));
      EXPECT_EQ(name, "CompositionModeFullAlphanumeric");
      EXPECT_TRUE(manager.GetNameFromCommandConversion(
          ConversionState::COMPOSITION_MODE_HALF_ALPHANUMERIC, &name));
      EXPECT_EQ(name, "CompositionModeHalfAlphanumeric");
    }
  }
}

TEST_F(KeyMapTest, DirectModeDoesNotSupportInsertSpace) {
  // InsertSpace, InsertAlternateSpace, InsertHalfSpace, and InsertFullSpace
  // are not supported in direct mode.
  KeyMapManager manager;
  absl::flat_hash_set<std::string> names;
  manager.AppendAvailableCommandNameDirect(names);

  // We cannot use EXPECT_EQ because of overload resolution here.
  EXPECT_FALSE(names.contains("InsertSpace"));
  EXPECT_FALSE(names.contains("InsertAlternateSpace"));
  EXPECT_FALSE(names.contains("InsertHalfSpace"));
  EXPECT_FALSE(names.contains("InsertFullSpace"));
}

TEST_F(KeyMapTest, DirectStateSupportsCompositionModeCommandStrings) {
  if (!isCompositionModeXCommandSupported()) {
    return;
  }

  KeyMapManager manager;
  absl::flat_hash_set<std::string> names;
  manager.AppendAvailableCommandNameDirect(names);

  // CompositionMode* command strings.
  EXPECT_TRUE(names.contains("CompositionModeHiragana"));
  EXPECT_TRUE(names.contains("CompositionModeHalfKatakana"));
  EXPECT_TRUE(names.contains("CompositionModeFullKatakana"));
  EXPECT_TRUE(names.contains("CompositionModeHalfAlphanumeric"));
  EXPECT_TRUE(names.contains("CompositionModeFullAlphanumeric"));

  // Legacy InputMode* command strings are not exposed.
  EXPECT_FALSE(names.contains("InputModeHiragana"));
  EXPECT_FALSE(names.contains("InputModeHalfKatakana"));
  EXPECT_FALSE(names.contains("InputModeFullKatakana"));
  EXPECT_FALSE(names.contains("InputModeHalfAlphanumeric"));
  EXPECT_FALSE(names.contains("InputModeFullAlphanumeric"));
}

TEST_F(KeyMapTest, PrecompositionStateSupportsCompositionModeCommandStrings) {
  if (!isCompositionModeXCommandSupported()) {
    return;
  }

  KeyMapManager manager;
  absl::flat_hash_set<std::string> names;
  manager.AppendAvailableCommandNamePrecomposition(names);

  // CompositionMode* command strings.
  EXPECT_TRUE(names.contains("CompositionModeHiragana"));
  EXPECT_TRUE(names.contains("CompositionModeHalfKatakana"));
  EXPECT_TRUE(names.contains("CompositionModeFullKatakana"));
  EXPECT_TRUE(names.contains("CompositionModeHalfAlphanumeric"));
  EXPECT_TRUE(names.contains("CompositionModeFullAlphanumeric"));
  EXPECT_TRUE(names.contains("CompositionModeSwitchKanaType"));

  // Legacy InputMode* command strings are not exposed.
  EXPECT_FALSE(names.contains("InputModeHiragana"));
  EXPECT_FALSE(names.contains("InputModeHalfKatakana"));
  EXPECT_FALSE(names.contains("InputModeFullKatakana"));
  EXPECT_FALSE(names.contains("InputModeHalfAlphanumeric"));
  EXPECT_FALSE(names.contains("InputModeFullAlphanumeric"));
  EXPECT_FALSE(names.contains("InputModeSwitchKanaType"));
}

TEST_F(KeyMapTest, CompositionStateSupportsCompositionModeCommandStrings) {
  if (!isCompositionModeXCommandSupported()) {
    return;
  }

  KeyMapManager manager;
  absl::flat_hash_set<std::string> names;
  manager.AppendAvailableCommandNameComposition(names);

  // CompositionMode* command strings.
  EXPECT_TRUE(names.contains("CompositionModeHiragana"));
  EXPECT_TRUE(names.contains("CompositionModeHalfKatakana"));
  EXPECT_TRUE(names.contains("CompositionModeFullKatakana"));
  EXPECT_TRUE(names.contains("CompositionModeHalfAlphanumeric"));
  EXPECT_TRUE(names.contains("CompositionModeFullAlphanumeric"));

  // Legacy InputMode* command strings are not exposed.
  EXPECT_FALSE(names.contains("InputModeHiragana"));
  EXPECT_FALSE(names.contains("InputModeHalfKatakana"));
  EXPECT_FALSE(names.contains("InputModeFullKatakana"));
  EXPECT_FALSE(names.contains("InputModeHalfAlphanumeric"));
  EXPECT_FALSE(names.contains("InputModeFullAlphanumeric"));
}

TEST_F(KeyMapTest, ConversionStateSupportsCompositionModeCommandStrings) {
  if (!isCompositionModeXCommandSupported()) {
    return;
  }

  KeyMapManager manager;
  absl::flat_hash_set<std::string> names;
  manager.AppendAvailableCommandNameConversion(names);

  // CompositionMode* command strings.
  EXPECT_TRUE(names.contains("CompositionModeHiragana"));
  EXPECT_TRUE(names.contains("CompositionModeHalfKatakana"));
  EXPECT_TRUE(names.contains("CompositionModeFullKatakana"));
  EXPECT_TRUE(names.contains("CompositionModeHalfAlphanumeric"));
  EXPECT_TRUE(names.contains("CompositionModeFullAlphanumeric"));

  // Legacy InputMode* command strings are not exposed.
  EXPECT_FALSE(names.contains("InputModeHiragana"));
  EXPECT_FALSE(names.contains("InputModeHalfKatakana"));
  EXPECT_FALSE(names.contains("InputModeFullKatakana"));
  EXPECT_FALSE(names.contains("InputModeHalfAlphanumeric"));
  EXPECT_FALSE(names.contains("InputModeFullAlphanumeric"));
}

TEST_F(KeyMapTest, ParseCompositionModeCommandStringsForDirectState) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);
  DirectInputState::Commands command;

  EXPECT_TRUE(
      manager_peer.ParseCommandDirect("CompositionModeHiragana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? DirectInputState::COMPOSITION_MODE_HIRAGANA
                : DirectInputState::NONE,
            command);

  EXPECT_TRUE(
      manager_peer.ParseCommandDirect("CompositionModeHalfKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? DirectInputState::COMPOSITION_MODE_HALF_KATAKANA
                : DirectInputState::NONE,
            command);

  EXPECT_TRUE(
      manager_peer.ParseCommandDirect("CompositionModeFullKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? DirectInputState::COMPOSITION_MODE_FULL_KATAKANA
                : DirectInputState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandDirect("CompositionModeHalfAlphanumeric",
                                              &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? DirectInputState::COMPOSITION_MODE_HALF_ALPHANUMERIC
                : DirectInputState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandDirect("CompositionModeFullAlphanumeric",
                                              &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? DirectInputState::COMPOSITION_MODE_FULL_ALPHANUMERIC
                : DirectInputState::NONE,
            command);
}

TEST_F(KeyMapTest, ParseCompositionModeLegacyCommandStringsForDirectState) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);
  DirectInputState::Commands command;

  EXPECT_TRUE(manager_peer.ParseCommandDirect("InputModeHiragana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? DirectInputState::COMPOSITION_MODE_HIRAGANA
                : DirectInputState::NONE,
            command);

  EXPECT_TRUE(
      manager_peer.ParseCommandDirect("InputModeHalfKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? DirectInputState::COMPOSITION_MODE_HALF_KATAKANA
                : DirectInputState::NONE,
            command);

  EXPECT_TRUE(
      manager_peer.ParseCommandDirect("InputModeFullKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? DirectInputState::COMPOSITION_MODE_FULL_KATAKANA
                : DirectInputState::NONE,
            command);

  EXPECT_TRUE(
      manager_peer.ParseCommandDirect("InputModeHalfAlphanumeric", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? DirectInputState::COMPOSITION_MODE_HALF_ALPHANUMERIC
                : DirectInputState::NONE,
            command);

  EXPECT_TRUE(
      manager_peer.ParseCommandDirect("InputModeFullAlphanumeric", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? DirectInputState::COMPOSITION_MODE_FULL_ALPHANUMERIC
                : DirectInputState::NONE,
            command);
}

TEST_F(KeyMapTest, ParseCompositionModeCommandStringsForPrecompositionState) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);
  PrecompositionState::Commands command;

  EXPECT_TRUE(manager_peer.ParseCommandPrecomposition("CompositionModeHiragana",
                                                      &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_HIRAGANA
                : PrecompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandPrecomposition(
      "CompositionModeHalfKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_HALF_KATAKANA
                : PrecompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandPrecomposition(
      "CompositionModeFullKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_FULL_KATAKANA
                : PrecompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandPrecomposition(
      "CompositionModeHalfAlphanumeric", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_HALF_ALPHANUMERIC
                : PrecompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandPrecomposition(
      "CompositionModeFullAlphanumeric", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_FULL_ALPHANUMERIC
                : PrecompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandPrecomposition(
      "CompositionModeSwitchKanaType", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_SWITCH_KANA_TYPE
                : PrecompositionState::NONE,
            command);
}

TEST_F(KeyMapTest,
       ParseCompositionModeLegacyCommandStringsForPrecompositionState) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);
  PrecompositionState::Commands command;

  EXPECT_TRUE(
      manager_peer.ParseCommandPrecomposition("InputModeHiragana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_HIRAGANA
                : PrecompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandPrecomposition("InputModeHalfKatakana",
                                                      &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_HALF_KATAKANA
                : PrecompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandPrecomposition("InputModeFullKatakana",
                                                      &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_FULL_KATAKANA
                : PrecompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandPrecomposition(
      "InputModeHalfAlphanumeric", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_HALF_ALPHANUMERIC
                : PrecompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandPrecomposition(
      "InputModeFullAlphanumeric", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_FULL_ALPHANUMERIC
                : PrecompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandPrecomposition("InputModeSwitchKanaType",
                                                      &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? PrecompositionState::COMPOSITION_MODE_SWITCH_KANA_TYPE
                : PrecompositionState::NONE,
            command);
}

TEST_F(KeyMapTest, ParseCompositionModeCommandStringsForCompositionState) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);
  CompositionState::Commands command;

  EXPECT_TRUE(manager_peer.ParseCommandComposition("CompositionModeHiragana",
                                                   &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? CompositionState::COMPOSITION_MODE_HIRAGANA
                : CompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandComposition(
      "CompositionModeHalfKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? CompositionState::COMPOSITION_MODE_HALF_KATAKANA
                : CompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandComposition(
      "CompositionModeFullKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? CompositionState::COMPOSITION_MODE_FULL_KATAKANA
                : CompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandComposition(
      "CompositionModeHalfAlphanumeric", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? CompositionState::COMPOSITION_MODE_HALF_ALPHANUMERIC
                : CompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandComposition(
      "CompositionModeFullAlphanumeric", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? CompositionState::COMPOSITION_MODE_FULL_ALPHANUMERIC
                : CompositionState::NONE,
            command);
}

TEST_F(KeyMapTest,
       ParseCompositionModeLegacyCommandStringsForCompositionState) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);
  CompositionState::Commands command;

  EXPECT_TRUE(
      manager_peer.ParseCommandComposition("InputModeHiragana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? CompositionState::COMPOSITION_MODE_HIRAGANA
                : CompositionState::NONE,
            command);

  EXPECT_TRUE(
      manager_peer.ParseCommandComposition("InputModeHalfKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? CompositionState::COMPOSITION_MODE_HALF_KATAKANA
                : CompositionState::NONE,
            command);

  EXPECT_TRUE(
      manager_peer.ParseCommandComposition("InputModeFullKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? CompositionState::COMPOSITION_MODE_FULL_KATAKANA
                : CompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandComposition("InputModeHalfAlphanumeric",
                                                   &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? CompositionState::COMPOSITION_MODE_HALF_ALPHANUMERIC
                : CompositionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandComposition("InputModeFullAlphanumeric",
                                                   &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? CompositionState::COMPOSITION_MODE_FULL_ALPHANUMERIC
                : CompositionState::NONE,
            command);
}

TEST_F(KeyMapTest, ParseCompositionModeCommandStringsForConversionState) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);
  ConversionState::Commands command;

  EXPECT_TRUE(
      manager_peer.ParseCommandConversion("CompositionModeHiragana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? ConversionState::COMPOSITION_MODE_HIRAGANA
                : ConversionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandConversion("CompositionModeHalfKatakana",
                                                  &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? ConversionState::COMPOSITION_MODE_HALF_KATAKANA
                : ConversionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandConversion("CompositionModeFullKatakana",
                                                  &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? ConversionState::COMPOSITION_MODE_FULL_KATAKANA
                : ConversionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandConversion(
      "CompositionModeHalfAlphanumeric", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? ConversionState::COMPOSITION_MODE_HALF_ALPHANUMERIC
                : ConversionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandConversion(
      "CompositionModeFullAlphanumeric", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? ConversionState::COMPOSITION_MODE_FULL_ALPHANUMERIC
                : ConversionState::NONE,
            command);
}

TEST_F(KeyMapTest, ParseCompositionModeLegacyCommandStringsForConversionState) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);
  ConversionState::Commands command;

  EXPECT_TRUE(
      manager_peer.ParseCommandConversion("InputModeHiragana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? ConversionState::COMPOSITION_MODE_HIRAGANA
                : ConversionState::NONE,
            command);

  EXPECT_TRUE(
      manager_peer.ParseCommandConversion("InputModeHalfKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? ConversionState::COMPOSITION_MODE_HALF_KATAKANA
                : ConversionState::NONE,
            command);

  EXPECT_TRUE(
      manager_peer.ParseCommandConversion("InputModeFullKatakana", &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? ConversionState::COMPOSITION_MODE_FULL_KATAKANA
                : ConversionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandConversion("InputModeHalfAlphanumeric",
                                                  &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? ConversionState::COMPOSITION_MODE_HALF_ALPHANUMERIC
                : ConversionState::NONE,
            command);

  EXPECT_TRUE(manager_peer.ParseCommandConversion("InputModeFullAlphanumeric",
                                                  &command));
  EXPECT_EQ(isCompositionModeXCommandSupported()
                ? ConversionState::COMPOSITION_MODE_FULL_ALPHANUMERIC
                : ConversionState::NONE,
            command);
}

TEST_F(KeyMapTest, ConversionDownBindings) {
  commands::KeyEvent key_event;
  ASSERT_TRUE(KeyParser::ParseKey("Down", &key_event));

  ConversionState::Commands command;

  {  // MSIME
    KeyMapManager manager(GetDefaultConfig(config::Config::MSIME));
    EXPECT_TRUE(manager.GetCommandConversion(key_event, &command));
    EXPECT_EQ(command, ConversionState::PREDICT_AND_CONVERT);
  }

  {  // Kotoeri
    KeyMapManager manager(GetDefaultConfig(config::Config::KOTOERI));
    EXPECT_TRUE(manager.GetCommandConversion(key_event, &command));
    EXPECT_EQ(command, ConversionState::PREDICT_AND_CONVERT);
  }

  {  // ATOK keeps its native Down behavior.
    KeyMapManager manager(GetDefaultConfig(config::Config::ATOK));
    EXPECT_TRUE(manager.GetCommandConversion(key_event, &command));
    EXPECT_EQ(command, ConversionState::COMMIT_SEGMENT);
  }
}

TEST_F(KeyMapTest, ShiftTabToConvertPrev) {
  // http://b/2973471
  // Shift+TAB does not work on a suggestion window

  commands::KeyEvent key_event;
  ConversionState::Commands conv_command;

  {  // MSIME
    KeyMapManager manager(GetDefaultConfig(config::Config::MSIME));

    KeyParser::ParseKey("Shift Tab", &key_event);
    EXPECT_TRUE(manager.GetCommandConversion(key_event, &conv_command));
    EXPECT_EQ(conv_command, ConversionState::CONVERT_PREV);
  }

  {  // Kotoeri
    KeyMapManager manager(GetDefaultConfig(config::Config::KOTOERI));
    KeyParser::ParseKey("Shift Tab", &key_event);
    EXPECT_TRUE(manager.GetCommandConversion(key_event, &conv_command));
    EXPECT_EQ(conv_command, ConversionState::CONVERT_PREV);
  }

  {  // ATOK
    KeyMapManager manager(GetDefaultConfig(config::Config::ATOK));
    KeyParser::ParseKey("Shift Tab", &key_event);
    EXPECT_TRUE(manager.GetCommandConversion(key_event, &conv_command));
    EXPECT_EQ(conv_command, ConversionState::CONVERT_PREV);
  }
}

TEST_F(KeyMapTest, LaunchToolTest) {
  commands::KeyEvent key_event;
  PrecompositionState::Commands conv_command;

  {  // ATOK
    KeyMapManager manager(GetDefaultConfig(config::Config::ATOK));

    KeyParser::ParseKey("Ctrl F7", &key_event);
    EXPECT_TRUE(manager.GetCommandPrecomposition(key_event, &conv_command));
    EXPECT_EQ(conv_command, PrecompositionState::LAUNCH_WORD_REGISTER_DIALOG);

    KeyParser::ParseKey("Ctrl F12", &key_event);
    EXPECT_TRUE(manager.GetCommandPrecomposition(key_event, &conv_command));
    EXPECT_EQ(conv_command, PrecompositionState::LAUNCH_CONFIG_DIALOG);
  }

  // http://b/3432829
  // MS-IME does not have the key-binding "Ctrl F7" in precomposition mode.
  {
    KeyMapManager manager(GetDefaultConfig(config::Config::MSIME));

    KeyParser::ParseKey("Ctrl F7", &key_event);
    EXPECT_FALSE(manager.GetCommandPrecomposition(key_event, &conv_command));
  }
}

TEST_F(KeyMapTest, Undo) {
  PrecompositionState::Commands command;
  commands::KeyEvent key_event;

  {  // ATOK
    KeyMapManager manager(GetDefaultConfig(config::Config::ATOK));

    KeyParser::ParseKey("Ctrl Backspace", &key_event);
    EXPECT_TRUE(manager.GetCommandPrecomposition(key_event, &command));
    EXPECT_EQ(command, PrecompositionState::UNDO);
  }
  {  // MSIME
    KeyMapManager manager(GetDefaultConfig(config::Config::MSIME));

    KeyParser::ParseKey("Ctrl Backspace", &key_event);
    EXPECT_TRUE(manager.GetCommandPrecomposition(key_event, &command));
    EXPECT_EQ(command, PrecompositionState::UNDO);
  }
  {  // KOTOERI
    KeyMapManager manager(GetDefaultConfig(config::Config::KOTOERI));

    KeyParser::ParseKey("Ctrl Backspace", &key_event);
    EXPECT_TRUE(manager.GetCommandPrecomposition(key_event, &command));
    EXPECT_EQ(command, PrecompositionState::UNDO);
  }
}

TEST_F(KeyMapTest, Reconvert) {
  DirectInputState::Commands direct_command;
  PrecompositionState::Commands precomposition_command;
  commands::KeyEvent key_event;

  {  // ATOK
    KeyMapManager manager(GetDefaultConfig(config::Config::ATOK));

    KeyParser::ParseKey("Shift Henkan", &key_event);
    EXPECT_TRUE(manager.GetCommandDirect(key_event, &direct_command));
    EXPECT_EQ(direct_command, DirectInputState::RECONVERT);
    EXPECT_TRUE(
        manager.GetCommandPrecomposition(key_event, &precomposition_command));
    EXPECT_EQ(precomposition_command, PrecompositionState::RECONVERT);
  }
  {  // MSIME
    KeyMapManager manager(GetDefaultConfig(config::Config::MSIME));

    KeyParser::ParseKey("Henkan", &key_event);
    EXPECT_TRUE(manager.GetCommandDirect(key_event, &direct_command));
    EXPECT_EQ(direct_command, DirectInputState::RECONVERT);
    EXPECT_TRUE(
        manager.GetCommandPrecomposition(key_event, &precomposition_command));
    EXPECT_EQ(precomposition_command, PrecompositionState::RECONVERT);
  }
  {  // KOTOERI
    KeyMapManager manager(GetDefaultConfig(config::Config::KOTOERI));

    KeyParser::ParseKey("Ctrl Shift r", &key_event);
    EXPECT_TRUE(manager.GetCommandDirect(key_event, &direct_command));
    EXPECT_EQ(direct_command, DirectInputState::RECONVERT);
    EXPECT_TRUE(
        manager.GetCommandPrecomposition(key_event, &precomposition_command));
    EXPECT_EQ(precomposition_command, PrecompositionState::RECONVERT);
  }
}

TEST_F(KeyMapTest, Initialize) {
  commands::KeyEvent key_event;
  ConversionState::Commands conv_command;

  {  // ATOK
    KeyMapManager manager(GetDefaultConfig(config::Config::ATOK));
    KeyParser::ParseKey("Right", &key_event);
    EXPECT_TRUE(manager.GetCommandConversion(key_event, &conv_command));
    EXPECT_EQ(conv_command, ConversionState::SEGMENT_WIDTH_EXPAND);
  }
  {  // MSIME
    KeyMapManager manager(GetDefaultConfig(config::Config::MSIME));
    KeyParser::ParseKey("Right", &key_event);
    EXPECT_TRUE(manager.GetCommandConversion(key_event, &conv_command));
    EXPECT_EQ(conv_command, ConversionState::SEGMENT_FOCUS_RIGHT);
  }
}

TEST_F(KeyMapTest, CustomKeymapDoesNotSynthesizeMissingConversionBinding) {
  config::Config config;
  config.set_session_keymap(config::Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Prediction\tCtrl Delete\tDeleteSelectedCandidate\n");

  KeyMapManager manager(config);
  commands::KeyEvent key_event;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Delete", &key_event));

  ConversionState::Commands command;
  ASSERT_TRUE(manager.GetCommandPrediction(key_event, &command));
  EXPECT_EQ(command, ConversionState::DELETE_SELECTED_CANDIDATE);
  EXPECT_FALSE(manager.GetCommandConversion(key_event, &command));
}

#if defined(__linux__) && !defined(__ANDROID__) && !defined(GOOGLE_JAPANESE_INPUT_BUILD)
TEST_F(KeyMapTest, InspectingCustomKeymapLeavesNoDiskCopy) {
  ASSERT_EQ(ConfigFileStream::OpenReadText("user://keymap.tsv"), nullptr);
  config::Config config;
  config.set_session_keymap(config::Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\nPrecomposition\tF5\tReconvert\n");
  KeyMapManager manager(config);
  auto preview = manager.InspectPrecompositionBindings(false);
  EXPECT_EQ(preview.singles[PrecompositionState::RECONVERT],
            std::vector<std::string>{"F5"});
  EXPECT_EQ(ConfigFileStream::OpenReadText("user://keymap.tsv"), nullptr);
}
#endif

TEST_F(KeyMapTest, PreviewUsesEffectiveRulesAndInspectsEntireMacro) {
  using P = PrecompositionState;
  config::Config config;
  config.set_session_keymap(config::Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Precomposition\tSpace\tInsertSpace|Delay(700)|Reconvert\n"
      "Precomposition\tF5\tReconvert|InsertFullSpace\n"
      "Precomposition\tF5\tInsertFullSpace\n"
      "Precomposition\tF6\tInsertHalfSpace\n"
      "Precomposition\tF7\tInsertHalfSpace|Delay(100)|IMEOn\n"
      "Precomposition\tF8\tReconvertSelectionOrInsertSpace|InsertSpace\n"
      "ZeroQuerySuggestion\tF5\tIMEOff\n"
      "ZeroQuerySuggestion\tSpace\tInsertAlternateSpace\n"
      "ZeroQuerySuggestion\tF9\tReconvert|Delay(500)|InsertSpace\n");
  KeyMapManager manager(config);
  auto before = manager.InspectPrecompositionBindings(false);
  EXPECT_TRUE(before.singles[P::INSERT_SPACE].empty());
  EXPECT_EQ(before.singles[P::INSERT_FULL_SPACE], std::vector<std::string>{"F5"});
  EXPECT_EQ(before.singles[P::INSERT_HALF_SPACE], std::vector<std::string>{"F6"});
  EXPECT_EQ(before.reconversion_macros,
            (std::vector<std::string>{"F8", "Space"}));
  auto showing = manager.InspectPrecompositionBindings(true);
  EXPECT_TRUE(showing.singles[P::INSERT_FULL_SPACE].empty());
  EXPECT_EQ(showing.singles[P::INSERT_HALF_SPACE], std::vector<std::string>{"F6"});
  EXPECT_EQ(showing.singles[P::INSERT_ALTERNATE_SPACE],
            std::vector<std::string>{"Space"});
  EXPECT_EQ(showing.reconversion_macros, (std::vector<std::string>{"F8", "F9"}));
  commands::KeyEvent key;
  ASSERT_TRUE(KeyParser::ParseKey("Space", &key));
  CommandSequence seq;
  ASSERT_TRUE(manager.GetCommandSequencePrecomposition(key, &seq));
  EXPECT_TRUE(ContainsReconversion(seq));
  ASSERT_TRUE(manager.GetCommandSequenceZeroQuerySuggestion(key, &seq));
  EXPECT_FALSE(ContainsReconversion(seq));
  EXPECT_EQ(seq, CommandSequence{"InsertAlternateSpace"});
}

TEST_F(KeyMapTest, SeparateSpacesExcludeMacrosOtherStatesAndReplacedRules) {
  config::Config config;
  config.set_session_keymap(config::Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Precomposition\tSpace\tInsertSpace\n"
      "Precomposition\tSpace\tReconvertSelectionOrInsertSpace\n"
      "Precomposition\tCtrl Space\tInsertSpace|Delay(700)|IMEOn\n"
      "Precomposition\tShift Space\tInsertAlternateSpace\n"
      "Precomposition\tCtrl Shift r\tReconvert\n"
      "Precomposition\tF5\tReconvert\n"
      "DirectInput\tF6\tReconvert\n");
  KeyMapManager manager(config);
  using P = PrecompositionState;
  auto preview = manager.InspectPrecompositionBindings(false);
  EXPECT_TRUE(preview.singles[P::INSERT_SPACE].empty());
  EXPECT_EQ(preview.singles[P::INSERT_ALTERNATE_SPACE],
            std::vector<std::string>{"Shift Space"});
  EXPECT_EQ(preview.singles[P::RECONVERT],
            (std::vector<std::string>{"F5", "Ctrl Shift r"}));
  EXPECT_EQ(preview.singles[P::RECONVERT_SELECTION_OR_INSERT_SPACE],
            std::vector<std::string>{"Space"});
}

TEST_F(KeyMapTest,
       CustomKeymapPreservesStoredAlternateBinding) {
  config::Config config;
  config.set_session_keymap(config::Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Prediction\tCtrl Delete\tDeleteSelectedCandidate\n"
      "Conversion\tAlt Delete\tDeleteSelectedCandidate\n");

  KeyMapManager manager(config);

  commands::KeyEvent alt_delete;
  ASSERT_TRUE(KeyParser::ParseKey("Alt Delete", &alt_delete));
  ConversionState::Commands command;
  ASSERT_TRUE(manager.GetCommandConversion(alt_delete, &command));
  EXPECT_EQ(command, ConversionState::DELETE_SELECTED_CANDIDATE);

  const std::vector<std::string> conversion_bindings =
      manager.GetKeyBindingsForConversionCommand(
          ConversionState::DELETE_SELECTED_CANDIDATE);
  ASSERT_EQ(conversion_bindings.size(), 1);
  EXPECT_EQ(conversion_bindings.front(), "Alt Delete");

  commands::KeyEvent ctrl_delete;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Delete", &ctrl_delete));
  EXPECT_FALSE(manager.GetCommandConversion(ctrl_delete, &command));
}

TEST_F(KeyMapTest,
       CustomKeymapPreservesExplicitConversionCtrlDeleteBinding) {
  config::Config config;
  config.set_session_keymap(config::Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Prediction\tCtrl Delete\tDeleteSelectedCandidate\n"
      "Conversion\tCtrl Delete\tCancel\n");

  KeyMapManager manager(config);
  commands::KeyEvent key_event;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Delete", &key_event));

  ConversionState::Commands command;
  ASSERT_TRUE(manager.GetCommandConversion(key_event, &command));
  EXPECT_EQ(command, ConversionState::CANCEL);
}

TEST_F(KeyMapTest,
       CustomKeymapWithoutLegacyPredictionCtrlDeleteIsNotModified) {
  config::Config config;
  config.set_session_keymap(config::Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Composition\tCtrl g\tDelete\n");

  KeyMapManager manager(config);
  commands::KeyEvent key_event;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Delete", &key_event));

  ConversionState::Commands command;
  EXPECT_FALSE(manager.GetCommandConversion(key_event, &command));
}

TEST_F(KeyMapTest, CtrlDeleteIsAvailableDuringPredictionAndConversion) {
  commands::KeyEvent key_event;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Delete", &key_event));

  for (const auto keymap :
       {config::Config::ATOK, config::Config::MSIME, config::Config::KOTOERI,
        config::Config::CHROMEOS, config::Config::MOBILE}) {
    KeyMapManager manager(GetDefaultConfig(keymap));
    ConversionState::Commands command;

    EXPECT_TRUE(manager.GetCommandPrediction(key_event, &command));
    EXPECT_EQ(command, ConversionState::DELETE_SELECTED_CANDIDATE);

    EXPECT_TRUE(manager.GetCommandConversion(key_event, &command));
    EXPECT_EQ(command, ConversionState::DELETE_SELECTED_CANDIDATE);

    const std::vector<std::string> prediction_bindings =
        manager.GetKeyBindingsForPredictionCommand(
            ConversionState::DELETE_SELECTED_CANDIDATE);
    EXPECT_NE(std::find(prediction_bindings.begin(), prediction_bindings.end(),
                        "Ctrl Delete"),
              prediction_bindings.end());

    const std::vector<std::string> conversion_bindings =
        manager.GetKeyBindingsForConversionCommand(
            ConversionState::DELETE_SELECTED_CANDIDATE);
    EXPECT_NE(std::find(conversion_bindings.begin(), conversion_bindings.end(),
                        "Ctrl Delete"),
              conversion_bindings.end());
  }
}

TEST_F(KeyMapTest, AddCommand) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);
  commands::KeyEvent key_event;
  constexpr char kKeyEvent[] = "Ctrl Shift Insert";

  KeyParser::ParseKey(kKeyEvent, &key_event);

  {  // Add command
    CompositionState::Commands command;
    EXPECT_FALSE(manager.GetCommandComposition(key_event, &command));

    EXPECT_TRUE(manager_peer.AddCommand("Composition", kKeyEvent, "Cancel"));

    EXPECT_TRUE(manager.GetCommandComposition(key_event, &command));
    EXPECT_EQ(command, CompositionState::CANCEL);
  }

  {  // Error detections
    EXPECT_FALSE(manager_peer.AddCommand("void", kKeyEvent, "Cancel"));
    EXPECT_FALSE(manager_peer.AddCommand("Composition", kKeyEvent, "Unknown"));
    EXPECT_FALSE(manager_peer.AddCommand("Composition", "INVALID", "Cancel"));
  }
}

TEST_F(KeyMapTest, ExplicitAltSideOverridesGenericWithoutReplacingIt) {
  KeyMap<PrecompositionState> keymap;
  commands::KeyEvent key;
  ASSERT_TRUE(KeyParser::ParseKey("Alt F6", &key));
  ASSERT_TRUE(keymap.AddRule(key, PrecompositionState::IME_ON));
  ASSERT_TRUE(KeyParser::ParseKey("RightAlt F6", &key));
  ASSERT_TRUE(keymap.AddRule(key, PrecompositionState::IME_OFF));
  PrecompositionState::Commands command;
  ASSERT_TRUE(keymap.GetCommand(key, &command));
  EXPECT_EQ(command, PrecompositionState::IME_OFF);
  ASSERT_TRUE(KeyParser::ParseKey("LeftAlt F6", &key));
  ASSERT_TRUE(keymap.GetCommand(key, &command));
  EXPECT_EQ(command, PrecompositionState::IME_ON);
  ASSERT_TRUE(KeyParser::ParseKey("F6", &key));
  EXPECT_FALSE(keymap.GetCommand(key, &command));
}

TEST_F(KeyMapTest, ModifierSidesCanBeGenericizedIndependently) {
  KeyMap<PrecompositionState> keymap;

  commands::KeyEvent binding;
  ASSERT_TRUE(KeyParser::ParseKey("LeftCtrl Shift", &binding));
  ASSERT_TRUE(keymap.AddRule(binding, PrecompositionState::IME_OFF));

  PrecompositionState::Commands command;

  commands::KeyEvent left_left;
  ASSERT_TRUE(KeyParser::ParseKey("LeftCtrl LeftShift", &left_left));
  EXPECT_TRUE(keymap.GetCommand(left_left, &command));
  EXPECT_EQ(command, PrecompositionState::IME_OFF);

  commands::KeyEvent left_right;
  ASSERT_TRUE(KeyParser::ParseKey("LeftCtrl RightShift", &left_right));
  EXPECT_TRUE(keymap.GetCommand(left_right, &command));
  EXPECT_EQ(command, PrecompositionState::IME_OFF);

  commands::KeyEvent right_left;
  ASSERT_TRUE(KeyParser::ParseKey("RightCtrl LeftShift", &right_left));
  EXPECT_FALSE(keymap.GetCommand(right_left, &command));
}

TEST_F(KeyMapTest, GenericModifierOnlyBindingMatchesEitherSide) {
  KeyMap<PrecompositionState> keymap;

  commands::KeyEvent binding;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl", &binding));
  ASSERT_TRUE(keymap.AddRule(binding, PrecompositionState::IME_OFF));

  PrecompositionState::Commands command;

  commands::KeyEvent left_ctrl;
  ASSERT_TRUE(KeyParser::ParseKey("LeftCtrl", &left_ctrl));
  EXPECT_TRUE(keymap.GetCommand(left_ctrl, &command));
  EXPECT_EQ(command, PrecompositionState::IME_OFF);

  commands::KeyEvent right_ctrl;
  ASSERT_TRUE(KeyParser::ParseKey("RightCtrl", &right_ctrl));
  EXPECT_TRUE(keymap.GetCommand(right_ctrl, &command));
  EXPECT_EQ(command, PrecompositionState::IME_OFF);
}

TEST_F(KeyMapTest, MacCommandOnlyMatchesExplicitMarkedBindings) {
  KeyMapManager manager;
  KeyMapManagerTestPeer peer(manager);
  peer.Reset();
  EXPECT_FALSE(peer.AddCommand("Composition", "Command", "DisplayAsFullKatakana"));
  EXPECT_FALSE(peer.AddCommand("Composition", "Command k", "InsertCharacter"));
  EXPECT_FALSE(peer.AddCommand("Precomposition", "Command k", "IMEOff"));
  EXPECT_TRUE(manager.mac_command_bindings().empty());
  ASSERT_TRUE(peer.AddCommand("Composition", "LeftCommand k", "DisplayAsFullKatakana"));
  ASSERT_TRUE(peer.AddCommand("Composition", "RightCommand k", "DisplayAsHiragana"));
  ASSERT_TRUE(peer.AddCommand("Conversion", "Command k", "DisplayAsFullKatakana"));
  EXPECT_EQ(manager.mac_command_bindings().size(), 3);
  commands::KeyEvent key;
  CommandSequence seq;
  ASSERT_TRUE(KeyParser::ParseKey("LeftCommand k", &key));
  ASSERT_TRUE(manager.GetCommandSequenceComposition(key, &seq));
  EXPECT_EQ(seq, CommandSequence{"DisplayAsFullKatakana"});
  ASSERT_TRUE(KeyParser::ParseKey("RightCommand k", &key));
  ASSERT_TRUE(manager.GetCommandSequenceComposition(key, &seq));
  EXPECT_EQ(seq, CommandSequence{"DisplayAsHiragana"});
  ASSERT_TRUE(manager.GetCommandSequenceConversion(key, &seq));
  EXPECT_EQ(seq, CommandSequence{"DisplayAsFullKatakana"});
  ASSERT_TRUE(KeyParser::ParseKey("Command k", &key));
  EXPECT_FALSE(manager.GetCommandSequenceComposition(key, &seq));
  peer.Reset();
  EXPECT_TRUE(manager.mac_command_bindings().empty());
}

TEST_F(KeyMapTest, ExplicitGenericCompositionShiftOverridesFallback) {
  config::Config config;
  config.set_session_keymap(config::Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Composition\tShift\tIMEOff\n");
  KeyMapManager manager(config);

  commands::KeyEvent shift;
  ASSERT_TRUE(KeyParser::ParseKey("Shift", &shift));
  CompositionState::Commands command = CompositionState::NONE;
  ASSERT_TRUE(manager.GetCommandComposition(shift, &command));
  EXPECT_EQ(command, CompositionState::IME_OFF);

  commands::KeyEvent left_shift;
  ASSERT_TRUE(KeyParser::ParseKey("LeftShift", &left_shift));
  ASSERT_TRUE(manager.GetCommandComposition(left_shift, &command));
  EXPECT_EQ(command, CompositionState::IME_OFF);
}

TEST_F(KeyMapTest, CompositionShiftFallbackStillAppliesWhenNotConfigured) {
  config::Config config;
  config.set_session_keymap(config::Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Precomposition\tCtrl y\tIMEOff\n");
  KeyMapManager manager(config);

  commands::KeyEvent shift;
  ASSERT_TRUE(KeyParser::ParseKey("Shift", &shift));
  CompositionState::Commands command = CompositionState::NONE;
  ASSERT_TRUE(manager.GetCommandComposition(shift, &command));
  EXPECT_EQ(command, CompositionState::INSERT_CHARACTER);
}

TEST_F(KeyMapTest, SpecificCompositionShiftKeepsGenericFallback) {
  config::Config config;
  config.set_session_keymap(config::Config::CUSTOM);
  config.set_custom_keymap_table(
      "status\tkey\tcommand\n"
      "Composition\tLeftShift\tIMEOff\n");
  KeyMapManager manager(config);

  commands::KeyEvent left_shift;
  ASSERT_TRUE(KeyParser::ParseKey("LeftShift", &left_shift));
  CompositionState::Commands command = CompositionState::NONE;
  ASSERT_TRUE(manager.GetCommandComposition(left_shift, &command));
  EXPECT_EQ(command, CompositionState::IME_OFF);

  commands::KeyEvent right_shift;
  ASSERT_TRUE(KeyParser::ParseKey("RightShift", &right_shift));
  ASSERT_TRUE(manager.GetCommandComposition(right_shift, &command));
  EXPECT_EQ(command, CompositionState::INSERT_CHARACTER);
}

TEST_F(KeyMapTest, CapsGenericBindingPrecedesPlainSideSpecific) {
  KeyMap<PrecompositionState> keymap;
  commands::KeyEvent binding;
  ASSERT_TRUE(KeyParser::ParseKey("LeftCtrl Delete", &binding));
  ASSERT_TRUE(keymap.AddRule(binding, PrecompositionState::IME_ON));
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl Delete", &binding));
  ASSERT_TRUE(keymap.AddRule(binding, PrecompositionState::INSERT_SPACE));
  ASSERT_TRUE(KeyParser::ParseKey("Caps Ctrl Delete", &binding));
  ASSERT_TRUE(keymap.AddRule(binding, PrecompositionState::IME_OFF));

  commands::KeyEvent pressed;
  ASSERT_TRUE(KeyParser::ParseKey("Caps LeftCtrl Delete", &pressed));
  PrecompositionState::Commands command = PrecompositionState::NONE;
  ASSERT_TRUE(keymap.GetCommand(pressed, &command));
  EXPECT_EQ(command, PrecompositionState::IME_OFF);

  ASSERT_TRUE(KeyParser::ParseKey("Caps RightCtrl Delete", &pressed));
  ASSERT_TRUE(keymap.GetCommand(pressed, &command));
  EXPECT_EQ(command, PrecompositionState::IME_OFF);

  ASSERT_TRUE(KeyParser::ParseKey("Caps LeftCtrl Delete", &binding));
  ASSERT_TRUE(keymap.AddRule(binding, PrecompositionState::REVERT));
  ASSERT_TRUE(keymap.GetCommand(pressed, &command));
  EXPECT_EQ(command, PrecompositionState::IME_OFF);
  ASSERT_TRUE(KeyParser::ParseKey("Caps LeftCtrl Delete", &pressed));
  ASSERT_TRUE(keymap.GetCommand(pressed, &command));
  EXPECT_EQ(command, PrecompositionState::REVERT);

  ASSERT_TRUE(KeyParser::ParseKey("LeftCtrl Delete", &pressed));
  ASSERT_TRUE(keymap.GetCommand(pressed, &command));
  EXPECT_EQ(command, PrecompositionState::IME_ON);
}

TEST_F(KeyMapTest, CapsGenericSequencePrecedesPlainSideSpecificSequence) {
  KeyMap<PrecompositionState> keymap;
  commands::KeyEvent binding;
  ASSERT_TRUE(KeyParser::ParseKey("LeftCtrl Delete", &binding));
  ASSERT_TRUE(keymap.AddRule(binding, PrecompositionState::IME_ON,
                             CommandSequence{"IMEOn"}));
  ASSERT_TRUE(KeyParser::ParseKey("Caps Ctrl Delete", &binding));
  ASSERT_TRUE(keymap.AddRule(binding, PrecompositionState::IME_OFF,
                             CommandSequence{"IMEOff"}));

  commands::KeyEvent pressed;
  ASSERT_TRUE(KeyParser::ParseKey("Caps LeftCtrl Delete", &pressed));
  CommandSequence actual;
  ASSERT_TRUE(keymap.GetCommandSequence(pressed, &actual));
  ASSERT_EQ(actual.size(), 1);
  EXPECT_EQ(actual[0], "IMEOff");
}

TEST_F(KeyMapTest, CapsCaseFlipFallbackRemainsAvailable) {
  KeyMap<PrecompositionState> keymap;
  commands::KeyEvent binding;
  ASSERT_TRUE(KeyParser::ParseKey("Ctrl A", &binding));
  ASSERT_TRUE(keymap.AddRule(binding, PrecompositionState::IME_ON));

  commands::KeyEvent pressed;
  ASSERT_TRUE(KeyParser::ParseKey("Caps LeftCtrl a", &pressed));
  PrecompositionState::Commands command = PrecompositionState::NONE;
  ASSERT_TRUE(keymap.GetCommand(pressed, &command));
  EXPECT_EQ(command, PrecompositionState::IME_ON);

  ASSERT_TRUE(KeyParser::ParseKey("Caps Ctrl a", &binding));
  ASSERT_TRUE(keymap.AddRule(binding, PrecompositionState::IME_OFF));
  ASSERT_TRUE(keymap.GetCommand(pressed, &command));
  EXPECT_EQ(command, PrecompositionState::IME_OFF);
}

TEST_F(KeyMapTest, ZeroQuerySuggestion) {
  KeyMapManager manager;
  KeyMapManagerTestPeer manager_peer(manager);
  EXPECT_TRUE(manager_peer.AddCommand("ZeroQuerySuggestion", "ESC", "Cancel"));
  EXPECT_TRUE(manager_peer.AddCommand("ZeroQuerySuggestion", "Tab",
                                      "PredictAndConvert"));
  EXPECT_TRUE(manager_peer.AddCommand("ZeroQuerySuggestion", "Shift Enter",
                                      "CommitFirstSuggestion"));
  // For fallback testing
  EXPECT_TRUE(
      manager_peer.AddCommand("Precomposition", "Ctrl Backspace", "Revert"));

  commands::KeyEvent key_event;
  PrecompositionState::Commands command;

  KeyParser::ParseKey("ESC", &key_event);
  EXPECT_TRUE(manager.GetCommandZeroQuerySuggestion(key_event, &command));
  EXPECT_EQ(command, PrecompositionState::CANCEL);

  KeyParser::ParseKey("Tab", &key_event);
  EXPECT_TRUE(manager.GetCommandZeroQuerySuggestion(key_event, &command));
  EXPECT_EQ(command, PrecompositionState::PREDICT_AND_CONVERT);

  KeyParser::ParseKey("Shift Enter", &key_event);
  EXPECT_TRUE(manager.GetCommandZeroQuerySuggestion(key_event, &command));
  EXPECT_EQ(command, PrecompositionState::COMMIT_FIRST_SUGGESTION);

  KeyParser::ParseKey("Ctrl Backspace", &key_event);
  EXPECT_TRUE(manager.GetCommandZeroQuerySuggestion(key_event, &command));
  EXPECT_EQ(command, PrecompositionState::REVERT);
}

TEST_F(KeyMapTest, CapsLock) {
  // MSIME
  KeyMapManager manager(GetDefaultConfig(config::Config::MSIME));
  commands::KeyEvent key_event;
  KeyParser::ParseKey("CAPS a", &key_event);

  ConversionState::Commands conv_command;
  EXPECT_TRUE(manager.GetCommandConversion(key_event, &conv_command));
  EXPECT_EQ(conv_command, ConversionState::INSERT_CHARACTER);
}

TEST_F(KeyMapTest, ShortcutKeysWithCapsLockIssue5627459) {
  // MSIME
  KeyMapManager manager(GetDefaultConfig(config::Config::MSIME));

  commands::KeyEvent key_event;
  CompositionState::Commands composition_command;

  // "Ctrl CAPS H" means that Ctrl and H key are pressed w/o shift key.
  // See the description in command.proto.
  KeyParser::ParseKey("Ctrl CAPS H", &key_event);
  EXPECT_TRUE(manager.GetCommandComposition(key_event, &composition_command));
  EXPECT_EQ(composition_command, CompositionState::BACKSPACE);

  // "Ctrl CAPS h" means that Ctrl, Shift and H key are pressed.
  KeyParser::ParseKey("Ctrl CAPS h", &key_event);
  EXPECT_FALSE(manager.GetCommandComposition(key_event, &composition_command));
}

// CompositionModeX is not supported on MacOSX.
TEST_F(KeyMapTest, CompositionModeChangeIsNotEnabledOnChromeOsIssue13947207) {
  if (!isCompositionModeXCommandSupported()) {
    return;
  }

  commands::KeyEvent key_event;
  ConversionState::Commands conv_command;

  {  // MSIME
    KeyMapManager manager(GetDefaultConfig(config::Config::MSIME));
    KeyParser::ParseKey("Hiragana", &key_event);
    EXPECT_TRUE(manager.GetCommandConversion(key_event, &conv_command));
    EXPECT_EQ(conv_command, ConversionState::COMPOSITION_MODE_HIRAGANA);
  }
  {  // CHROMEOS
    KeyMapManager manager(GetDefaultConfig(config::Config::CHROMEOS));
    KeyParser::ParseKey("Hiragana", &key_event);
    EXPECT_FALSE(manager.GetCommandConversion(key_event, &conv_command));
  }
}

TEST_F(KeyMapTest, IsSameKeyMapManagerApplicable) {
  {
    // Current: CHROMEOS + []
    // Sending config: CHROMEOS + []
    // Expectation: True

    // CHROMEOS + []
    config::Config configChromeOs1;
    configChromeOs1.set_session_keymap(config::Config::CHROMEOS);
    config::Config configChromeOs2;
    configChromeOs2.set_session_keymap(config::Config::CHROMEOS);

    EXPECT_TRUE(KeyMapManager::IsSameKeyMapManagerApplicable(configChromeOs1,
                                                             configChromeOs2));
  }
  {
    // Current: CHROMEOS + []
    // Sending config: CHROMEOS + [OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF]
    // Expectation: False

    // CHROMEOS + []
    config::Config configChromeOs;
    configChromeOs.set_session_keymap(config::Config::CHROMEOS);
    // CHROMEOS + [OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF]
    config::Config configChromeOs_henkan;
    configChromeOs_henkan.set_session_keymap(config::Config::CHROMEOS);
    configChromeOs_henkan.add_overlay_keymaps(
        config::Config::OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF);

    EXPECT_FALSE(KeyMapManager::IsSameKeyMapManagerApplicable(
        configChromeOs, configChromeOs_henkan));
  }
  {
    // Current: CHROMEOS + [OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF,
    // OVERLAY_FOR_TEST]
    // Sending config: CHROMEOS + [OVERLAY_FOR_TEST]
    // Expectation: False

    // CHROMEOS + [OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF, OVERLAY_FOR_TEST]
    config::Config configChromeOs_henkan_muhenkan;
    configChromeOs_henkan_muhenkan.set_session_keymap(config::Config::CHROMEOS);
    configChromeOs_henkan_muhenkan.add_overlay_keymaps(
        config::Config::OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF);
    configChromeOs_henkan_muhenkan.add_overlay_keymaps(
        config::Config::OVERLAY_FOR_TEST);
    // CHROMEOS + [OVERLAY_FOR_TEST]
    config::Config configChromeOs_muhenkan;
    configChromeOs_muhenkan.set_session_keymap(config::Config::CHROMEOS);
    configChromeOs_muhenkan.add_overlay_keymaps(
        config::Config::OVERLAY_FOR_TEST);

    EXPECT_FALSE(KeyMapManager::IsSameKeyMapManagerApplicable(
        configChromeOs_henkan_muhenkan, configChromeOs_muhenkan));
  }
  {
    // Current: CHROMEOS + [OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF,
    // OVERLAY_FOR_TEST]
    // Sending config: CHROMEOS +
    // [OVERLAY_FOR_TEST, OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF]
    // Expectation: False (must be ordering aware)

    // CHROMEOS + [OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF, OVERLAY_FOR_TEST]
    config::Config configChromeOs_henkan_muhenkan;
    configChromeOs_henkan_muhenkan.set_session_keymap(config::Config::CHROMEOS);
    configChromeOs_henkan_muhenkan.add_overlay_keymaps(
        config::Config::OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF);
    configChromeOs_henkan_muhenkan.add_overlay_keymaps(
        config::Config::OVERLAY_FOR_TEST);
    // CHROMEOS + [OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF, OVERLAY_FOR_TEST]
    config::Config configChromeOs_muhenkan_henkan;
    configChromeOs_muhenkan_henkan.set_session_keymap(config::Config::CHROMEOS);
    configChromeOs_muhenkan_henkan.add_overlay_keymaps(
        config::Config::OVERLAY_FOR_TEST);
    configChromeOs_muhenkan_henkan.add_overlay_keymaps(
        config::Config::OVERLAY_HENKAN_MUHENKAN_TO_IME_ON_OFF);

    EXPECT_FALSE(KeyMapManager::IsSameKeyMapManagerApplicable(
        configChromeOs_henkan_muhenkan, configChromeOs_muhenkan_henkan));
  }
}

}  // namespace keymap
}  // namespace mozc
