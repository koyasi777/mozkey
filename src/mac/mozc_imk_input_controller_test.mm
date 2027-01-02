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

#import "mac/mozc_imk_input_controller.h"

#import <Cocoa/Cocoa.h>
#import <Foundation/Foundation.h>

#import "mac/KeyCodeMap.h"
#import <IOKit/hidsystem/ev_keymap.h>

#include <objc/objc-class.h>

#include <initializer_list>
#include <memory>
#include <string>
#include <utility>

#include "absl/container/flat_hash_map.h"
#include "absl/log/log.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "base/mac/mac_util.h"
#include "client/client_mock.h"
#include "composer/key_event_util.h"
#include "composer/key_parser.h"
#include "mitsume/mac_runtime.h"
#include "protocol/candidate_window.pb.h"
#include "renderer/renderer_interface.h"
#include "testing/gmock.h"
#include "testing/gunit.h"

@interface MozcImkInputController (CallbackTestAccess)
- (void)delayedUpdateCandidates;
- (void)dispatchSessionCommand:(const mozc::commands::SessionCommand *)command client:(id)sender;
@end

@interface MockIMKServer : NSObject <ServerCallback> {
  // The controller which accepts user's clicks
  __weak id<ControllerCallback> expectedController_;
  int setCurrentController_count_;
}
@property(readwrite, weak) id<ControllerCallback> expectedController;
@end

@implementation MockIMKServer
@synthesize expectedController = expectedController_;

- (MockIMKServer *)init {
  self = [super init];
  expectedController_ = nil;
  setCurrentController_count_ = 0;
  return self;
}

- (void)sendData:(NSData *)data {
  // Do nothing
}
- (void)outputResult:(NSData *)data {
  // Do nothing
}

- (void)setCurrentController:(id<ControllerCallback>)controller {
  EXPECT_EQ(controller, expectedController_);
  ++setCurrentController_count_;
}
@end

@interface MockClient : NSObject {
  __weak NSString *bundleIdentifier;
  NSRect expectedCursor;
  NSRange expectedRange;
  NSDictionary *expectedAttributes;
  int lastCharacterIndex_;
  NSRange lastMarkedSelectionRange_;
  std::string selectedMode_;
  NSString *insertedText_;
  NSString *overriddenLayout_;
  NSAttributedString *attributedString_;
  absl::flat_hash_map<std::string, int> counters_;
}
@property(readwrite, weak) NSString *bundleIdentifier;
@property(readwrite, assign) NSRect expectedCursor;
@property(readwrite) NSDictionary *expectedAttributes;
@property(readwrite, assign) NSRange expectedRange;
@property(nonatomic, strong) NSDictionary *startAttributes;
@property(nonatomic, weak) MozcImkInputController *clearOnLayout;
@property(nonatomic) BOOL throwOnLayout;
@property(nonatomic) BOOL invalidActualRange;
@property(nonatomic, strong) NSDictionary *tailAttributes;
@property(nonatomic, weak) MozcImkInputController *clearOnTail;
@property(nonatomic) NSPoint rangeTranslation;
@property(nonatomic) NSPoint startTranslation;
@property(nonatomic) BOOL throwOnRange;
@property(nonatomic, weak) MozcImkInputController *clearOnRange;
@property(nonatomic) NSRange lastAnchorRequest;
@property(nonatomic) BOOL splitAfterPair;
@property(nonatomic) BOOL verticalRects;
@property(nonatomic) BOOL lowerOrigin;
@property(nonatomic) BOOL rejectColumn;
@property(nonatomic) BOOL reportZeroLength;
@property(nonatomic) BOOL truncatePrefix;
@property(nonatomic) BOOL moveAfterRead;
@property(readonly) int lastCharacterIndex;
@property(readonly) NSRange lastMarkedSelectionRange;
@property(readonly) std::string selectedMode;
@property(readonly) NSString *insertedText;
@property(readonly) NSString *overriddenLayout;
@end

@implementation MockClient
@synthesize bundleIdentifier;
@synthesize expectedCursor;
@synthesize expectedAttributes;
@synthesize expectedRange;
@synthesize lastCharacterIndex = lastCharacterIndex_;
@synthesize lastMarkedSelectionRange = lastMarkedSelectionRange_;
@synthesize selectedMode = selectedMode_;
@synthesize insertedText = insertedText_;
@synthesize overriddenLayout = overriddenLayout_;

- (MockClient *)init {
  self = [super init];
  self.bundleIdentifier = @"com.google.exampleBundle";
  expectedRange = NSMakeRange(NSNotFound, NSNotFound);
  lastCharacterIndex_ = NSNotFound;
  lastMarkedSelectionRange_ = NSMakeRange(NSNotFound, NSNotFound);
  return self;
}

- (void)dealloc {
}

- (int)getCounter:(const char *)selector {
  return counters_[selector];
}

- (NSConnection *)connectionForProxy {
  return nil;
}

- (NSDictionary *)attributesForCharacterIndex:(int)index lineHeightRectangle:(NSRect *)rect {
  counters_["attributesForCharacterIndex:lineHeightRectangle:"]++;
  counters_[std::string("attributesForCharacterIndex:") +
            std::to_string(index)]++;
  lastCharacterIndex_ = index;
  if (self.throwOnLayout) [NSException raise:NSInvalidArgumentException format:@"No layout"];
  if (self.clearOnLayout) [self.clearOnLayout clearCandidates];
  *rect = expectedCursor;
  if (index == 2 && self.clearOnTail) [self.clearOnTail clearCandidates];
  if (index == 2 && self.tailAttributes) return self.tailAttributes;
  return index == 0 && self.startAttributes ? self.startAttributes : expectedAttributes;
}

- (NSRect)firstRectForCharacterRange:(NSRange)range actualRange:(NSRangePointer)actual {
  counters_["firstRectForCharacterRange:"]++;
  if (actual) *actual = self.invalidActualRange ? NSMakeRange(NSNotFound, 0) : range;
  if (range.length < expectedRange.length) self.lastAnchorRequest = range;
  if (self.splitAfterPair && range.location == expectedRange.location && range.length == 3) {
    range.length = 2;
    if (actual) *actual = range;
  }
  if (self.verticalRects) {
    if (self.rejectColumn && range.length == 3 && actual) *actual = NSMakeRange(NSNotFound, 0);
    const CGFloat advance = range.length == 3 ? 32 : 16;
    return NSMakeRect(100 + self.rangeTranslation.x,
                      600 + self.rangeTranslation.y - (self.lowerOrigin ? advance : 0),
                      20, advance);
  }
  if (self.throwOnRange) [NSException raise:NSInvalidArgumentException format:@"No range"];
  if (self.clearOnRange) [self.clearOnRange clearCandidates];
  const NSPoint extra = range.location == expectedRange.location ? self.startTranslation : NSZeroPoint;
  return NSMakeRect(10 * range.location + self.rangeTranslation.x + extra.x,
                    600 + self.rangeTranslation.y + extra.y -
                        (self.splitAfterPair && range.location == expectedRange.location + 2 ? 16 : 0),
                    10 * range.length, 16);
}

- (NSRange)selectedRange {
  counters_["selectedRange"]++;
  return expectedRange;
}

- (NSRange)markedRange {
  counters_["markedRange"]++;
  return expectedRange;
}

- (void)selectInputMode:(NSString *)mode {
  counters_["selectInputMode:"]++;
  selectedMode_.assign([mode UTF8String]);
}

- (void)setAttributedString:(NSAttributedString *)newString {
  attributedString_ = [newString copy];
}

- (NSInteger)length {
  return self.reportZeroLength ? 0 : [attributedString_ length];
}

- (NSAttributedString *)attributedSubstringFromRange:(NSRange)range {
  counters_["attributedSubstringFromRange:"]++;
  counters_[std::string("attributedSubstringFromRange:") +
            std::to_string(range.location) + ":" +
            std::to_string(range.length)]++;
  if (self.truncatePrefix && range.length > 0) --range.length;
  if (self.moveAfterRead) ++expectedRange.location;
  return [attributedString_ attributedSubstringFromRange:range];
}

// a placeholder method which is necessary internally
- (void)setMarkedText:(id)string
       selectionRange:(NSRange)selectionRange
     replacementRange:(NSRange)replacementRange {
  counters_["setMarkedText:selectionRange:replacementRange:"]++;
  lastMarkedSelectionRange_ = selectionRange;
}

- (void)insertText:(NSString *)result replacementRange:(NSRange)range {
  counters_["insertText:replacementRange:"]++;
  insertedText_ = result;
}

- (void)overrideKeyboardWithKeyboardNamed:(NSString *)newLayout {
  counters_["overrideKeyboardWithKeyboardNamed:"]++;
  overriddenLayout_ = newLayout;
}
@end

// Record the actual native dictionaries instead of assuming that IMK assigns
// the same marked-clause attribute on every OS version or every call.
@interface StyleRecordingInputController : MozcImkInputController
@property(nonatomic, strong) NSMutableArray<NSDictionary *> *recordedStyles;
@end

@implementation StyleRecordingInputController
- (NSDictionary *)markForStyle:(NSInteger)style atRange:(NSRange)range {
  NSDictionary *attributes = [super markForStyle:style atRange:range];
  if (self.recordedStyles != nil) {
    [self.recordedStyles addObject:@{
      @"style" : @(style), @"range" : [NSValue valueWithRange:range],
      @"attributes" : attributes == nil ? @{} : [attributes copy]
    }];
  }
  return attributes;
}
@end

namespace mozc {
namespace {

using ::testing::_;
using ::testing::DoAll;
using ::testing::InSequence;
using ::testing::Mock;
using ::testing::NotNull;
using ::testing::Return;
using ::testing::SaveArg;
using ::testing::SetArgPointee;

MATCHER_P(HasSpecialKey, key, "") { return arg.has_special_key() && arg.special_key() == key; }
MATCHER_P(Type, type, "") { return arg.type() == type; }
MATCHER_P(CompositionMode, mode, "") { return arg.composition_mode() == mode; }
MATCHER_P(Text, text, "") { return arg.text() == text; }

constexpr NSTimeInterval kDoubleTapInterval = 0.5;
int gOpenURLCount = 0;
BOOL openURL_test(id self, SEL selector, NSURL *url) {
  gOpenURLCount++;
  return true;
}

class MockRenderer : public renderer::RendererInterface {
 public:
  MockRenderer() : Activate_counter_(0), IsAvailable_counter_(0), ExecCommand_counter_(0) {}

  bool Activate() override {
    Activate_counter_++;
    return true;
  }
  int counter_Activate() const { return Activate_counter_; }

  bool ExecCommand(const commands::RendererCommand &command) override {
    ExecCommand_counter_++;
    called_command_ = command;
    return true;
  }
  int counter_ExecCommand() const { return ExecCommand_counter_; }
  const commands::RendererCommand &CalledCommand() const { return called_command_; }

  bool IsAvailable() const override {
    IsAvailable_counter_++;
    return true;
  }
  int counter_IsAvailable() const { return IsAvailable_counter_; }

#undef MockMethod

 private:
  int Activate_counter_;
  mutable int IsAvailable_counter_;
  int ExecCommand_counter_;
  commands::RendererCommand called_command_;
};

class MozcImkInputControllerTest : public testing::Test {
 protected:
  void SetUp() override {
    mock_server_ = [[MockIMKServer alloc] init];
    mock_client_ = [[MockClient alloc] init];
    // setup workspace
    Method method = class_getInstanceMethod([NSWorkspace class], @selector(openURL:));
    method_setImplementation(method, reinterpret_cast<IMP>(openURL_test));
    gOpenURLCount = 0;

    SetUpController();
  }

  void TearDown() override {
    [controller_ setMozcClient:std::unique_ptr<mozc::client::ClientMock>()];
    [controller_ setRenderer:std::unique_ptr<MockRenderer>()];
    mock_renderer_ = nullptr;
    mock_mozc_client_ = nullptr;
    mock_server_ = nil;
    mock_client_ = nil;
    controller_ = nil;
  }

  void SetUpController() {
    // Initialize MozcImkInputController for testing by setting initWithServer to nil.
    controller_ = [[StyleRecordingInputController alloc] initWithServer:nil
                                                        delegate:nil
                                                          client:mock_client_];
    mock_server_.expectedController = controller_;
    auto mock_mozc_client = std::make_unique<mozc::client::ClientMock>();
    mock_mozc_client_ = mock_mozc_client.get();
    [controller_ setMozcClient:std::move(mock_mozc_client)];
    auto mock_renderer = std::make_unique<MockRenderer>();
    mock_renderer_ = mock_renderer.get();
    [controller_ setRenderer:std::move(mock_renderer)];
  }

  void ResetClientBundleIdentifier(NSString *new_bundle_id) {
    controller_ = nil;
    mock_client_.bundleIdentifier = new_bundle_id;
    SetUpController();
  }

  client::ClientMock *mock_mozc_client_;
  MockClient *mock_client_;
  const MockRenderer *mock_renderer_;

  MozcImkInputController *controller_;

 private:
  MockIMKServer *mock_server_;
};

// Because preedit has NSMarkedClauseSegment attribute which has to
// change for each call of creating preedit, we can't use simple
// isEqualToAttributedString method.
bool ComparePreedit(NSAttributedString *expected, NSAttributedString *actual) {
  if ([expected length] != [actual length]) {
    LOG(ERROR) << "length is different";
    return false;
  }

  if (![[expected string] isEqualToString:[actual string]]) {
    LOG(ERROR) << "content string is different";
    return false;
  }

  // Check the attributes
  int cursor = 0;
  NSSet<NSAttributedStringKey> *knownAttributeNames =
      [NSSet setWithObjects:NSUnderlineStyleAttributeName, NSUnderlineColorAttributeName,
                            NSMarkedClauseSegmentAttributeName, nil];
  while (cursor < [expected length]) {
    NSRange expectedRange = NSMakeRange(NSNotFound, NSNotFound);
    NSRange actualRange = NSMakeRange(NSNotFound, NSNotFound);
    NSDictionary<NSAttributedStringKey, id> *expectedAttributes =
        [expected attributesAtIndex:cursor effectiveRange:&expectedRange];
    NSDictionary<NSAttributedStringKey, id> *actualAttributes =
        [actual attributesAtIndex:cursor effectiveRange:&actualRange];
    // false if attribute over different range.
    if (expectedRange.location != actualRange.location ||
        expectedRange.length != actualRange.length) {
      LOG(ERROR) << "range is different";
      return false;
    }

    // Check attributes for underlines
    NSNumber *expectedUnderlineStyle =
        [expectedAttributes valueForKey:NSUnderlineStyleAttributeName];
    NSNumber *actualUnderlineStyle = [actualAttributes valueForKey:NSUnderlineStyleAttributeName];
    if (![expectedUnderlineStyle isEqualToNumber:actualUnderlineStyle] ||
        actualUnderlineStyle == nil) {
      LOG(ERROR) << "underline style is different at range (" << expectedRange.location << ", "
                 << expectedRange.length << ")";
      return false;
    }
    NSColor *expectedUnderlineColor =
        [expectedAttributes valueForKey:NSUnderlineColorAttributeName];
    NSColor *actualUnderlineColor = [actualAttributes valueForKey:NSUnderlineColorAttributeName];
    if (![[NSString stringWithFormat:@"%@", expectedUnderlineColor]
            isEqualToString:[NSString stringWithFormat:@"%@", actualUnderlineColor]]) {
      LOG(ERROR) << "underline color is different at range (" << expectedRange.location << ", "
                 << expectedRange.length << ")";
      return false;
    }

    // Check if it contains unknown attributes
    for (NSString *key in [expectedAttributes keyEnumerator]) {
      if (![knownAttributeNames containsObject:key]) {
        LOG(ERROR) << "expected value contains an unknown key: " << [key UTF8String];
        return false;
      }
    }
    for (NSString *key in [actualAttributes keyEnumerator]) {
      if (![knownAttributeNames containsObject:key]) {
        LOG(ERROR) << "actual value contains an unknown key: " << [key UTF8String];
        return false;
      }
    }
    cursor += expectedRange.length;
  }

  // true if it passes every check
  return true;
}

NSTimeInterval GetDoubleTapInterval() {
  // TODO(horo): This value should be get from system configuration.
  return kDoubleTapInterval;
}

BOOL SendKeyEvent(unsigned short keyCode, MozcImkInputController *controller, MockClient *client) {
  // tap Kana-key
  NSEvent *kanaKeyEvent = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                           location:NSZeroPoint
                                      modifierFlags:0
                                          timestamp:0
                                       windowNumber:0
                                            context:nil
                                         characters:@" "
                        charactersIgnoringModifiers:@" "
                                          isARepeat:NO
                                            keyCode:keyCode];
  return [controller handleEvent:kanaKeyEvent client:client];
}

// Exercise the actual controller entry point, using no global event source.
static NSEvent *ModifierReplayEvent(unsigned short code, NSEventModifierFlags flags,
                                    NSString *characters = nil) {
  return [NSEvent keyEventWithType:(characters ? NSEventTypeKeyDown : NSEventTypeFlagsChanged)
                          location:NSZeroPoint
                     modifierFlags:flags
                         timestamp:0
                      windowNumber:0
                           context:nil
                        characters:(characters ?: @"")
       charactersIgnoringModifiers:(characters ?: @"")
                         isARepeat:NO
                           keyCode:code];
}

TEST_F(MozcImkInputControllerTest, SideShiftTapAndChordReachClient) {
  controller_.mode = commands::HIRAGANA;
  controller_.secureEventInputStateForTest = 0;
  commands::Output output;
  output.set_consumed(true);
  commands::KeyEvent tap, chord;
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, NotNull()))
      .WillOnce(DoAll(SaveArg<0>(&tap), SetArgPointee<2>(output), Return(true)))
      .WillOnce(DoAll(SaveArg<0>(&chord), SetArgPointee<2>(output), Return(true)));
  const auto shift = NSEventModifierFlagShift;
  EXPECT_FALSE([controller_ handleEvent:ModifierReplayEvent(kVK_Shift, shift) client:mock_client_]);
  ASSERT_TRUE([controller_ handleEvent:ModifierReplayEvent(kVK_Shift, 0) client:mock_client_]);
  ASSERT_EQ(tap.modifier_keys_size(), 2);
  EXPECT_EQ(tap.modifier_keys(0), commands::KeyEvent::SHIFT);
  EXPECT_EQ(tap.modifier_keys(1), commands::KeyEvent::LEFT_SHIFT);
  EXPECT_FALSE([controller_ handleEvent:ModifierReplayEvent(kVK_RightShift, shift)
                                 client:mock_client_]);
  ASSERT_TRUE([controller_ handleEvent:ModifierReplayEvent(kVK_Tab, shift, @"\t")
                                client:mock_client_]);
  EXPECT_EQ(chord.special_key(), commands::KeyEvent::TAB);
  ASSERT_EQ(chord.modifier_keys_size(), 2);
  EXPECT_EQ(chord.modifier_keys(1), commands::KeyEvent::RIGHT_SHIFT);
  EXPECT_FALSE([controller_ handleEvent:ModifierReplayEvent(kVK_RightShift, 0)
                                 client:mock_client_]);
}

TEST_F(MozcImkInputControllerTest, CommandRoutesNeverSynthesizeShiftTap) {
  controller_.mode = commands::HIRAGANA;
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, _)).Times(0);
  for (int secure : {0, 1}) {
    controller_.secureEventInputStateForTest = secure;
    for (unsigned short code : {kVK_Command, kVK_RightCommand}) {
      for (bool delivered : {false, true}) {
        for (NSEventModifierFlags extra : {NSEventModifierFlags(0),
                                           NSEventModifierFlags(NSEventModifierFlagShift)}) {
          const auto flags = extra | NSEventModifierFlagCommand;
          if (extra) {
            EXPECT_FALSE([controller_ handleEvent:ModifierReplayEvent(kVK_Shift, extra)
                                           client:mock_client_]);
          }
          EXPECT_FALSE([controller_ handleEvent:ModifierReplayEvent(code, flags)
                                         client:mock_client_]);
          if (delivered) {
            EXPECT_FALSE([controller_ handleEvent:ModifierReplayEvent(kVK_ANSI_K, flags, @"k")
                                           client:mock_client_]);
          }
          EXPECT_FALSE([controller_ handleEvent:ModifierReplayEvent(code, extra)
                                         client:mock_client_]);
          if (extra) {
            EXPECT_FALSE([controller_ handleEvent:ModifierReplayEvent(kVK_Shift, 0)
                                           client:mock_client_]);
          }
        }
      }
    }
  }
}

TEST_F(MozcImkInputControllerTest, ImkCommandSideSurvivesStrippedKeyDown) {
  controller_.mode = commands::HIRAGANA;
  controller_.secureEventInputStateForTest = 0;
  auto send = [&](NSEventModifierFlags flags) {
    return [controller_ handleEvent:ModifierReplayEvent(kVK_ANSI_K, flags, @"k")
                              client:mock_client_];
  };
  commands::Output marked;
  marked.set_consumed(true);
  auto *preedit = marked.mutable_preedit();
  preedit->set_cursor(1);
  auto *segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("か");
  segment->set_value_length(1);
  commands::KeyEvent binding;
  KeyInformation info;
  ASSERT_TRUE(KeyParser::ParseKey("RightCommand k", &binding));
  ASSERT_TRUE(KeyEventUtil::GetKeyInformation(binding, &info));
  marked.add_mac_command_binding(info);
  [controller_ processOutput:&marked client:mock_client_];
  const auto cmd = NSEventModifierFlagCommand;
  auto change = [&](unsigned short code, NSEventModifierFlags flags) {
    EXPECT_FALSE([controller_ handleEvent:ModifierReplayEvent(code, flags) client:mock_client_]);
  };
  EXPECT_CALL(*mock_mozc_client_, TestSendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, _)).Times(0);
  change(kVK_Command, cmd);
  EXPECT_FALSE(send(cmd));
  change(kVK_Command, 0);
  change(kVK_Command, cmd);
  change(kVK_Command, cmd);
  EXPECT_FALSE(send(cmd));
  change(kVK_Command, 0);
  change(kVK_Command, 0);
  change(kVK_RightCommand, cmd);
  change(kVK_RightCommand, 0);
  EXPECT_FALSE(send(cmd));
  change(kVK_RightCommand, 0);
  controller_.secureEventInputStateForTest = 1;
  change(kVK_RightCommand, cmd);
  change(kVK_RightCommand, cmd);
  controller_.secureEventInputStateForTest = 0;
  EXPECT_FALSE(send(cmd));
  change(kVK_RightCommand, 0);
  ASSERT_TRUE(Mock::VerifyAndClearExpectations(mock_mozc_client_));
  for (int copies : {1, 2}) {
    [controller_ processOutput:&marked client:mock_client_];
    commands::KeyEvent sent;
    commands::Output converted = marked;
    converted.mutable_preedit()->mutable_segment(0)->set_value("カ");
    EXPECT_CALL(*mock_mozc_client_, TestSendKeyWithContext(_, _, _)).Times(0);
    EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, NotNull()))
        .WillOnce(DoAll(SaveArg<0>(&sent), SetArgPointee<2>(converted), Return(true)));
    for (int i = 0; i < copies; ++i) change(kVK_RightCommand, cmd);
    ASSERT_TRUE(send(cmd));
    EXPECT_EQ(KeyEventUtil::GetModifiers(sent), KeyEventUtil::GetModifiers(binding));
    EXPECT_TRUE([[[controller_ composedString:nil] string] isEqualToString:@"カ"]);
    for (int i = 0; i < copies; ++i) change(kVK_RightCommand, 0);
    ASSERT_TRUE(Mock::VerifyAndClearExpectations(mock_mozc_client_));
  }
}

TEST_F(MozcImkInputControllerTest, MacCommandShortcutIsOptInAndKeepsRawInput) {
  controller_.mode = commands::HIRAGANA;
  controller_.secureEventInputStateForTest = 0;
  const auto right = NSEventModifierFlagCommand | NX_DEVICERCMDKEYMASK;
  const auto left = NSEventModifierFlagCommand | NX_DEVICELCMDKEYMASK;
  auto send = [&](NSEventModifierFlags flags) {
    return [controller_ handleEvent:ModifierReplayEvent(kVK_ANSI_K, flags, @"k")
                              client:mock_client_];
  };
  commands::Output marked;
  marked.set_consumed(true);
  auto *preedit = marked.mutable_preedit();
  preedit->set_cursor(1);
  auto *segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("か");
  segment->set_value_length(1);
  commands::KeyEvent binding;
  KeyInformation info;
  ASSERT_TRUE(KeyParser::ParseKey("RightCommand k", &binding));
  ASSERT_TRUE(KeyEventUtil::GetKeyInformation(binding, &info));
  EXPECT_CALL(*mock_mozc_client_, TestSendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, _)).Times(0);
  EXPECT_FALSE(send(right));
  [controller_ processOutput:&marked client:mock_client_];
  EXPECT_FALSE(send(right));  // No opt-in, including older servers.
  marked.add_mac_command_binding(info);
  [controller_ processOutput:&marked client:mock_client_];
  EXPECT_FALSE(send(left));
  EXPECT_FALSE(send(NSEventModifierFlagCommand));
  EXPECT_FALSE([controller_ handleEvent:ModifierReplayEvent(kVK_ANSI_C, right, @"c")
                                 client:mock_client_]);
  controller_.secureEventInputStateForTest = 1;
  EXPECT_FALSE(send(right));
  controller_.secureEventInputStateForTest = 0;
  EXPECT_FALSE(send(right));  // Secure transition invalidated the binding.
  [controller_ processOutput:&marked client:mock_client_];
  [controller_ deactivateServer:mock_client_];
  EXPECT_FALSE(send(right));
  ASSERT_TRUE(Mock::VerifyAndClearExpectations(mock_mozc_client_));
  [controller_ updateComposedString:nullptr];
  commands::KeyEvent sent;
  commands::Context context;
  commands::Output pending = marked;
  pending.mutable_preedit()->mutable_segment(0)->set_value("ｋ");
  commands::Output converted = marked;
  converted.mutable_preedit()->mutable_segment(0)->set_value("カ");
  EXPECT_CALL(*mock_mozc_client_, TestSendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, NotNull()))
      .WillOnce(DoAll(SetArgPointee<2>(pending), Return(true)))
      .WillOnce(DoAll(SetArgPointee<2>(marked), Return(true)))
      .WillOnce(DoAll(SaveArg<0>(&sent), SaveArg<1>(&context),
                      SetArgPointee<2>(converted), Return(true)));

  // A preedit alone does not populate the raw keystroke buffer.
  ASSERT_TRUE(send(0));
  ASSERT_TRUE([controller_ handleEvent:ModifierReplayEvent(kVK_ANSI_A, 0, @"a")
                                client:mock_client_]);
  ASSERT_TRUE([[[controller_ composedString:nil] string] isEqualToString:@"か"]);
  NSAttributedString *before = [controller_ originalString:mock_client_];
  ASSERT_TRUE([before isKindOfClass:[NSAttributedString class]]);
  ASSERT_TRUE([before.string isEqualToString:@"ka"]);
  const auto reads = [mock_client_ getCounter:"selectedRange"];
  ASSERT_TRUE(send(right));
  NSAttributedString *after = [controller_ originalString:mock_client_];
  ASSERT_TRUE([after isKindOfClass:[NSAttributedString class]]);
  EXPECT_TRUE([after.string isEqualToString:@"ka"]);
  EXPECT_TRUE([after isEqualToAttributedString:before]);
  EXPECT_EQ([mock_client_ getCounter:"selectedRange"], reads);
  EXPECT_EQ(sent.key_code(), 'k');
  EXPECT_FALSE(sent.has_key_string());
  EXPECT_EQ(KeyEventUtil::GetModifiers(sent), KeyEventUtil::GetModifiers(binding));
  EXPECT_FALSE(context.has_preceding_text());
  EXPECT_FALSE(context.has_following_text());
  EXPECT_TRUE([[[controller_ composedString:nil] string] isEqualToString:@"カ"]);
  [controller_ updateComposedString:nullptr];
  EXPECT_TRUE([[[controller_ originalString:mock_client_] string] isEqualToString:@""]);
  EXPECT_TRUE([before.string isEqualToString:@"ka"]);
}

TEST_F(MozcImkInputControllerTest, CallbackRechecksClientAndSecureInput) {
  MockClient *other = [[MockClient alloc] init];
  const int reads = [mock_client_ getCounter:"selectedRange"];
  const int other_reads = [other getCounter:"selectedRange"];
  EXPECT_CALL(*mock_mozc_client_, SendCommandWithContext(_, _, _)).Times(0);
  commands::SessionCommand callback;
  for (auto type : {commands::SessionCommand::RESUME_COMMAND_SEQUENCE,
                    commands::SessionCommand::CONVERT_REVERSE,
                    commands::SessionCommand::UNDO}) {
    callback.set_type(type);
    controller_.secureEventInputStateForTest = 1;
    [controller_ dispatchSessionCommand:&callback client:mock_client_];
    controller_.secureEventInputStateForTest = 0;
    [controller_ dispatchSessionCommand:&callback client:other];
    [controller_ dispatchSessionCommand:&callback client:nil];
  }
  EXPECT_EQ([mock_client_ getCounter:"selectedRange"], reads);
  EXPECT_EQ([other getCounter:"selectedRange"], other_reads);
  ASSERT_TRUE(Mock::VerifyAndClearExpectations(mock_mozc_client_));
  callback.set_type(commands::SessionCommand::RESUME_COMMAND_SEQUENCE);
  EXPECT_CALL(*mock_mozc_client_,
              SendCommandWithContext(Type(commands::SessionCommand::RESUME_COMMAND_SEQUENCE),
                                     _, NotNull()))
      .WillOnce(Return(false));
  [controller_ dispatchSessionCommand:&callback client:mock_client_];
}

TEST_F(MozcImkInputControllerTest, UpdateComposedString) {
  // If preedit is nullptr, it still calls setMarkedText, with an empty string.
  NSMutableAttributedString *expected = [[NSMutableAttributedString alloc] initWithString:@""];
  [controller_ updateComposedString:nullptr];
  EXPECT_TRUE([expected isEqualToAttributedString:[controller_ composedString:nil]]);

  // If preedit has some data, it returns a data with highlighting information
  commands::Preedit preedit;
  commands::Preedit::Segment *new_segment = preedit.add_segment();
  // UNDERLINE segment
  new_segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  new_segment->set_value("a");
  new_segment->set_value_length(1);
  new_segment = preedit.add_segment();
  // Second segment is HIGHLIGHT
  new_segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  new_segment->set_value("bc");
  new_segment->set_value_length(2);
  // Third segment is NONE annotation but it seems same as UNDERLINE
  // at this time
  new_segment = preedit.add_segment();
  new_segment->set_annotation(commands::Preedit::Segment::NONE);
  new_segment->set_value("def");
  new_segment->set_value_length(2);

  NSDictionary *highlightAttributes = [controller_ markForStyle:kTSMHiliteSelectedConvertedText
                                                        atRange:NSMakeRange(NSNotFound, 0)];
  NSDictionary *underlineAttributes = [controller_ markForStyle:kTSMHiliteConvertedText
                                                        atRange:NSMakeRange(NSNotFound, 0)];
  expected = [[NSMutableAttributedString alloc] initWithString:@"abcdef"];
  [expected addAttributes:underlineAttributes range:NSMakeRange(0, 1)];
  [expected addAttributes:highlightAttributes range:NSMakeRange(1, 2)];
  [expected addAttributes:underlineAttributes range:NSMakeRange(3, 3)];
  [controller_ updateComposedString:&preedit];
  NSAttributedString *actual = [controller_ composedString:nil];
  EXPECT_TRUE(ComparePreedit(expected, actual))
      << [[NSString stringWithFormat:@"expected:%@ actual:%@", expected, actual] UTF8String];
}

TEST_F(MozcImkInputControllerTest, ExplicitConversionPreservesFocusedClauseCursor) {
  commands::Preedit preedit;
  preedit.set_cursor(4);

  commands::Preedit::Segment *segment = preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_value("どういう");
  segment->set_value_length(4);

  segment = preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("こと");
  segment->set_value_length(2);

  [controller_ updateComposedString:&preedit];

  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange, NSMakeRange(4, 0)));
  NSDictionary *highlightAttributes =
      [controller_ markForStyle:kTSMHiliteSelectedConvertedText
                        atRange:NSMakeRange(NSNotFound, 0)];
  NSDictionary *underlineAttributes =
      [controller_ markForStyle:kTSMHiliteConvertedText
                        atRange:NSMakeRange(NSNotFound, 0)];
  NSMutableAttributedString *expected =
      [[NSMutableAttributedString alloc] initWithString:@"どういうこと"];
  [expected addAttributes:highlightAttributes range:NSMakeRange(0, 4)];
  [expected addAttributes:underlineAttributes range:NSMakeRange(4, 2)];
  NSAttributedString *actual = [controller_ composedString:nil];
  EXPECT_TRUE(ComparePreedit(expected, actual))
      << [[NSString stringWithFormat:@"expected:%@ actual:%@", expected, actual] UTF8String];
}

TEST_F(MozcImkInputControllerTest,
       LiveConversionUsesUnfocusedTextAndUnspecifiedSelection) {
  commands::Preedit preedit;
  preedit.set_cursor(4);

  commands::Preedit::Segment *segment = preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_value("どういう");
  segment->set_value_length(4);

  segment = preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("こと");
  segment->set_value_length(2);

  [controller_ updateComposedString:&preedit liveConversion:true];

  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                            NSMakeRange(NSNotFound, 0)));
  NSAttributedString *actual = [controller_ composedString:nil];
  EXPECT_EQ([actual length], 6);
  EXPECT_EQ([[actual attributesAtIndex:0 effectiveRange:nullptr] count], 0);
  EXPECT_EQ([[actual attributesAtIndex:4 effectiveRange:nullptr] count], 0);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], 0);
}

TEST_F(MozcImkInputControllerTest, TransliterationScopePreservesNativeStyles) {
  commands::Output output;
  output.set_consumed(true);
  commands::Preedit* preedit = output.mutable_preedit();
  // Eight clauses exercise ordinals that used to collide with TSM selected
  // raw/converted text and block-fill styles. Include a surrogate pair.
  preedit->set_cursor(6);
  for (int i = 0; i < 8; ++i) {
    auto* segment = preedit->add_segment();
    segment->set_annotation(i == 4 ? commands::Preedit::Segment::HIGHLIGHT
                                   : commands::Preedit::Segment::UNDERLINE);
    segment->set_value(i == 0 ? "😀あ" : "い");
    segment->set_value_length(i == 0 ? 2 : 1);
  }
  StyleRecordingInputController *recorder =
      (StyleRecordingInputController *)controller_;
  for (bool whole : {true, false}) {
    recorder.recordedStyles = [NSMutableArray array];
    output.set_live_conversion(whole);
    preedit->set_transliteration_scope(
        whole ? commands::Preedit::TRANSLITERATION_SCOPE_WHOLE
              : commands::Preedit::TRANSLITERATION_SCOPE_FOCUSED);
    [controller_ processOutput:&output client:mock_client_];
    NSAttributedString* actual = [controller_ composedString:nil];
    ASSERT_EQ([actual length], 10);
    NSArray<NSDictionary *> *calls = recorder.recordedStyles;
    // Both modes request native attributes for each UTF-16 clause range.
    // Whole preview never requests selected converted text, even if the
    // engine marks a segment HIGHLIGHT. Equal dictionaries may coalesce.
    ASSERT_EQ([calls count], 10);
    for (NSUInteger i = 0; i < 8; ++i) {
      const NSUInteger offset = i == 0 ? 0 : i + 2;
      const NSUInteger length = i == 0 ? 3 : 1;
      const bool selected = !whole && i == 4;
      NSDictionary *call = calls[i + 2];
      EXPECT_EQ([call[@"style"] integerValue],
                selected ? kTSMHiliteSelectedConvertedText : kTSMHiliteConvertedText);
      EXPECT_TRUE(NSEqualRanges([call[@"range"] rangeValue],
                                NSMakeRange(offset, length)));
      NSMutableDictionary *expected = [call[@"attributes"] mutableCopy];
      expected[NSUnderlineStyleAttributeName] =
          @(selected ? NSUnderlineStyleThick : NSUnderlineStyleSingle);
      // All native attributes except the requested underline style must
      // survive unchanged. Adjacent equal dictionaries may legally coalesce.
      for (NSUInteger j = offset; j < offset + length; ++j) {
        EXPECT_TRUE([expected isEqualToDictionary:
            [actual attributesAtIndex:j effectiveRange:nullptr]]);
      }
    }
    EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                              NSMakeRange(whole ? 10 : 7, 0)));
  }
  recorder.recordedStyles = nil;
}

TEST_F(MozcImkInputControllerTest, ShiftAsciiPendingUsesDisplayedUtf16Caret) {
  commands::Preedit preedit;
  preedit.set_use_composition_caret(true);
  preedit.set_cursor(5);
  auto* segment = preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("😀京GPT");
  segment->set_value_length(5);
  [controller_ updateComposedString:&preedit liveConversion:true];
  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                            NSMakeRange(6, 0)));
}

TEST_F(MozcImkInputControllerTest, WholeLivePreviewUsesCollapsedUtf16Selection) {
  commands::Preedit preedit;
  preedit.set_transliteration_scope(
      commands::Preedit::TRANSLITERATION_SCOPE_WHOLE);
  preedit.set_cursor(1);
  auto* segment = preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_value("😀あ");
  segment->set_value_length(2);
  segment = preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("n");
  segment->set_value_length(1);
  segment->set_is_pending_roman(true);
  StyleRecordingInputController *recorder =
      (StyleRecordingInputController *)controller_;
  recorder.recordedStyles = [NSMutableArray array];
  [controller_ updateComposedString:&preedit liveConversion:true];
  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                            NSMakeRange(4, 0)));
  NSAttributedString* actual = [controller_ composedString:nil];
  ASSERT_EQ([actual length], 4);
  ASSERT_EQ([recorder.recordedStyles count], 3);
  NSDictionary *call = recorder.recordedStyles[2];
  EXPECT_EQ([call[@"style"] integerValue], kTSMHiliteConvertedText);
  EXPECT_TRUE(NSEqualRanges([call[@"range"] rangeValue], NSMakeRange(0, 3)));
  NSMutableDictionary *expected = [call[@"attributes"] mutableCopy];
  expected[NSUnderlineStyleAttributeName] = @(NSUnderlineStyleSingle);
  for (NSUInteger j = 0; j < 3; ++j) {
    EXPECT_TRUE([expected isEqualToDictionary:
        [actual attributesAtIndex:j effectiveRange:nullptr]]);
  }
  EXPECT_EQ([[actual attributesAtIndex:3 effectiveRange:nullptr] count], 0);
  // Single and multiple ordinary live clauses have the same thin styling.
  preedit.mutable_segment()->RemoveLast();
  recorder.recordedStyles = [NSMutableArray array];
  [controller_ updateComposedString:&preedit liveConversion:true];
  ASSERT_EQ([recorder.recordedStyles count], 3);
  actual = [controller_ composedString:nil];
  ASSERT_EQ([actual length], 3);
  call = recorder.recordedStyles[2];
  EXPECT_EQ([call[@"style"] integerValue], kTSMHiliteConvertedText);
  EXPECT_TRUE(NSEqualRanges([call[@"range"] rangeValue], NSMakeRange(0, 3)));
  expected = [call[@"attributes"] mutableCopy];
  expected[NSUnderlineStyleAttributeName] = @(NSUnderlineStyleSingle);
  for (NSUInteger j = 0; j < [actual length]; ++j) {
    EXPECT_TRUE([expected isEqualToDictionary:
        [actual attributesAtIndex:j effectiveRange:nullptr]]);
  }
  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                            NSMakeRange(3, 0)));
  // Restore pending input to exercise the same text outside whole scope.
  segment = preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("n");
  segment->set_value_length(1);
  segment->set_is_pending_roman(true);
  // The same text outside whole scope retains the legacy
  // unspecified-selection behavior.
  preedit.clear_transliteration_scope();
  [controller_ updateComposedString:&preedit liveConversion:true];
  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                            NSMakeRange(NSNotFound, 0)));
  // Ordinary conversion continues to use the engine's UTF-16 cursor.
  preedit.set_transliteration_scope(
      commands::Preedit::TRANSLITERATION_SCOPE_FOCUSED);
  [controller_ updateComposedString:&preedit liveConversion:false];
  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                            NSMakeRange(2, 0)));
  recorder.recordedStyles = nil;
}

TEST_F(MozcImkInputControllerTest, PendingLivePreviewRetainsMozcClauseStyles) {
  commands::Output output;
  output.set_consumed(true);
  output.set_live_conversion(true);
  output.set_live_conversion_pending(true);
  commands::Preedit* preedit = output.mutable_preedit();
  preedit->set_cursor(5);
  auto* segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_value("😀あ");
  segment->set_value_length(2);
  segment->set_is_stable_mozc_clause(true);
  segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("い");
  segment->set_value_length(1);
  segment->set_is_stable_mozc_clause(true);
  segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("う");
  segment->set_value_length(1);
  segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("k");
  segment->set_value_length(1);
  segment->set_is_pending_roman(true);

  StyleRecordingInputController* recorder =
      (StyleRecordingInputController*)controller_;
  // Pending Mozc and deferred Zenz may share the same retained presentation.
  for (bool deferred : {false, true}) {
    output.set_live_conversion_pending(!deferred);
    output.set_zenz_live_correction_pending(deferred);
    recorder.recordedStyles = [NSMutableArray array];
    [controller_ processOutput:&output client:mock_client_];
    NSAttributedString* actual = [controller_ composedString:nil];
    ASSERT_EQ([actual length], 6);
    ASSERT_EQ([recorder.recordedStyles count], 4);
    for (NSUInteger i = 0; i < 2; ++i) {
      const NSRange range = i == 0 ? NSMakeRange(0, 3) : NSMakeRange(3, 1);
      NSDictionary* call = recorder.recordedStyles[i + 2];
      EXPECT_EQ([call[@"style"] integerValue], kTSMHiliteConvertedText);
      EXPECT_TRUE(NSEqualRanges([call[@"range"] rangeValue], range));
      NSMutableDictionary* expected = [call[@"attributes"] mutableCopy];
      expected[NSUnderlineStyleAttributeName] = @(NSUnderlineStyleSingle);
      for (NSUInteger j = range.location; j < NSMaxRange(range); ++j) {
        EXPECT_TRUE([expected isEqualToDictionary:
            [actual attributesAtIndex:j effectiveRange:nullptr]]);
      }
    }
    for (NSUInteger j = 4; j < 6; ++j) {
      EXPECT_EQ([[actual attributesAtIndex:j effectiveRange:nullptr] count], 0);
    }
    EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                              NSMakeRange(6, 0)));
  }
  // A raw-only preview must still use the existing unspecified selection.
  for (auto& current : *preedit->mutable_segment()) {
    current.clear_is_stable_mozc_clause();
  }
  recorder.recordedStyles = [NSMutableArray array];
  [controller_ processOutput:&output client:mock_client_];
  ASSERT_EQ([recorder.recordedStyles count], 2);
  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                            NSMakeRange(NSNotFound, 0)));
  recorder.recordedStyles = nil;
}

TEST_F(MozcImkInputControllerTest, SingleLiveClausePreservesZenzPresentation) {
  commands::Output output;
  output.set_consumed(true);
  output.set_live_conversion(true);
  commands::Preedit *preedit = output.mutable_preedit();
  preedit->set_transliteration_scope(
      commands::Preedit::TRANSLITERATION_SCOPE_WHOLE);
  preedit->set_cursor(2);
  auto *segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_value("😀あ");
  segment->set_value_length(2);
  StyleRecordingInputController *recorder =
      (StyleRecordingInputController *)controller_;
  // Ordinary preview -> applied Zenz -> ordinary preview again. No style
  // from a previous output should leak into the next marked text.
  for (bool zenz_applied : {false, true, false}) {
    output.set_zenz_live_correction_applied(zenz_applied);
    recorder.recordedStyles = [NSMutableArray array];
    [controller_ processOutput:&output client:mock_client_];
    NSAttributedString *actual = [controller_ composedString:nil];
    ASSERT_EQ([actual length], 3);
    EXPECT_TRUE([[actual string] isEqualToString:@"😀あ"]);
    EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                              NSMakeRange(3, 0)));
    ASSERT_EQ([recorder.recordedStyles count], zenz_applied ? 2 : 3);
    NSDictionary *expected = @{};
    if (!zenz_applied) {
      NSDictionary *call = recorder.recordedStyles[2];
      EXPECT_EQ([call[@"style"] integerValue], kTSMHiliteConvertedText);
      EXPECT_TRUE(NSEqualRanges([call[@"range"] rangeValue], NSMakeRange(0, 3)));
      NSMutableDictionary *clause = [call[@"attributes"] mutableCopy];
      clause[NSUnderlineStyleAttributeName] = @(NSUnderlineStyleSingle);
      expected = clause;
    }
    for (NSUInteger j = 0; j < [actual length]; ++j) {
      EXPECT_TRUE([expected isEqualToDictionary:
          [actual attributesAtIndex:j effectiveRange:nullptr]]);
    }
  }
  recorder.recordedStyles = nil;
}

TEST_F(MozcImkInputControllerTest, ProcessOutputAppliesLiveConversionPresentation) {
  commands::Output output;
  output.set_consumed(true);
  output.set_live_conversion(true);
  commands::Preedit *preedit = output.mutable_preedit();
  preedit->set_cursor(1);
  commands::Preedit::Segment *segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_value("愛");
  segment->set_value_length(1);

  [controller_ processOutput:&output client:mock_client_];

  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                            NSMakeRange(NSNotFound, 0)));
  NSAttributedString *actual = [controller_ composedString:nil];
  EXPECT_EQ([[actual attributesAtIndex:0 effectiveRange:nullptr] count], 0);
}

TEST_F(MozcImkInputControllerTest, CompositionConvertsCodePointCursorToUtf16) {
  commands::Preedit preedit;
  preedit.set_cursor(1);

  commands::Preedit::Segment *segment = preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("😀あ");
  segment->set_value_length(2);

  [controller_ updateComposedString:&preedit];

  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange, NSMakeRange(2, 0)));
}

TEST_F(MozcImkInputControllerTest, LiveConversionUsesDisplayedValueWithoutClauseFocus) {
  commands::Preedit preedit;
  preedit.set_cursor(2);

  commands::Preedit::Segment *segment = preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_key("あい");
  segment->set_value("愛");
  segment->set_value_length(1);

  [controller_ updateComposedString:&preedit liveConversion:true];

  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                            NSMakeRange(NSNotFound, 0)));
  NSAttributedString *actual = [controller_ composedString:nil];
  EXPECT_TRUE([[actual string] isEqualToString:@"愛"]);
  EXPECT_EQ([[actual attributesAtIndex:0 effectiveRange:nullptr] count], 0);
}

TEST_F(MozcImkInputControllerTest, ExplicitCompositionRestoresSpecifiedSelectionAfterLiveConversion) {
  commands::Preedit live_preedit;
  live_preedit.set_cursor(1);
  commands::Preedit::Segment *segment = live_preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_value("愛");
  segment->set_value_length(1);
  [controller_ updateComposedString:&live_preedit liveConversion:true];
  ASSERT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange,
                            NSMakeRange(NSNotFound, 0)));

  commands::Preedit composition;
  composition.set_cursor(1);
  segment = composition.add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("あ");
  segment->set_value_length(1);
  [controller_ updateComposedString:&composition];

  EXPECT_TRUE(NSEqualRanges(mock_client_.lastMarkedSelectionRange, NSMakeRange(1, 0)));
}

TEST_F(MozcImkInputControllerTest, ClearCandidates) {
  [controller_ clearCandidates];
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  // After clearing candidates, the candidate window has to be invisible.
  EXPECT_FALSE(mock_renderer_->CalledCommand().visible());
}

TEST_F(MozcImkInputControllerTest, UpdateCandidates) {
  // When output is null, same as ClearCandidate
  [controller_ updateCandidates:nullptr];
  // Run the runloop so "delayedUpdateCandidates" can be called
  [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  EXPECT_FALSE(mock_renderer_->CalledCommand().visible());
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], 0);

  // create an output
  commands::Output output;
  // a candidate has to have at least a candidate
  commands::CandidateWindow *candidate_window = output.mutable_candidate_window();
  candidate_window->set_focused_index(0);
  candidate_window->set_size(1);
  commands::CandidateWindow::Candidate *candidate = candidate_window->add_candidate();
  candidate->set_index(0);
  candidate->set_value("abc");

  // setup the cursor position
  mock_client_.expectedCursor = NSMakeRect(50, 50, 1, 10);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(50, 718)]};
  [controller_ updateCandidates:&output];
  // Run the runloop so "delayedUpdateCandidates" can be called
  [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
  EXPECT_GE([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], 2);
  const commands::RendererCommand &rendererCommand = controller_.rendererCommand;
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 2);
  EXPECT_TRUE(rendererCommand.visible());
  const commands::RendererCommand::Rectangle &preedit_rectangle =
      rendererCommand.preedit_rectangle();
  EXPECT_EQ(preedit_rectangle.left(), 50);
  EXPECT_EQ(preedit_rectangle.top(), 708);
  EXPECT_EQ(preedit_rectangle.right(), 51);
  EXPECT_EQ(preedit_rectangle.bottom(), 718);

  const int initial = [mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"];
  mock_client_.expectedCursor = NSMakeRect(60, 50, 1, 10);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(60, 718)]};
  [controller_ updateCandidates:&output];
  [controller_ delayedUpdateCandidates];
  [controller_ delayedUpdateCandidates];
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], initial + 2);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 3);
  EXPECT_TRUE(rendererCommand.visible());
  EXPECT_EQ(rendererCommand.preedit_rectangle().left(), 60);

  output.Clear();
  [controller_ updateCandidates:&output];
  [controller_ delayedUpdateCandidates];
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], initial + 2);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 4);
  EXPECT_FALSE(rendererCommand.visible());
}

TEST_F(MozcImkInputControllerTest,
       SuppressUnfocusedSuggestionOutsideLiveConversionOutput) {
  controller_.useLiveConversionForTest = true;

  commands::Output output;
  commands::CandidateWindow *candidate_window =
      output.mutable_candidate_window();
  candidate_window->set_category(commands::SUGGESTION);
  candidate_window->set_size(1);

  commands::CandidateWindow::Candidate *candidate =
      candidate_window->add_candidate();
  candidate->set_index(0);
  candidate->set_value("abc");

  [controller_ updateCandidates:&output];

  [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  EXPECT_FALSE(controller_.rendererCommand.visible());
}

TEST_F(MozcImkInputControllerTest,
       PreLiveReadingKeepsRendererVisibleWhileSuggestionIsSuppressed) {
  controller_.useLiveConversionForTest = true;

  commands::Output output;
  output.set_pre_live_conversion_reading(true);

  commands::Preedit *preedit = output.mutable_preedit();
  preedit->set_cursor(1);
  commands::Preedit::Segment *segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_key("あ");
  segment->set_value("あ");
  segment->set_value_length(1);

  commands::CandidateWindow *candidate_window =
      output.mutable_candidate_window();
  candidate_window->set_category(commands::SUGGESTION);
  candidate_window->set_size(1);
  commands::CandidateWindow::Candidate *candidate =
      candidate_window->add_candidate();
  candidate->set_index(0);
  candidate->set_value("ありがとう");

  mock_client_.expectedCursor = NSMakeRect(50, 50, 1, 10);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(50, 718)]};

  [controller_ updateCandidates:&output];
  [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

  const commands::RendererCommand &renderer_command =
      controller_.rendererCommand;
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  EXPECT_TRUE(renderer_command.visible());
  EXPECT_TRUE(renderer_command.output().pre_live_conversion_reading());
  EXPECT_FALSE(renderer_command.output().live_conversion());
  EXPECT_FALSE(renderer_command.output().has_candidate_window());
  EXPECT_EQ(mock_client_.lastCharacterIndex, 0);
  EXPECT_TRUE(renderer_command.has_ruby_preedit_rectangle());
}

TEST_F(MozcImkInputControllerTest,
       ShowFocusedConversionCandidateWindowWhileLiveConversionEnabled) {
  controller_.useLiveConversionForTest = true;

  commands::Output output;
  commands::CandidateWindow *candidate_window = output.mutable_candidate_window();
  candidate_window->set_category(commands::CONVERSION);
  candidate_window->set_focused_index(0);
  candidate_window->set_size(1);
  commands::CandidateWindow::Candidate *candidate = candidate_window->add_candidate();
  candidate->set_index(0);
  candidate->set_value("abc");

  mock_client_.expectedCursor = NSMakeRect(50, 50, 1, 10);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(50, 718)]};

  [controller_ updateCandidates:&output];
  [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  EXPECT_TRUE(controller_.rendererCommand.visible());
}

TEST_F(MozcImkInputControllerTest,
       TabShowsPredictionCandidateWindowDuringLiveConversion) {
  controller_.mode = commands::HIRAGANA;
  controller_.useLiveConversionForTest = true;

  commands::Output output;
  output.set_consumed(true);

  commands::CandidateWindow *candidate_window =
      output.mutable_candidate_window();
  candidate_window->set_category(commands::PREDICTION);
  candidate_window->set_focused_index(0);
  candidate_window->set_size(2);

  commands::CandidateWindow::Candidate *candidate =
      candidate_window->add_candidate();
  candidate->set_index(0);
  candidate->set_value("ありがとう");

  candidate = candidate_window->add_candidate();
  candidate->set_index(1);
  candidate->set_value("ありがたい");

  mock_client_.expectedCursor = NSMakeRect(50, 50, 1, 10);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(50, 718)]};

  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
      .WillOnce(DoAll(SetArgPointee<2>(output), Return(true)));

  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));

  [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

  EXPECT_TRUE(controller_.rendererCommand.visible());
  EXPECT_EQ(controller_.rendererCommand.output().candidate_window().category(),
            commands::PREDICTION);
  EXPECT_EQ(
      controller_.rendererCommand.output().candidate_window().focused_index(),
      0);
}

TEST_F(MozcImkInputControllerTest,
       DownKeepsFocusedPredictionWindowVisibleDuringLiveConversion) {
  controller_.mode = commands::HIRAGANA;
  controller_.useLiveConversionForTest = true;

  commands::Output output;
  output.set_consumed(true);

  commands::CandidateWindow *candidate_window =
      output.mutable_candidate_window();
  candidate_window->set_category(commands::PREDICTION);
  candidate_window->set_focused_index(1);
  candidate_window->set_size(2);

  commands::CandidateWindow::Candidate *candidate =
      candidate_window->add_candidate();
  candidate->set_index(0);
  candidate->set_value("abc");

  candidate = candidate_window->add_candidate();
  candidate->set_index(1);
  candidate->set_value("def");

  mock_client_.expectedCursor = NSMakeRect(50, 50, 1, 10);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(50, 718)]};

  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::DOWN), _, NotNull()))
      .WillOnce(DoAll(SetArgPointee<2>(output), Return(true)));

  EXPECT_TRUE(SendKeyEvent(kVK_DownArrow, controller_, mock_client_));

  [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

  EXPECT_TRUE(controller_.rendererCommand.visible());
  EXPECT_EQ(
      controller_.rendererCommand.output().candidate_window().focused_index(),
      1);
}
TEST_F(MozcImkInputControllerTest, UpdateCandidatesForLiveConversionWithoutCandidateWindow) {
  commands::Output output;
  output.set_live_conversion(true);

  commands::Preedit *preedit = output.mutable_preedit();
  preedit->set_cursor(2);
  commands::Preedit::Segment *segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_key("あい");
  segment->set_value("愛");
  segment->set_value_length(1);

  mock_client_.expectedCursor = NSMakeRect(50, 50, 1, 10);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(50, 718)]};

  [controller_ updateCandidates:&output];
  [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

  const commands::RendererCommand &rendererCommand = controller_.rendererCommand;
  EXPECT_GE([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], 2);
  EXPECT_EQ(mock_client_.lastCharacterIndex, 0);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  EXPECT_TRUE(rendererCommand.visible());
  EXPECT_EQ(rendererCommand.output().preedit().cursor(), 2);

  const commands::RendererCommand::Rectangle &preedit_rectangle =
      rendererCommand.preedit_rectangle();
  EXPECT_EQ(preedit_rectangle.left(), 50);
  EXPECT_EQ(preedit_rectangle.top(), 708);
  EXPECT_EQ(preedit_rectangle.right(), 51);
  EXPECT_EQ(preedit_rectangle.bottom(), 718);
}

TEST_F(
    MozcImkInputControllerTest,
    LiveConversionSuggestionUsesCandidateWindowPosition) {
  commands::Output output;
  output.set_live_conversion(true);

  commands::Preedit *preedit = output.mutable_preedit();
  preedit->set_cursor(4);

  commands::Preedit::Segment *segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_key("こうほひょうじ");
  segment->set_value("候補表示");
  segment->set_value_length(4);

  commands::CandidateWindow *candidate_window =
      output.mutable_candidate_window();
  candidate_window->set_category(commands::SUGGESTION);
  candidate_window->set_position(1);
  candidate_window->set_size(1);

  commands::CandidateWindow::Candidate *candidate =
      candidate_window->add_candidate();
  candidate->set_index(0);
  candidate->set_value("候補表示");

  mock_client_.expectedCursor = NSMakeRect(50, 50, 1, 10);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" :
            [NSValue valueWithPoint:NSMakePoint(50, 718)]};

  [controller_ updateComposedString:preedit liveConversion:true];
  [controller_ updateCandidates:&output];

  [controller_ delayedUpdateCandidates];
  [controller_ delayedUpdateCandidates];

  EXPECT_EQ(
      [mock_client_
          getCounter:"attributesForCharacterIndex:lineHeightRectangle:"],
      4);
  EXPECT_EQ(
      [mock_client_ getCounter:"attributesForCharacterIndex:1"], 2);
  EXPECT_EQ(
      [mock_client_ getCounter:"attributesForCharacterIndex:0"], 2);

  // Candidate geometry is queried at index 1. Ruby geometry is queried
  // independently at composition index 0.
  EXPECT_EQ(mock_client_.lastCharacterIndex, 0);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  EXPECT_TRUE(controller_.rendererCommand.visible());

  ASSERT_TRUE(controller_.rendererCommand.has_preedit_rectangle());
  ASSERT_TRUE(controller_.rendererCommand.has_ruby_preedit_rectangle());

  EXPECT_EQ(controller_.rendererCommand.preedit_rectangle().left(), 50);
  EXPECT_EQ(controller_.rendererCommand.preedit_rectangle().top(), 708);
  EXPECT_EQ(controller_.rendererCommand.preedit_rectangle().right(), 51);
  EXPECT_EQ(controller_.rendererCommand.preedit_rectangle().bottom(), 718);

  EXPECT_EQ(
      controller_.rendererCommand.ruby_preedit_rectangle().left(), 50);
  EXPECT_EQ(
      controller_.rendererCommand.ruby_preedit_rectangle().top(), 708);
  EXPECT_EQ(
      controller_.rendererCommand.ruby_preedit_rectangle().right(), 51);
  EXPECT_EQ(
      controller_.rendererCommand.ruby_preedit_rectangle().bottom(), 718);
}

TEST_F(MozcImkInputControllerTest, LiveConversionRecalculatesRendererPosition) {
  commands::Output output;
  output.set_live_conversion(true);

  commands::Preedit *preedit = output.mutable_preedit();
  preedit->set_cursor(1);
  commands::Preedit::Segment *segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  segment->set_key("か");
  segment->set_value("蚊");
  segment->set_value_length(1);

  mock_client_.expectedCursor = NSMakeRect(50, 50, 1, 10);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(50, 718)]};
  [controller_ updateCandidates:&output];
  [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

  EXPECT_GE([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], 2);
  EXPECT_TRUE(controller_.rendererCommand.visible());
  EXPECT_EQ(controller_.rendererCommand.preedit_rectangle().left(), 50);

  mock_client_.expectedCursor = NSMakeRect(70, 50, 1, 10);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(70, 718)]};
  [controller_ updateCandidates:&output];
  [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

  EXPECT_GE([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], 4);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 2);
  EXPECT_TRUE(controller_.rendererCommand.visible());
  EXPECT_EQ(controller_.rendererCommand.preedit_rectangle().left(), 70);
  EXPECT_EQ(controller_.rendererCommand.preedit_rectangle().right(), 71);
}

namespace {
commands::Output LayoutOutput(bool live) {
  commands::Output output;
  output.set_consumed(true);
  output.set_live_conversion(live);
  auto *preedit = output.mutable_preedit();
  preedit->set_cursor(2);
  auto *segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_key("つちよしやま");
  segment->set_value("𠮷山");
  segment->set_value_length(2);
  auto *window = output.mutable_candidate_window();
  window->set_position(1);
  window->set_category(live ? commands::SUGGESTION : commands::CONVERSION);
  if (!live) window->set_focused_index(0);
  window->set_size(1);
  auto *item = window->add_candidate();
  item->set_index(0);
  item->set_value("山");
  return output;
}

void MoveMockAnchor(MockClient *client, int x, int y) {
  client.expectedCursor = NSMakeRect(x, 768 - y, 1, 16);
  client.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(x, y)]};
}

void ConfirmLayout(MozcImkInputController *controller) {
  [controller delayedUpdateCandidates];
  [controller delayedUpdateCandidates];
}
}  // namespace

TEST_F(MozcImkInputControllerTest, LayoutContradictoryInlineHints) {
  auto output = LayoutOutput(false);
  auto *segment = output.mutable_preedit()->mutable_segment(0);
  segment->set_value("あああ");
  segment->set_value_length(3);
  segment->set_key("あああ");
  output.mutable_preedit()->set_cursor(3);
  output.mutable_candidate_window()->set_position(0);
  mock_client_.expectedRange = NSMakeRange(38, 3);
  mock_client_.invalidActualRange = YES;
  MoveMockAnchor(mock_client_, 1070, 598);
  mock_client_.tailAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(330, 598)]};
  EXPECT_CALL(*mock_mozc_client_, SendCommandWithContext(_, _, _)).Times(0);
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = mock_renderer_->CalledCommand();
  EXPECT_EQ(cmd.preedit_rectangle().left(), 1070);
  EXPECT_EQ(cmd.preedit_rectangle().top(), 550);
  EXPECT_EQ(cmd.preedit_rectangle().bottom(), 630);
  EXPECT_FALSE(cmd.has_conversion_status_preedit_bounds());
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:2"], 2);
  ConfirmLayout(controller_);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:2"], 2);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  EXPECT_EQ([mock_client_ getCounter:"setMarkedText:selectionRange:replacementRange:"], 1);
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:2"], 2);
  EXPECT_EQ(cmd.preedit_rectangle().bottom(), 630);
  // The very same composition becomes measurable. The range takes priority.
  mock_client_.invalidActualRange = NO;
  ConfirmLayout(controller_);
  EXPECT_EQ(cmd.preedit_rectangle().left(), 380);
  EXPECT_EQ(cmd.preedit_rectangle().bottom() - cmd.preedit_rectangle().top(), 16);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:2"], 2);
}

TEST_F(MozcImkInputControllerTest, LayoutUsesMeasuredInlineDescentWithoutDocument) {
  auto output = LayoutOutput(false);
  auto *seg = output.mutable_preedit()->mutable_segment(0);
  seg->set_value("あああ");
  seg->set_value_length(3);
  seg->set_key("あああ");
  output.mutable_preedit()->set_cursor(3);
  output.mutable_candidate_window()->set_position(0);
  mock_client_.expectedRange = NSMakeRange(38, 3);
  mock_client_.invalidActualRange = YES;
  MoveMockAnchor(mock_client_, 1070, 566);
  mock_client_.tailAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(330, 598)]};
  EXPECT_CALL(*mock_mozc_client_, SendCommandWithContext(_, _, _)).Times(0);
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = mock_renderer_->CalledCommand();
  EXPECT_EQ(cmd.preedit_rectangle().top(), 550);
  EXPECT_EQ(cmd.preedit_rectangle().bottom(), 598);
  EXPECT_FALSE(cmd.has_conversion_status_preedit_bounds());
  MoveMockAnchor(mock_client_, 1070, 602);
  mock_client_.tailAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(330, 634)]};
  ConfirmLayout(controller_);
  EXPECT_EQ(cmd.preedit_rectangle().top(), 586);
  EXPECT_EQ(cmd.preedit_rectangle().bottom(), 634);
  EXPECT_EQ([mock_client_ getCounter:"setMarkedText:selectionRange:replacementRange:"], 1);
}

TEST_F(MozcImkInputControllerTest, LayoutTailCannotPublishAfterReentrantClear) {
  auto output = LayoutOutput(false);
  auto *segment = output.mutable_preedit()->mutable_segment(0);
  segment->set_value("あああ");
  segment->set_value_length(3);
  output.mutable_candidate_window()->set_position(0);
  mock_client_.expectedRange = NSMakeRange(38, 3);
  mock_client_.invalidActualRange = YES;
  MoveMockAnchor(mock_client_, 1070, 598);
  mock_client_.clearOnTail = controller_;
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:2"], 1);
  EXPECT_FALSE(controller_.rendererCommand.visible());
  EXPECT_FALSE(mock_renderer_->CalledCommand().visible());
}

TEST_F(MozcImkInputControllerTest, LayoutTimerTracksWithoutKeysOrNewOutput) {
  auto output = LayoutOutput(false);
  MoveMockAnchor(mock_client_, 50, 718);
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_mozc_client_, TestSendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_mozc_client_, SendCommandWithContext(_, _, _)).Times(0);
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  ASSERT_TRUE(mock_renderer_->CalledCommand().visible());
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  MoveMockAnchor(mock_client_, 370, 510);
  // No further updateCandidates, synthetic key or manual tick. Exercise
  // the real run loop with a deadline, stopping as soon as it follows.
  NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:2];
  while (mock_renderer_->counter_ExecCommand() == 1 && deadline.timeIntervalSinceNow > 0) {
    [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
                           beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
  }
  const auto &cmd = mock_renderer_->CalledCommand();
  ASSERT_EQ(mock_renderer_->counter_ExecCommand(), 2);
  EXPECT_EQ(cmd.preedit_rectangle().left(), 370);
  EXPECT_EQ(cmd.preedit_rectangle().bottom(), 510);
  EXPECT_EQ(cmd.output().SerializePartialAsString(), output.SerializePartialAsString());
  EXPECT_EQ([mock_client_ getCounter:"setMarkedText:selectionRange:replacementRange:"], 1);
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 0);
  // This client has no marked range, so no speculative document rect is read.
  EXPECT_GT([mock_client_ getCounter:"markedRange"], 0);
  EXPECT_EQ([mock_client_ getCounter:"firstRectForCharacterRange:"], 0);
}

TEST_F(MozcImkInputControllerTest, LayoutUsesSeparateUtf16RubyAndCandidateAnchors) {
  auto output = LayoutOutput(true);
  MoveMockAnchor(mock_client_, 80, 100);
  mock_client_.startAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(10, 100)]};
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:2"], 2);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:1"], 0);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:0"], 2);
  EXPECT_EQ(controller_.rendererCommand.preedit_rectangle().left(), 80);
  EXPECT_EQ(controller_.rendererCommand.ruby_preedit_rectangle().left(), 10);
  mock_client_.startAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(-300, 60)]};
  ConfirmLayout(controller_);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 2);
  EXPECT_EQ(controller_.rendererCommand.ruby_preedit_rectangle().left(), -300);
  EXPECT_EQ(controller_.rendererCommand.preedit_rectangle().left(), 80);
}

TEST_F(MozcImkInputControllerTest, LayoutRejectsTransientAndRecovers) {
  auto output = LayoutOutput(true);
  MoveMockAnchor(mock_client_, 80, 100);
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  MoveMockAnchor(mock_client_, 0, 0);
  [controller_ delayedUpdateCandidates];
  MoveMockAnchor(mock_client_, 80, 100);
  ConfirmLayout(controller_);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  mock_client_.throwOnLayout = YES;
  ConfirmLayout(controller_);
  EXPECT_TRUE(mock_renderer_->CalledCommand().visible());
  [controller_ delayedUpdateCandidates];
  EXPECT_FALSE(mock_renderer_->CalledCommand().visible());
  mock_client_.throwOnLayout = NO;
  mock_client_.expectedCursor = NSZeroRect;
  ConfirmLayout(controller_);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 2);
  MoveMockAnchor(mock_client_, 130, 240);
  ConfirmLayout(controller_);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 3);
  EXPECT_EQ(mock_renderer_->CalledCommand().preedit_rectangle().left(), 130);
}

TEST_F(MozcImkInputControllerTest, LayoutRetiresOldFocusAndStaleTimer) {
  auto output = LayoutOutput(true);
  MoveMockAnchor(mock_client_, 80, 100);
  [controller_ processOutput:&output client:mock_client_];
  [controller_ delayedUpdateCandidates];
  [controller_ deactivateServer:mock_client_];
  [controller_ activateServer:mock_client_];
  const int count = mock_renderer_->counter_ExecCommand();
  ConfirmLayout(controller_);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), count);
  EXPECT_FALSE(controller_.rendererCommand.visible());
  EXPECT_FALSE(controller_.rendererCommand.has_output());
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  ASSERT_TRUE(controller_.rendererCommand.visible());
  controller_.imkClientForTest = [[MockClient alloc] init];
  [controller_ delayedUpdateCandidates];
  EXPECT_FALSE(controller_.rendererCommand.visible());
  EXPECT_EQ([(MockClient *)controller_.imkClientForTest
      getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], 0);
}

TEST_F(MozcImkInputControllerTest, LayoutReentrantClearCannotResurrectWindows) {
  auto output = LayoutOutput(true);
  MoveMockAnchor(mock_client_, 80, 100);
  [controller_ processOutput:&output client:mock_client_];
  [controller_ delayedUpdateCandidates];
  mock_client_.clearOnLayout = controller_;
  [controller_ delayedUpdateCandidates];
  ConfirmLayout(controller_);
  EXPECT_FALSE(mock_renderer_->CalledCommand().visible());
  EXPECT_FALSE(controller_.rendererCommand.has_output());
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
}

TEST_F(MozcImkInputControllerTest, LayoutCoalescesAndObeysSecureInput) {
  auto output = LayoutOutput(true);
  MoveMockAnchor(mock_client_, 80, 100);
  [controller_ processOutput:&output client:mock_client_];
  output.set_zenz_live_correction_applied(true);
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  EXPECT_TRUE(mock_renderer_->CalledCommand().output().zenz_live_correction_applied());
  const int before = [mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"];
  controller_.secureEventInputStateForTest = 1;
  ConfirmLayout(controller_);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], before);
  EXPECT_FALSE(controller_.rendererCommand.visible());
}

TEST_F(MozcImkInputControllerTest, LayoutDisabledOverlaysStopProbes) {
  config::Config settings;
  settings.set_show_live_conversion_ruby_window(false);
  settings.set_show_conversion_status_indicator(false);
  EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
      .WillOnce(DoAll(SetArgPointee<0>(settings), Return(true)));
  [controller_ handleConfig];
  auto output = LayoutOutput(true);
  output.clear_candidate_window();
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], 0);
  EXPECT_FALSE(controller_.rendererCommand.visible());
}

TEST_F(MozcImkInputControllerTest, LayoutFollowsRangeWithFrozenAttributesWithoutKeys) {
  auto output = LayoutOutput(false);
  MoveMockAnchor(mock_client_, 50, 718);
  mock_client_.expectedRange = NSMakeRange(10, 3);
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_mozc_client_, TestSendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_mozc_client_, SendCommandWithContext(_, _, _)).Times(0);
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = mock_renderer_->CalledCommand();
  ASSERT_TRUE(cmd.visible());
  ASSERT_EQ(cmd.preedit_rectangle().left(), 120);
  ASSERT_TRUE(NSEqualRanges(mock_client_.lastAnchorRequest, NSMakeRange(12, 1)));
  const int top = cmd.preedit_rectangle().top();
  const int attrs = [mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"];
  const int sent = mock_renderer_->counter_ExecCommand();
  mock_client_.rangeTranslation = NSMakePoint(90, 24);
  NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:2];
  while (mock_renderer_->counter_ExecCommand() == sent && deadline.timeIntervalSinceNow > 0) {
    [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
                           beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
  }
  ASSERT_EQ(cmd.preedit_rectangle().left(), 210);
  EXPECT_EQ(cmd.preedit_rectangle().top(), top - 24);
  mock_client_.rangeTranslation = NSMakePoint(90, -21);
  ConfirmLayout(controller_);
  EXPECT_EQ(cmd.preedit_rectangle().top(), top + 21);
  mock_client_.rangeTranslation = NSMakePoint(142, -42);
  ConfirmLayout(controller_);
  EXPECT_EQ(cmd.preedit_rectangle().left(), 262);
  EXPECT_EQ(cmd.preedit_rectangle().top(), top + 42);
  ConfirmLayout(controller_);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), sent + 3);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], attrs);
  EXPECT_EQ([mock_client_ getCounter:"setMarkedText:selectionRange:replacementRange:"], 1);
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 0);
  EXPECT_EQ(cmd.output().SerializePartialAsString(), output.SerializePartialAsString());
}

TEST_F(MozcImkInputControllerTest, LayoutRangeRubyWrapUsesWholeSurrogate) {
  auto output = LayoutOutput(true);
  MoveMockAnchor(mock_client_, 50, 718);
  mock_client_.expectedRange = NSMakeRange(10, 3);
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = mock_renderer_->CalledCommand();
  ASSERT_TRUE(cmd.has_ruby_preedit_rectangle());
  EXPECT_EQ(cmd.ruby_preedit_rectangle().left(), 100);
  EXPECT_EQ(cmd.preedit_rectangle().left(), 120);
  mock_client_.startTranslation = NSMakePoint(-75, 18);
  ConfirmLayout(controller_);
  EXPECT_TRUE(NSEqualRanges(mock_client_.lastAnchorRequest, NSMakeRange(10, 2)));
  EXPECT_EQ(cmd.ruby_preedit_rectangle().left(), 25);
  EXPECT_EQ(cmd.ruby_preedit_rectangle().top(), cmd.preedit_rectangle().top() - 18);
  EXPECT_EQ(cmd.preedit_rectangle().left(), 120);
}

TEST_F(MozcImkInputControllerTest, LayoutTransientRangeAndDifferentMarkedLocation) {
  auto output = LayoutOutput(false);
  MoveMockAnchor(mock_client_, 50, 718);
  mock_client_.expectedRange = NSMakeRange(10, 3);
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = mock_renderer_->CalledCommand();
  ASSERT_EQ(cmd.preedit_rectangle().left(), 120);
  mock_client_.rangeTranslation = NSMakePoint(1000, 10);
  [controller_ delayedUpdateCandidates];
  mock_client_.rangeTranslation = NSZeroPoint;
  [controller_ delayedUpdateCandidates];
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  mock_client_.throwOnRange = YES;
  ConfirmLayout(controller_);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  mock_client_.throwOnRange = NO;
  [controller_ delayedUpdateCandidates];
  const int reads = [mock_client_ getCounter:"firstRectForCharacterRange:"];
  mock_client_.expectedRange = NSMakeRange(20, 3);
  ConfirmLayout(controller_);
  [controller_ delayedUpdateCandidates];
  EXPECT_FALSE(cmd.visible());
  EXPECT_EQ([mock_client_ getCounter:"firstRectForCharacterRange:"], reads);
  [controller_ updateCandidates:&output];
  ConfirmLayout(controller_);
  EXPECT_TRUE(cmd.visible());
  EXPECT_EQ(cmd.preedit_rectangle().left(), 220);
}

TEST_F(MozcImkInputControllerTest, LayoutRangeReentryCannotPublishOldOutput) {
  auto output = LayoutOutput(true);
  MoveMockAnchor(mock_client_, 50, 718);
  mock_client_.expectedRange = NSMakeRange(10, 3);
  [controller_ processOutput:&output client:mock_client_];
  mock_client_.clearOnRange = controller_;
  ConfirmLayout(controller_);
  EXPECT_EQ([mock_client_ getCounter:"firstRectForCharacterRange:"], 1);
  EXPECT_FALSE(mock_renderer_->CalledCommand().visible());
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
}

TEST_F(MozcImkInputControllerTest, LayoutUnsupportedRangeFallsBackAndRecovers) {
  auto output = LayoutOutput(false);
  MoveMockAnchor(mock_client_, 50, 718);
  mock_client_.expectedRange = NSMakeRange(10, 3);
  mock_client_.invalidActualRange = YES;
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  EXPECT_EQ(controller_.rendererCommand.preedit_rectangle().left(), 50);
  mock_client_.invalidActualRange = NO;
  mock_client_.throwOnLayout = YES;
  ConfirmLayout(controller_);
  EXPECT_EQ(controller_.rendererCommand.preedit_rectangle().left(), 120);
}

TEST_F(MozcImkInputControllerTest, LayoutAlignsUpperEdgeOnceAndFollowsFrozenAttributes) {
  auto output = LayoutOutput(true);
  mock_client_.expectedRange = NSMakeRange(10, 3);
  mock_client_.expectedCursor = NSMakeRect(120, 584, 1, 16);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(120, -584)]};
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = controller_.rendererCommand;
  ASSERT_TRUE(cmd.has_preedit_rectangle());
  EXPECT_EQ(cmd.preedit_rectangle().top(), -600);
  EXPECT_EQ(cmd.preedit_rectangle().bottom(), -584);
  EXPECT_EQ(cmd.ruby_preedit_rectangle().bottom(), -584);
  ASSERT_TRUE(cmd.has_conversion_status_preedit_bounds());
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().top(), -600);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().bottom(), -584);
  const int attrs = [mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"];
  mock_client_.rangeTranslation = NSMakePoint(90, 24);
  ConfirmLayout(controller_);
  EXPECT_EQ(cmd.preedit_rectangle().left(), 210);
  EXPECT_EQ(cmd.preedit_rectangle().bottom(), -608);
  EXPECT_EQ(cmd.ruby_preedit_rectangle().bottom(), -608);
  EXPECT_EQ([mock_client_ getCounter:"attributesForCharacterIndex:lineHeightRectangle:"], attrs);
  mock_client_.throwOnRange = YES;
  ConfirmLayout(controller_);
  [controller_ delayedUpdateCandidates];
  EXPECT_FALSE(cmd.visible());
  mock_client_.throwOnRange = NO;
  ConfirmLayout(controller_);
  EXPECT_EQ(cmd.preedit_rectangle().bottom(), -608);
}

TEST_F(MozcImkInputControllerTest, FollowingRubyAloneUsesWrappedBounds) {
  config::Config settings;
  settings.set_show_live_conversion_ruby_window(true);
  settings.set_show_conversion_status_indicator(false);
  EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
      .WillOnce(DoAll(SetArgPointee<0>(settings), Return(true)));
  [controller_ handleConfig];
  auto output = LayoutOutput(true);
  output.clear_candidate_window();
  mock_client_.expectedRange = NSMakeRange(10, 3);
  MoveMockAnchor(mock_client_, 100, -600);
  mock_client_.splitAfterPair = YES;
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = controller_.rendererCommand;
  ASSERT_TRUE(cmd.has_ruby_preedit_rectangle());
  ASSERT_TRUE(cmd.has_conversion_status_preedit_bounds());
  const auto &bounds = cmd.conversion_status_preedit_bounds();
  EXPECT_EQ(bounds.bottom() - bounds.top(), 32);
  EXPECT_EQ(cmd.ruby_preedit_rectangle().top(), bounds.top());
}

TEST_F(MozcImkInputControllerTest, FixedRubyAloneSkipsWrappedBounds) {
  config::Config settings;
  settings.set_show_live_conversion_ruby_window(true);
  settings.set_ruby_window_placement_mode(config::Config::RUBY_WINDOW_FIXED_SCREEN);
  settings.set_show_conversion_status_indicator(false);
  EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
      .WillOnce(DoAll(SetArgPointee<0>(settings), Return(true)));
  [controller_ handleConfig];
  auto output = LayoutOutput(true);
  output.clear_candidate_window();
  mock_client_.expectedRange = NSMakeRange(10, 3);
  MoveMockAnchor(mock_client_, 100, -600);
  mock_client_.splitAfterPair = YES;
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = controller_.rendererCommand;
  ASSERT_TRUE(cmd.has_ruby_preedit_rectangle());
  EXPECT_FALSE(cmd.has_conversion_status_preedit_bounds());
}

TEST_F(MozcImkInputControllerTest, LayoutOrdinaryLowerEdgeAndWrappedBoundsWithoutIndicator) {
  config::Config settings;
  settings.set_show_conversion_status_indicator(false);
  EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
      .WillOnce(DoAll(SetArgPointee<0>(settings), Return(true)));
  [controller_ handleConfig];
  auto output = LayoutOutput(false);
  output.mutable_candidate_window()->set_position(0);
  mock_client_.expectedRange = NSMakeRange(10, 3);
  mock_client_.expectedCursor = NSMakeRect(100, 600, 1, 16);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(100, -600)]};
  mock_client_.splitAfterPair = YES;
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = controller_.rendererCommand;
  EXPECT_EQ(cmd.preedit_rectangle().top(), -616);
  EXPECT_EQ(cmd.preedit_rectangle().bottom(), -600);
  ASSERT_TRUE(cmd.has_conversion_status_preedit_bounds());
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().top(), -616);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().bottom(), -584);
  mock_client_.rangeTranslation = NSMakePoint(0, 16);
  ConfirmLayout(controller_);
  // The frozen attribute now looks like a one-line offset.
  EXPECT_EQ(cmd.preedit_rectangle().bottom(), -616);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().bottom(), -600);
}

TEST_F(MozcImkInputControllerTest, VerticalColumnSharesOriginWithGlyphAndTracksMotion) {
  auto output = LayoutOutput(true);
  output.mutable_candidate_window()->set_position(0);
  mock_client_.expectedRange = NSMakeRange(10, 3);
  mock_client_.verticalRects = YES;
  mock_client_.expectedCursor = NSMakeRect(95, 350, 20, 1);
  mock_client_.expectedAttributes = @{
    IMKTextOrientationName : @(NO),
    @"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(115, -350)],
  };
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = controller_.rendererCommand;
  ASSERT_TRUE(cmd.has_preedit_rectangle());
  EXPECT_EQ(cmd.preedit_rectangle().top(), -600);
  EXPECT_EQ(cmd.ruby_preedit_rectangle().top(), -600);
  ASSERT_TRUE(cmd.has_conversion_status_preedit_bounds());
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().top(), -600);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().bottom(), -568);
  const int reads = [mock_client_ getCounter:"firstRectForCharacterRange:"];
  mock_client_.rangeTranslation = NSMakePoint(90, 24);
  ConfirmLayout(controller_);
  EXPECT_EQ(cmd.preedit_rectangle().left(), 190);
  EXPECT_EQ(cmd.preedit_rectangle().top(), -624);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().bottom(), -592);
  EXPECT_EQ([mock_client_ getCounter:"firstRectForCharacterRange:"], reads + 3);
  mock_client_.rejectColumn = YES;
  mock_client_.rangeTranslation = NSMakePoint(-20, 5);
  ConfirmLayout(controller_);
  EXPECT_EQ(cmd.preedit_rectangle().top(), -605);
  EXPECT_FALSE(cmd.has_conversion_status_preedit_bounds());
}

TEST_F(MozcImkInputControllerTest, VerticalLowerEdgeAndNoDuplicateFirstFragment) {
  auto output = LayoutOutput(false);
  output.mutable_candidate_window()->set_position(0);
  mock_client_.expectedRange = NSMakeRange(10, 3);
  mock_client_.verticalRects = YES;
  mock_client_.lowerOrigin = YES;
  mock_client_.expectedCursor = NSMakeRect(20, 100, 20, 1);
  mock_client_.expectedAttributes = @{IMKTextOrientationName : @(NO)};
  [controller_ processOutput:&output client:mock_client_];
  const int reads = [mock_client_ getCounter:"firstRectForCharacterRange:"];
  ConfirmLayout(controller_);
  const auto &cmd = controller_.rendererCommand;
  ASSERT_TRUE(cmd.has_conversion_status_preedit_bounds());
  EXPECT_EQ(cmd.preedit_rectangle().top(), -600);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().top(), -600);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().bottom(), -568);
  EXPECT_EQ([mock_client_ getCounter:"firstRectForCharacterRange:"], reads + 4);
}

TEST_F(MozcImkInputControllerTest, LongerVerticalFragmentSupersedesSingleCaretHint) {
  auto single = LayoutOutput(false);
  single.mutable_candidate_window()->set_position(0);
  single.mutable_preedit()->set_cursor(1);
  single.mutable_preedit()->mutable_segment(0)->set_value("𠮷");
  single.mutable_preedit()->mutable_segment(0)->set_value_length(1);
  mock_client_.expectedRange = NSMakeRange(10, 2);
  mock_client_.verticalRects = YES;
  mock_client_.lowerOrigin = YES;
  mock_client_.expectedCursor = NSMakeRect(100, 600, 20, 0);
  mock_client_.expectedAttributes = @{
    IMKTextOrientationName : @(NO),
    @"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(100, -600)],
  };
  [controller_ processOutput:&single client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = controller_.rendererCommand;
  ASSERT_TRUE(cmd.has_preedit_rectangle());
  EXPECT_EQ(cmd.preedit_rectangle().top(), -600);

  // The single glyph was returned from the lower edge. A longer output
  // from the same start now supplies two consistent upper-edge ranges.
  auto longer = LayoutOutput(false);
  longer.mutable_candidate_window()->set_position(0);
  mock_client_.expectedRange = NSMakeRange(10, 3);
  mock_client_.lowerOrigin = NO;
  [controller_ processOutput:&longer client:mock_client_];
  ConfirmLayout(controller_);
  EXPECT_EQ(cmd.preedit_rectangle().top(), -600);
  ASSERT_TRUE(cmd.has_conversion_status_preedit_bounds());
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().top(), -600);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().bottom(), -568);
}

TEST_F(MozcImkInputControllerTest, LayoutCompleteBoundsAndInvalidActualRange) {
  config::Config settings;
  settings.set_show_conversion_status_indicator(true);
  EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
      .WillOnce(DoAll(SetArgPointee<0>(settings), Return(true)));
  [controller_ handleConfig];
  auto output = LayoutOutput(true);
  mock_client_.expectedRange = NSMakeRange(10, 3);
  MoveMockAnchor(mock_client_, 80, 100);
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  const auto &cmd = controller_.rendererCommand;
  ASSERT_TRUE(cmd.has_conversion_status_preedit_bounds());
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().left(), 100);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().right(), 130);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().top(), cmd.preedit_rectangle().top());
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().bottom(), cmd.preedit_rectangle().bottom());
  const int original_top = cmd.conversion_status_preedit_bounds().top();
  mock_client_.rangeTranslation = NSMakePoint(52, -21);
  ConfirmLayout(controller_);
  EXPECT_EQ(cmd.preedit_rectangle().left(), 172);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().left(), 152);
  EXPECT_EQ(cmd.conversion_status_preedit_bounds().top(), original_top + 21);
  mock_client_.invalidActualRange = YES;
  MoveMockAnchor(mock_client_, 120, 100);
  ConfirmLayout(controller_);
  EXPECT_TRUE(cmd.visible());
  EXPECT_EQ(cmd.preedit_rectangle().left(), 172);
  [controller_ delayedUpdateCandidates];
  EXPECT_FALSE(cmd.visible());
  EXPECT_FALSE(cmd.has_conversion_status_preedit_bounds());
  mock_client_.invalidActualRange = NO;
  ConfirmLayout(controller_);
  EXPECT_TRUE(cmd.visible());
  EXPECT_EQ(cmd.preedit_rectangle().left(), 172);
}

TEST_F(MozcImkInputControllerTest, LayoutOldOwnerCannotHideTheNewOwner) {
  [controller_ activateServer:mock_client_];
  auto output = LayoutOutput(false);
  MoveMockAnchor(mock_client_, 80, 100);
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  MockClient *second = [[MockClient alloc] init];
  MozcImkInputController *other =
      [[MozcImkInputController alloc] initWithServer:nil delegate:nil client:second];
  auto renderer = std::make_unique<MockRenderer>();
  auto *new_renderer = renderer.get();
  [other setRenderer:std::move(renderer)];
  [other activateServer:second];
  MoveMockAnchor(second, 480, 210);
  [other updateCandidates:&output];
  ConfirmLayout(other);
  ASSERT_TRUE(new_renderer->CalledCommand().visible());
  const int count = mock_renderer_->counter_ExecCommand();
  [controller_ deactivateServer:mock_client_];
  ConfirmLayout(controller_);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), count);
  EXPECT_EQ(new_renderer->counter_ExecCommand(), 1);
  EXPECT_EQ(new_renderer->CalledCommand().preedit_rectangle().left(), 480);
  [other deactivateServer:second];
}

TEST_F(MozcImkInputControllerTest, LayoutStopsOnDirectWithNoMarkedText) {
  auto output = LayoutOutput(false);
  output.clear_preedit();
  controller_.mode = commands::HIRAGANA;
  MoveMockAnchor(mock_client_, 80, 100);
  [controller_ updateCandidates:&output];
  ConfirmLayout(controller_);
  ASSERT_TRUE(mock_renderer_->CalledCommand().visible());
  EXPECT_EQ(mock_client_.lastCharacterIndex, 0);
  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(HasSpecialKey(commands::KeyEvent::OFF), _, NotNull()))
      .WillOnce(Return(true));
  [controller_ switchMode:commands::DIRECT client:mock_client_];
  ConfirmLayout(controller_);
  EXPECT_FALSE(mock_renderer_->CalledCommand().visible());
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 2);
}

TEST_F(MozcImkInputControllerTest, LayoutIdenticalCorrectionPollKeepsMovingAnchor) {
  MoveMockAnchor(mock_client_, 80, 100);
  controller_.secureEventInputStateForTest = 0;
  auto output = LayoutOutput(true);
  output.set_zenz_live_correction_pending(true);
  auto *callback = output.mutable_callback();
  callback->set_delay_millisec(60000);
  auto *cmd = callback->mutable_session_command();
  cmd->set_type(commands::SessionCommand::APPLY_ZENZ_LIVE_CORRECTION);
  cmd->set_live_conversion_generation(7);
  cmd->set_live_conversion_key("つちよしやま");
  const commands::SessionCommand poll(*cmd);
  auto changed = output;
  changed.mutable_candidate_window()->mutable_candidate(0)->set_value("やま");
  auto done = changed;
  done.clear_callback();
  done.set_zenz_live_correction_pending(false);
  EXPECT_CALL(*mock_mozc_client_,
              SendCommandWithContext(Type(commands::SessionCommand::APPLY_ZENZ_LIVE_CORRECTION),
                                     _, NotNull()))
      .WillOnce(DoAll(SetArgPointee<2>(output), Return(true)))
      .WillOnce(DoAll(SetArgPointee<2>(changed), Return(true)))
      .WillOnce(DoAll(SetArgPointee<2>(done), Return(true)));
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  MoveMockAnchor(mock_client_, 130, 120);
  [controller_ delayedUpdateCandidates];
  [controller_ dispatchSessionCommand:&poll client:mock_client_];
  EXPECT_EQ([mock_client_ getCounter:"setMarkedText:selectionRange:replacementRange:"], 1);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 1);
  [controller_ delayedUpdateCandidates];
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 2);
  EXPECT_EQ(mock_renderer_->CalledCommand().preedit_rectangle().left(), 130);
  [controller_ dispatchSessionCommand:&poll client:mock_client_];
  ConfirmLayout(controller_);
  EXPECT_EQ(mock_renderer_->CalledCommand().output().candidate_window().candidate(0).value(), "やま");
  [controller_ dispatchSessionCommand:&poll client:mock_client_];
  ConfirmLayout(controller_);
  EXPECT_FALSE(mock_renderer_->CalledCommand().output().zenz_live_correction_pending());
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 4);
  [controller_ deactivateServer:mock_client_];
}

TEST_F(MozcImkInputControllerTest, LayoutPreservesPendingConversionCallback) {
  MoveMockAnchor(mock_client_, 80, 100);
  auto output = LayoutOutput(true);
  auto *callback = output.mutable_callback();
  callback->set_delay_millisec(10);
  callback->mutable_session_command()->set_type(
      commands::SessionCommand::APPLY_LIVE_CONVERSION);
  auto reply = LayoutOutput(true);
  reply.set_zenz_live_correction_pending(true);
  EXPECT_CALL(*mock_mozc_client_,
              SendCommandWithContext(Type(commands::SessionCommand::APPLY_LIVE_CONVERSION),
                                     _, NotNull()))
      .WillOnce(DoAll(SetArgPointee<2>(reply), Return(true)));
  [controller_ processOutput:&output client:mock_client_];
  ConfirmLayout(controller_);
  MoveMockAnchor(mock_client_, 100, 200);
  ConfirmLayout(controller_);
  ASSERT_EQ(mock_renderer_->counter_ExecCommand(), 2);
  NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:2];
  while (!mock_renderer_->CalledCommand().output().zenz_live_correction_pending() &&
         deadline.timeIntervalSinceNow > 0) {
    [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
                           beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
  }
  EXPECT_TRUE(mock_renderer_->CalledCommand().output().zenz_live_correction_pending());
  EXPECT_EQ(mock_renderer_->CalledCommand().preedit_rectangle().left(), 100);
  EXPECT_EQ(mock_renderer_->counter_ExecCommand(), 3);
}

TEST_F(MozcImkInputControllerTest, DateDirectionBeforeFirstWindow) {
  controller_.mode = commands::HIRAGANA;
  controller_.secureEventInputStateForTest = 0;
  commands::Preedit preedit;
  preedit.set_cursor(3);
  auto *segment = preedit.add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("きょう");
  segment->set_value_length(3);
  [controller_ updateComposedString:&preedit];
  mock_client_.expectedAttributes = @{IMKTextOrientationName : @(NO)};
  commands::Output output;
  output.set_consumed(true);
  commands::Context context;
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&context), SetArgPointee<2>(output),
                      Return(true)));
  ASSERT_TRUE(SendKeyEvent(kVK_Space, controller_, mock_client_));
  EXPECT_TRUE(context.vertical_writing());
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 0);
}

TEST_F(MozcImkInputControllerTest, DateDirectionOnLiveCallback) {
  controller_.secureEventInputStateForTest = 0;
  mock_client_.expectedAttributes = @{IMKTextOrientationName : @(NO)};
  commands::Output marked;
  marked.set_consumed(true);
  auto *preedit = marked.mutable_preedit();
  preedit->set_cursor(3);
  auto *segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("きょう");
  segment->set_value_length(3);
  marked.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::APPLY_LIVE_CONVERSION);
  commands::Context context;
  EXPECT_CALL(*mock_mozc_client_,
              SendCommandWithContext(Type(commands::SessionCommand::APPLY_LIVE_CONVERSION),
                                     _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&context), Return(false)));
  [controller_ processOutput:&marked client:mock_client_];
  EXPECT_TRUE(context.vertical_writing());
  EXPECT_FALSE(context.has_preceding_text());
  EXPECT_FALSE(context.has_following_text());
}

TEST_F(MozcImkInputControllerTest,
       VerticalWritingDirectionPropagatesToRendererAndKeyContext) {
  controller_.mode = commands::HIRAGANA;

  commands::Output output;
  commands::CandidateWindow *candidate_window =
      output.mutable_candidate_window();
  candidate_window->set_focused_index(0);
  candidate_window->set_size(1);
  commands::CandidateWindow::Candidate *candidate =
      candidate_window->add_candidate();
  candidate->set_index(0);
  candidate->set_value("候補");

  mock_client_.expectedCursor = NSMakeRect(50, 50, 10, 1);
  mock_client_.expectedAttributes = @{
    @"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(60, 718)],
    IMKTextOrientationName : @(NO),
  };

  [controller_ updateCandidates:&output];
  [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

  const commands::RendererCommand &renderer_command =
      controller_.rendererCommand;
  ASSERT_TRUE(renderer_command.has_application_info());
  ASSERT_TRUE(
      renderer_command.application_info().has_composition_target());
  ASSERT_TRUE(renderer_command.application_info()
                  .composition_target()
                  .has_vertical_writing());
  EXPECT_TRUE(renderer_command.application_info()
                  .composition_target()
                  .vertical_writing());

  commands::Output send_output;
  send_output.set_consumed(true);
  commands::Context send_context;
  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::LEFT), _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&send_context),
                      SetArgPointee<2>(send_output), Return(true)));

  EXPECT_TRUE(SendKeyEvent(kVK_LeftArrow, controller_, mock_client_));
  EXPECT_TRUE(send_context.vertical_writing());

  [controller_ updateComposedString:nullptr];
  EXPECT_FALSE(renderer_command.application_info()
                   .composition_target()
                   .has_vertical_writing());
}

TEST_F(MozcImkInputControllerTest,
       HorizontalWritingDirectionOverridesGeometryHeuristic) {
  commands::Output output;
  commands::CandidateWindow *candidate_window =
      output.mutable_candidate_window();
  candidate_window->set_focused_index(0);
  candidate_window->set_size(1);
  commands::CandidateWindow::Candidate *candidate =
      candidate_window->add_candidate();
  candidate->set_index(0);
  candidate->set_value("候補");

  // Deliberately use a geometry shape that the historical heuristic would
  // interpret as vertical.  Explicit IMK orientation must win.
  mock_client_.expectedCursor = NSMakeRect(50, 50, 10, 1);
  mock_client_.expectedAttributes = @{
    @"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(60, 718)],
    IMKTextOrientationName : @(YES),
  };

  [controller_ updateCandidates:&output];
  [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

  const commands::RendererCommand &renderer_command =
      controller_.rendererCommand;
  ASSERT_TRUE(renderer_command.has_application_info());
  ASSERT_TRUE(
      renderer_command.application_info().has_composition_target());
  ASSERT_TRUE(renderer_command.application_info()
                  .composition_target()
                  .has_vertical_writing());
  EXPECT_FALSE(renderer_command.application_info()
                   .composition_target()
                   .vertical_writing());
}

TEST_F(MozcImkInputControllerTest,
       MissingWritingDirectionKeepsRendererOrientationUnknown) {
  commands::Output output;
  commands::CandidateWindow *candidate_window =
      output.mutable_candidate_window();
  candidate_window->set_focused_index(0);
  candidate_window->set_size(1);
  commands::CandidateWindow::Candidate *candidate =
      candidate_window->add_candidate();
  candidate->set_index(0);
  candidate->set_value("候補");

  mock_client_.expectedCursor = NSMakeRect(50, 50, 1, 10);
  mock_client_.expectedAttributes =
      @{@"IMKBaseline" : [NSValue valueWithPoint:NSMakePoint(50, 718)]};

  [controller_ updateCandidates:&output];
  [[NSRunLoop currentRunLoop]
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

  const commands::RendererCommand &renderer_command =
      controller_.rendererCommand;
  ASSERT_TRUE(renderer_command.has_application_info());
  if (renderer_command.application_info().has_composition_target()) {
    EXPECT_FALSE(renderer_command.application_info()
                     .composition_target()
                     .has_vertical_writing());
  }
}

TEST_F(MozcImkInputControllerTest, OpenLink) {
  EXPECT_EQ(gOpenURLCount, 0);
  [controller_ openLink:[NSURL URLWithString:@"http://www.example.com/"]];
  // openURL is invoked
  EXPECT_EQ(gOpenURLCount, 1);
  // Change to the unsecure bundle ID
  ResetClientBundleIdentifier(@"com.apple.securityagent");
  // The counter does not change during the initialization
  EXPECT_EQ(gOpenURLCount, 1);
  [controller_ openLink:[NSURL URLWithString:@"http://www.example.com/"]];
  // openURL is not invoked
  EXPECT_EQ(gOpenURLCount, 1);
}

TEST_F(MozcImkInputControllerTest, SwitchModeToDirect) {
  // setup the IME status
  controller_.mode = commands::HIRAGANA;
  commands::Preedit preedit;
  commands::Preedit::Segment *new_segment = preedit.add_segment();
  new_segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  new_segment->set_value("abcdef");
  new_segment->set_value_length(6);
  [controller_ updateComposedString:&preedit];
  commands::Output output;
  output.mutable_result()->set_type(commands::Result::STRING);
  output.mutable_result()->set_value("foo");
  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(HasSpecialKey(commands::KeyEvent::OFF), _, NotNull()))
      .WillOnce(DoAll(SetArgPointee<2>(output), Return(true)));

  [controller_ switchMode:commands::DIRECT client:mock_client_];
  EXPECT_EQ(controller_.mode, commands::DIRECT);
  EXPECT_EQ([mock_client_ getCounter:"insertText:replacementRange:"], 1);
  EXPECT_TRUE([@"foo" isEqualToString:mock_client_.insertedText]);
  EXPECT_EQ([[controller_ composedString:nil] length], 0);
  EXPECT_FALSE(controller_.rendererCommand.visible());
}

TEST_F(MozcImkInputControllerTest, SwitchMode) {
  // When a mode changes from DIRECT, it should invoke "ON" command beforehand.
  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(HasSpecialKey(commands::KeyEvent::ON), _, NotNull()))
      .WillOnce(Return(true));
  commands::SessionCommand actual_command;
  EXPECT_CALL(*mock_mozc_client_, SendCommandWithContext(_, _, NotNull()))
      .Times(2)
      .WillRepeatedly(DoAll(SaveArg<0>(&actual_command), Return(true)));

  controller_.mode = commands::DIRECT;
  [controller_ switchMode:commands::HIRAGANA client:mock_client_];
  EXPECT_EQ(controller_.mode, commands::HIRAGANA);
  EXPECT_THAT(actual_command, Type(commands::SessionCommand::SWITCH_COMPOSITION_MODE));
  EXPECT_THAT(actual_command, CompositionMode(commands::HIRAGANA));

  // Switch from HIRAGANA to KATAKANA.  Just sending mode switching command.
  controller_.mode = commands::HIRAGANA;
  [controller_ switchMode:commands::HALF_KATAKANA client:mock_client_];
  EXPECT_EQ(controller_.mode, commands::HALF_KATAKANA);
  EXPECT_THAT(actual_command, Type(commands::SessionCommand::SWITCH_COMPOSITION_MODE));
  EXPECT_THAT(actual_command, CompositionMode(commands::HALF_KATAKANA));
  Mock::VerifyAndClearExpectations(&mock_mozc_client_);

  // going to same mode does not cause sendcommand
  [controller_ switchMode:commands::HALF_KATAKANA client:mock_client_];
  EXPECT_EQ(controller_.mode, commands::HALF_KATAKANA);
}

TEST_F(MozcImkInputControllerTest, SwitchDisplayMode) {
  EXPECT_TRUE(mock_client_.selectedMode.empty());
  EXPECT_EQ(controller_.mode, commands::DIRECT);
  [controller_ switchDisplayMode];
  EXPECT_EQ([mock_client_ getCounter:"selectInputMode:"], 1);
  EXPECT_EQ(mock_client_.selectedMode, "com.apple.inputmethod.Roman");

  // Does not change the display mode for MS Word.  See
  // MozcImkInputController.mm for the detailed information.
  ResetClientBundleIdentifier(@"com.microsoft.Word");
  [controller_ switchMode:commands::HIRAGANA client:mock_client_];
  EXPECT_EQ(controller_.mode, commands::HIRAGANA);
  [controller_ switchDisplayMode];
  // still remains 1 and display mode does not change.
  EXPECT_EQ([mock_client_ getCounter:"selectInputMode:"], 1);
  EXPECT_EQ(mock_client_.selectedMode, "com.apple.inputmethod.Roman");
}

TEST_F(MozcImkInputControllerTest, commitText) {
  controller_.replacementRange = NSMakeRange(0, 1);
  [controller_ commitText:"foo" client:mock_client_];

  EXPECT_EQ([mock_client_ getCounter:"insertText:replacementRange:"], 1);
  EXPECT_TRUE([@"foo" isEqualToString:mock_client_.insertedText]);
  // location has to be cleared after the commit.
  EXPECT_EQ([controller_ replacementRange].location, NSNotFound);
}

TEST_F(MozcImkInputControllerTest, handleConfig) {
  // Does not support multiple-calculation
  config::Config config;
  config.set_preedit_method(config::Config::KANA);
  config.set_yen_sign_character(config::Config::BACKSLASH);
  config.set_use_japanese_layout(true);
  config.set_use_live_conversion(true);
  config.set_use_zenz_live_correction(true);
  EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
      .WillOnce(DoAll(SetArgPointee<0>(config), Return(true)));

  [controller_ handleConfig];
  EXPECT_EQ(controller_.keyCodeMap.inputMode, KANA);
  EXPECT_EQ(controller_.yenSignCharacter, config::Config::BACKSLASH);
  EXPECT_TRUE(controller_.useLiveConversionForTest);
  EXPECT_TRUE(controller_.useZenzContextAcquisitionForTest);
  EXPECT_EQ([mock_client_ getCounter:"overrideKeyboardWithKeyboardNamed:"], 1);
  EXPECT_TRUE([@"com.apple.keylayout.US" isEqualToString:mock_client_.overriddenLayout])
      << [mock_client_.overriddenLayout UTF8String];
}

TEST_F(MozcImkInputControllerTest, SuppressLiveConversionForDictionaryTools) {
  struct TestCase {
    NSString *bundle_id;
    bool suppress;
  };
  const TestCase cases[] = {
      {@"org.mozc.inputmethod.Japanese.Tool.DictionaryCostInspector", true},
      {@"org.mozc.inputmethod.Japanese.Tool.DictionaryCostInspector.Other", false},
      {@"com.example.DictionaryCostInspector", false},
      {@"org.mozc.inputmethod.Japanese.Tool.DictionaryTool", true},
      {@"org.mozc.inputmethod.Japanese.Tool.WordRegisterDialog", true},
      {@"org.mozc.inputmethod.Japanese.Tool.ConfigDialog", false},
      {@"org.mozc.inputmethod.Japanese.Tool.DictionaryTool.Other", false},
      {@"com.example.DictionaryTool", false},
      {@"com.apple.TextEdit", false},
      {@"", false},
  };
  for (const auto &test : cases) {
    SCOPED_TRACE([test.bundle_id UTF8String]);
    ResetClientBundleIdentifier(test.bundle_id);
    commands::Capability capability;
    EXPECT_CALL(*mock_mozc_client_, set_client_capability(_))
        .WillOnce(SaveArg<0>(&capability));
    [controller_ setupCapability];
    EXPECT_EQ(capability.suppress_live_conversion(), test.suppress);
    EXPECT_EQ(capability.text_deletion(),
              commands::Capability::DELETE_PRECEDING_TEXT);

    // Repeated config reads must not undo the session-local policy.
    const bool live_settings[] = {true, false, true};
    for (bool live : live_settings) {
      config::Config config;
      config.set_use_live_conversion(live);
      config.set_use_zenz_live_correction(true);
      EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
          .WillOnce(DoAll(SetArgPointee<0>(config), Return(true)));
      [controller_ handleConfig];
      EXPECT_EQ(controller_.useLiveConversionForTest, live && !test.suppress);
      EXPECT_EQ(controller_.useZenzContextAcquisitionForTest,
                live && !test.suppress);
    }
  }
}

TEST_F(MozcImkInputControllerTest, DoubleTapKanaReconvert) {
  // tap (short) tap -> emit undo command
  controller_.mode = commands::HIRAGANA;

  // set attributedString for Reconvert
  [mock_client_ setAttributedString:[[NSAttributedString alloc] initWithString:@"abcde"]];
  mock_client_.expectedRange = NSMakeRange(1, 3);

  // Send Kana-key.
  // Because of special hack for Eisu/Kana keys, it returns YES.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);
  // Check if it did not send keys or commands.
  Mock::VerifyAndClearExpectations(mock_mozc_client_);

  // Sleep less than DoubleTapInterval (sec)
  absl::SleepFor(absl::Seconds(GetDoubleTapInterval()) / 2);

  // Send Kana-key.
  commands::SessionCommand actual_command;
  EXPECT_CALL(*mock_mozc_client_, SendCommandWithContext(_, _, NotNull()))
      .WillOnce(DoAll(SaveArg<0>(&actual_command), Return(true)));
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);
  // Check if it sent an undo command.
  EXPECT_THAT(actual_command, Type(commands::SessionCommand::CONVERT_REVERSE));
  EXPECT_THAT(actual_command, Text("bcd"));
}

TEST_F(MozcImkInputControllerTest, DoubleTapKanaUndo) {
  // tap (short) tap -> emit undo command
  controller_.mode = commands::HIRAGANA;

  // set expectedRange for Undo
  mock_client_.expectedRange = NSMakeRange(1, 0);

  // Send Kana-key.
  // Because of special hack for Eisu/Kana keys, it returns YES.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);
  // Check if it did not send keys or commands.
  Mock::VerifyAndClearExpectations(mock_mozc_client_);

  // Sleep less than DoubleTapInterval (sec)
  absl::SleepFor(absl::Seconds(GetDoubleTapInterval()) / 2);

  // Send Kana-key.
  EXPECT_CALL(*mock_mozc_client_,
              SendCommandWithContext(Type(commands::SessionCommand::UNDO), _, NotNull()))
      .WillOnce(Return(true));
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);
}

TEST_F(MozcImkInputControllerTest, DoubleTapKanaUndoTimeOver) {
  // tap (long) tap -> don't emit undo command
  controller_.mode = commands::HIRAGANA;

  // set expectedRange for Undo
  mock_client_.expectedRange = NSMakeRange(1, 0);

  // Send Kana-key.
  // Because of special hack for Eisu/Kana keys, it returns YES.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);

  // Sleep more than DoubleTapInterval (sec)
  absl::SleepFor(absl::Seconds(GetDoubleTapInterval()) * 2);

  // Send Kana-key.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);
}

TEST_F(MozcImkInputControllerTest, SingleAndDoubleTapKanaUndo) {
  // tap (long) tap (short) tap -> emit once
  controller_.mode = commands::HIRAGANA;

  // set expectedRange for Undo
  mock_client_.expectedRange = NSMakeRange(1, 0);

  // Send Kana-key.
  // Because of special hack for Eisu/Kana keys, it returns YES.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);

  // Sleep more than DoubleTapInterval (sec)
  absl::SleepFor(absl::Seconds(GetDoubleTapInterval()) * 2);

  // Send Kana-key.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);
  // Check if it did not send keys or commands.
  Mock::VerifyAndClearExpectations(mock_mozc_client_);

  // Sleep less than DoubleTapInterval (sec)
  absl::SleepFor(absl::Seconds(GetDoubleTapInterval()) / 2);

  // Send Kana-key.
  EXPECT_CALL(*mock_mozc_client_,
              SendCommandWithContext(Type(commands::SessionCommand::UNDO), _, NotNull()))
      .WillOnce(Return(true));
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);
}

TEST_F(MozcImkInputControllerTest, TripleTapKanaUndo) {
  // tap (short) tap (short) tap -> emit twice
  controller_.mode = commands::HIRAGANA;

  // set expectedRange for Undo
  mock_client_.expectedRange = NSMakeRange(1, 0);

  // Send Kana-key.
  // Because of special hack for Eisu/Kana keys, it returns YES.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);
  // Check if it did not send keys or commands.
  Mock::VerifyAndClearExpectations(mock_mozc_client_);

  // Sleep less than DoubleTapInterval (sec)
  absl::SleepFor(absl::Seconds(GetDoubleTapInterval()) / 2);

  // Send Kana-key.
  EXPECT_CALL(*mock_mozc_client_,
              SendCommandWithContext(Type(commands::SessionCommand::UNDO), _, NotNull()))
      .Times(2)
      .WillRepeatedly(Return(true));
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);

  // Sleep less than DoubleTapInterval (sec)
  absl::SleepFor(absl::Seconds(GetDoubleTapInterval()) / 2);

  // Send Kana-key.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);
}

TEST_F(MozcImkInputControllerTest, QuadrupleTapKanaUndo) {
  // tap (short) tap (short) tap (short) tap -> emit thrice
  controller_.mode = commands::HIRAGANA;

  // set expectedRange for Undo
  mock_client_.expectedRange = NSMakeRange(1, 0);

  // Send Kana-key.
  // Because of special hack for Eisu/Kana keys, it returns YES.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);
  Mock::VerifyAndClearExpectations(mock_mozc_client_);

  // Sleep less than DoubleTapInterval (sec)
  absl::SleepFor(absl::Seconds(GetDoubleTapInterval()) / 2);

  // Send Kana-key.
  EXPECT_CALL(*mock_mozc_client_,
              SendCommandWithContext(Type(commands::SessionCommand::UNDO), _, NotNull()))
      .Times(3)
      .WillRepeatedly(Return(true));
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);

  // Sleep less than DoubleTapInterval (sec)
  absl::SleepFor(absl::Seconds(GetDoubleTapInterval()) / 2);

  // Send Kana-key.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);

  // Sleep less than DoubleTapInterval (sec)
  absl::SleepFor(absl::Seconds(GetDoubleTapInterval()) / 2);

  // Send Kana-key.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Kana, controller_, mock_client_), YES);
}

TEST_F(MozcImkInputControllerTest, DoubleTapEisuCommitRawText) {
  // Send Eisu-key.
  // Because of special hack for Eisu/Kana keys, it returns YES.
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Eisu, controller_, mock_client_), YES);
  Mock::VerifyAndClearExpectations(mock_mozc_client_);

  // Sleep less than DoubleTapInterval (sec)
  absl::SleepFor(absl::Seconds(GetDoubleTapInterval()) / 2);

  // Send Eisu-key.
  EXPECT_CALL(*mock_mozc_client_,
              SendCommandWithContext(Type(commands::SessionCommand::COMMIT_RAW_TEXT), _, NotNull()))
      .WillOnce(Return(true));
  EXPECT_EQ(SendKeyEvent(kVK_JIS_Eisu, controller_, mock_client_), YES);
}

TEST_F(MozcImkInputControllerTest,
       ZenzContextPreflightAttachesRequestedDirectionalContext) {
  controller_.mode = commands::HIRAGANA;
  controller_.useZenzContextAcquisitionForTest = true;
  [mock_client_ setAttributedString:[[NSAttributedString alloc]
      initWithString:@"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"]];
  mock_client_.expectedRange = NSMakeRange(30, 0);

  commands::Output testOutput;
  testOutput.set_zenz_preceding_text_request_length(24);
  testOutput.set_zenz_following_text_request_length(3);
  commands::Output sendOutput;
  sendOutput.set_consumed(true);
  commands::Context testContext;
  commands::Context sendContext;

  {
    InSequence sequence;
    EXPECT_CALL(*mock_mozc_client_,
                TestSendKeyWithContext(
                    HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
        .WillOnce(DoAll(SaveArg<1>(&testContext),
                        SetArgPointee<2>(testOutput), Return(true)));
    EXPECT_CALL(*mock_mozc_client_,
                SendKeyWithContext(
                    HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
        .WillOnce(DoAll(SaveArg<1>(&sendContext),
                        SetArgPointee<2>(sendOutput), Return(true)));
  }

  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_EQ(testContext.preceding_text(), "ABCDEFGHIJKLMNOPQRST");
  EXPECT_FALSE(testContext.has_zenz_preceding_text());
  EXPECT_FALSE(testContext.has_zenz_following_text());

  EXPECT_EQ(sendContext.preceding_text(), "ABCDEFGHIJKLMNOPQRST");
  EXPECT_EQ(sendContext.zenz_preceding_text(),
            "6789ABCDEFGHIJKLMNOPQRST");
  EXPECT_EQ(sendContext.zenz_following_text(), "UVW");
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 3);
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:10:20"], 1);
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:0:30"], 1);
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:30:7"], 1);
}

TEST_F(MozcImkInputControllerTest,
       ZenzContextPreflightDoesNotReadZeroRequestDirection) {
  controller_.mode = commands::HIRAGANA;
  controller_.useZenzContextAcquisitionForTest = true;
  [mock_client_ setAttributedString:[[NSAttributedString alloc]
      initWithString:@"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"]];
  mock_client_.expectedRange = NSMakeRange(20, 0);

  commands::Output testOutput;
  testOutput.set_zenz_following_text_request_length(3);
  commands::Output sendOutput;
  sendOutput.set_consumed(true);
  commands::Context sendContext;

  EXPECT_CALL(*mock_mozc_client_,
              TestSendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
      .WillOnce(DoAll(SetArgPointee<2>(testOutput), Return(true)));
  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&sendContext),
                      SetArgPointee<2>(sendOutput), Return(true)));

  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_FALSE(sendContext.has_zenz_preceding_text());
  EXPECT_EQ(sendContext.zenz_following_text(), "KLM");
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 2);
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:0:20"], 1);
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:20:7"], 1);
}

TEST_F(MozcImkInputControllerTest,
       ZenzContextPreflightFailureFallsBackToGenericSend) {
  controller_.mode = commands::HIRAGANA;
  controller_.useZenzContextAcquisitionForTest = true;
  [mock_client_ setAttributedString:[[NSAttributedString alloc]
      initWithString:@"abcdefghij"]];
  mock_client_.expectedRange = NSMakeRange(5, 0);

  commands::Output sendOutput;
  sendOutput.set_consumed(true);
  commands::Context sendContext;

  EXPECT_CALL(*mock_mozc_client_,
              TestSendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
      .WillOnce(Return(false));
  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&sendContext),
                      SetArgPointee<2>(sendOutput), Return(true)));

  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_EQ(sendContext.preceding_text(), "abcde");
  EXPECT_FALSE(sendContext.has_zenz_preceding_text());
  EXPECT_FALSE(sendContext.has_zenz_following_text());
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 1);
}

TEST_F(MozcImkInputControllerTest,
       LongDocumentStillAcquiresBoundedZenzContext) {
  controller_.mode = commands::HIRAGANA;
  controller_.useZenzContextAcquisitionForTest = true;
  controller_.secureEventInputStateForTest = 0;

  NSMutableString *document =
      [NSMutableString stringWithCapacity:1200];
  for (int i = 0; i < 1100; ++i) {
    [document appendString:@"L"];
  }
  for (int i = 0; i < 100; ++i) {
    [document appendString:@"R"];
  }

  [mock_client_ setAttributedString:[[NSAttributedString alloc]
      initWithString:document]];
  mock_client_.expectedRange = NSMakeRange(1100, 0);

  commands::Output testOutput;
  testOutput.set_zenz_preceding_text_request_length(4);
  testOutput.set_zenz_following_text_request_length(5);

  commands::Output sendOutput;
  sendOutput.set_consumed(true);
  commands::Context testContext;
  commands::Context sendContext;

  EXPECT_CALL(*mock_mozc_client_,
              TestSendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&testContext),
                      SetArgPointee<2>(testOutput), Return(true)));
  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&sendContext),
                      SetArgPointee<2>(sendOutput), Return(true)));

  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));

  EXPECT_FALSE(testContext.has_preceding_text());
  EXPECT_FALSE(sendContext.has_preceding_text());

  EXPECT_EQ(sendContext.zenz_preceding_text(), "LLLL");
  EXPECT_EQ(sendContext.zenz_following_text(), "RRRRR");

  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 2);
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:1091:9"], 1);
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:1100:11"], 1);
}

TEST_F(MozcImkInputControllerTest,
       SecureEventInputSuppressesAllSurroundingContext) {
  controller_.mode = commands::HIRAGANA;
  controller_.useZenzContextAcquisitionForTest = true;
  controller_.secureEventInputStateForTest = 1;

  [mock_client_ setAttributedString:[[NSAttributedString alloc]
      initWithString:@"secret-neighboring-application-text"]];
  mock_client_.expectedRange = NSMakeRange(10, 0);

  commands::Output sendOutput;
  sendOutput.set_consumed(true);
  commands::Context sendContext;

  EXPECT_CALL(*mock_mozc_client_, TestSendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&sendContext),
                      SetArgPointee<2>(sendOutput), Return(true)));

  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));

  EXPECT_FALSE(sendContext.local_lexicon_normal_input());
  EXPECT_FALSE(sendContext.has_revision());
  ASSERT_TRUE(sendContext.has_input_field_type());
  EXPECT_EQ(sendContext.input_field_type(), commands::Context::PASSWORD);
  EXPECT_FALSE(sendContext.has_preceding_text());
  EXPECT_FALSE(sendContext.has_following_text());
  EXPECT_FALSE(sendContext.has_zenz_preceding_text());
  EXPECT_FALSE(sendContext.has_zenz_following_text());

  EXPECT_EQ([mock_client_ getCounter:"selectedRange"], 0);
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 0);
}

TEST_F(MozcImkInputControllerTest,
       NonSecureOverridePreservesZenzContextPreflight) {
  controller_.mode = commands::HIRAGANA;
  controller_.useZenzContextAcquisitionForTest = true;
  controller_.secureEventInputStateForTest = 0;

  [mock_client_ setAttributedString:[[NSAttributedString alloc]
      initWithString:@"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"]];
  mock_client_.expectedRange = NSMakeRange(20, 0);

  commands::Output testOutput;
  testOutput.set_zenz_following_text_request_length(3);
  commands::Output sendOutput;
  sendOutput.set_consumed(true);
  commands::Context sendContext;

  EXPECT_CALL(*mock_mozc_client_,
              TestSendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
      .WillOnce(DoAll(SetArgPointee<2>(testOutput), Return(true)));
  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&sendContext),
                      SetArgPointee<2>(sendOutput), Return(true)));

  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));

  EXPECT_FALSE(sendContext.has_input_field_type());
  EXPECT_EQ(sendContext.preceding_text(), "0123456789ABCDEFGHIJ");
  EXPECT_EQ(sendContext.zenz_following_text(), "KLM");
}

TEST_F(MozcImkInputControllerTest,
       ZenzContextPreflightIsSkippedWhenFeatureGateIsDisabled) {
  controller_.mode = commands::HIRAGANA;
  controller_.useZenzContextAcquisitionForTest = false;
  [mock_client_ setAttributedString:[[NSAttributedString alloc]
      initWithString:@"abcdefghij"]];
  mock_client_.expectedRange = NSMakeRange(5, 0);

  commands::Output sendOutput;
  sendOutput.set_consumed(true);
  commands::Context sendContext;

  EXPECT_CALL(*mock_mozc_client_, TestSendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_mozc_client_,
              SendKeyWithContext(
                  HasSpecialKey(commands::KeyEvent::TAB), _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&sendContext),
                      SetArgPointee<2>(sendOutput), Return(true)));

  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_EQ(sendContext.preceding_text(), "abcde");
  EXPECT_FALSE(sendContext.has_zenz_preceding_text());
  EXPECT_FALSE(sendContext.has_zenz_following_text());
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 1);
}

TEST_F(MozcImkInputControllerTest,
       ZenzContextPrecedingReadDropsLeadingLowSurrogate) {
  const unichar characters[] = {'A', 0xD83D, 0xDE00, 'B', 'C'};
  NSString *nativeText = [NSString stringWithCharacters:characters length:5];
  [mock_client_ setAttributedString:[[NSAttributedString alloc]
      initWithString:nativeText]];
  mock_client_.expectedRange = NSMakeRange(5, 0);

  commands::Context context;
  EXPECT_TRUE([controller_ fillZenzSurroundingContext:&context
                                               client:(id)mock_client_
                                      precedingLength:1
                                      followingLength:0]);

  ASSERT_TRUE(context.has_zenz_preceding_text());
  EXPECT_EQ(context.zenz_preceding_text(), "C");
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:2:3"], 1);
}

TEST_F(MozcImkInputControllerTest,
       ZenzContextFollowingReadDropsTrailingHighSurrogate) {
  const unichar characters[] = {'A', 'B', 0xD83D, 0xDE00, 'C'};
  NSString *nativeText = [NSString stringWithCharacters:characters length:5];
  [mock_client_ setAttributedString:[[NSAttributedString alloc]
      initWithString:nativeText]];
  mock_client_.expectedRange = NSMakeRange(0, 0);

  commands::Context context;
  EXPECT_TRUE([controller_ fillZenzSurroundingContext:&context
                                               client:(id)mock_client_
                                      precedingLength:0
                                      followingLength:1]);

  ASSERT_TRUE(context.has_zenz_following_text());
  EXPECT_EQ(context.zenz_following_text(), "A");
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:0:3"], 1);
}

TEST_F(MozcImkInputControllerTest,
       ZenzContextBoundarySetsExplicitEmptyWithoutNativeRead) {
  [mock_client_ setAttributedString:[[NSAttributedString alloc]
      initWithString:@"abcde"]];
  mock_client_.expectedRange = NSMakeRange(0, 0);

  commands::Context context;
  EXPECT_TRUE([controller_ fillZenzSurroundingContext:&context
                                               client:(id)mock_client_
                                      precedingLength:4
                                      followingLength:0]);
  EXPECT_TRUE(context.has_zenz_preceding_text());
  EXPECT_TRUE(context.zenz_preceding_text().empty());
  EXPECT_FALSE(context.has_zenz_following_text());
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 0);
}

TEST_F(MozcImkInputControllerTest, ZeroReportedLengthWithCaretUsesOnlyLeft) {
  controller_.mode = commands::HIRAGANA;
  config::Config config;
  config.set_use_mitsume_unified_ranking(true);
  config.set_use_live_conversion(true);
  config.set_use_zenz_live_correction(true);
  EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
      .WillOnce(DoAll(SetArgPointee<0>(config), Return(true)));
  [controller_ handleConfig];
  controller_.useZenzContextAcquisitionForTest = true;
  [mock_client_ setAttributedString:[[NSAttributedString alloc] initWithString:@"食事の右"]];
  mock_client_.reportZeroLength = YES;
  mock_client_.expectedRange = NSMakeRange(3, 0);
  commands::Output request, output;
  request.set_zenz_preceding_text_request_length(24);
  request.set_zenz_following_text_request_length(4);
  output.set_consumed(true);
  commands::Context sent;
  EXPECT_CALL(*mock_mozc_client_, TestSendKeyWithContext(_, _, NotNull()))
      .WillOnce(DoAll(SetArgPointee<2>(request), Return(true)));
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&sent), SetArgPointee<2>(output), Return(true)));
  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  // A normal key carries focus identity even without a usable prefix.
  EXPECT_TRUE(sent.local_lexicon_normal_input());
  EXPECT_TRUE(sent.has_revision());
  EXPECT_EQ(sent.has_preceding_text(), mitsume::MacNanoEnabled());
  if (sent.has_preceding_text()) EXPECT_EQ(sent.preceding_text(), "食事の");
  EXPECT_EQ(sent.zenz_preceding_text(), "食事の");
  EXPECT_FALSE(sent.has_zenz_following_text());
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"],
            [mock_client_ getCounter:"attributedSubstringFromRange:0:3"]);
}

TEST_F(MozcImkInputControllerTest, UnmeasuredLeftIsBoundedAndIndependent) {
  [mock_client_ setAttributedString:[[NSAttributedString alloc] initWithString:@"0123456789食事の右"]];
  mock_client_.reportZeroLength = YES;
  mock_client_.expectedRange = NSMakeRange(13, 0);
  commands::Context context;
  EXPECT_TRUE([controller_ fillZenzSurroundingContext:&context client:(id)mock_client_
                                      precedingLength:3 followingLength:2]);
  EXPECT_EQ(context.zenz_preceding_text(), "食事の");
  EXPECT_FALSE(context.has_zenz_following_text());
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:6:7"], 1);
  context.Clear();
  EXPECT_FALSE([controller_ fillZenzSurroundingContext:&context client:(id)mock_client_
                                       precedingLength:0 followingLength:2]);
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 1);
}

TEST_F(MozcImkInputControllerTest, UnmeasuredLeftRejectsInvalidSnapshots) {
  [mock_client_ setAttributedString:[[NSAttributedString alloc] initWithString:@"食事の右"]];
  mock_client_.reportZeroLength = YES;
  auto reject = [&]() {
    commands::Context context;
    EXPECT_FALSE([controller_ fillZenzSurroundingContext:&context client:(id)mock_client_
                                         precedingLength:8 followingLength:2]);
    EXPECT_FALSE(context.has_zenz_preceding_text());
    EXPECT_FALSE(context.has_zenz_following_text());
  };
  mock_client_.expectedRange = NSMakeRange(3, 1);
  reject();
  mock_client_.expectedRange = NSMakeRange(NSNotFound, 0);
  reject();
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 0);
  mock_client_.expectedRange = NSMakeRange(3, 0);
  mock_client_.truncatePrefix = YES;
  reject();
  mock_client_.truncatePrefix = NO;
  mock_client_.moveAfterRead = YES;
  reject();
  mock_client_.moveAfterRead = NO;
  mock_client_.expectedRange = NSMakeRange(50, 0);
  reject();
}

TEST_F(MozcImkInputControllerTest, MitsumePrefixAndLiveRevision) {
  controller_.mode = commands::HIRAGANA;
  config::Config config;
  config.set_use_mitsume_unified_ranking(true);
  config.set_use_live_conversion(true);
  config.set_use_zenz_live_correction(false);
  EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
      .WillOnce(DoAll(SetArgPointee<0>(config), Return(true)));
  [controller_ handleConfig];
  [mock_client_ setAttributedString:[[NSAttributedString alloc] initWithString:@"食事の"]];
  mock_client_.expectedRange = NSMakeRange(3, 0);

  commands::Output marked;
  marked.set_consumed(true);
  auto *preedit = marked.mutable_preedit();
  preedit->set_cursor(1);
  auto *segment = preedit->add_segment();
  segment->set_annotation(commands::Preedit::Segment::UNDERLINE);
  segment->set_value("は");
  segment->set_value_length(1);
  commands::Context first, next, callback, after;
  EXPECT_CALL(*mock_mozc_client_, TestSendKeyWithContext(_, _, _)).Times(0);
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&first), SetArgPointee<2>(marked), Return(true)))
      .WillOnce(DoAll(SaveArg<1>(&next), SetArgPointee<2>(marked), Return(true)))
      .WillOnce(DoAll(SaveArg<1>(&after), SetArgPointee<2>(marked), Return(true)));
  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_TRUE(SendKeyEvent(kVK_Space, controller_, mock_client_));
  EXPECT_EQ(first.preceding_text(), "食事の");
  EXPECT_TRUE(first.local_lexicon_normal_input());
  EXPECT_TRUE(next.local_lexicon_normal_input());
  EXPECT_TRUE(first.has_revision());
  EXPECT_TRUE(next.has_revision());
  EXPECT_EQ(next.revision(), first.revision());
  // Only Mitsume reuses the prefix while marked text is active.
  EXPECT_EQ(next.has_preceding_text(), mitsume::MacNanoEnabled());
  if (next.has_preceding_text()) {
    EXPECT_EQ(next.preceding_text(), first.preceding_text());
  }
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 1);

  marked.mutable_callback()->mutable_session_command()->set_type(
      commands::SessionCommand::APPLY_LIVE_CONVERSION);
  EXPECT_CALL(*mock_mozc_client_,
              SendCommandWithContext(Type(commands::SessionCommand::APPLY_LIVE_CONVERSION),
                                     _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&callback), Return(false)));
  [controller_ processOutput:&marked client:mock_client_];
  EXPECT_TRUE(callback.has_revision());
  EXPECT_FALSE(callback.local_lexicon_normal_input());
  EXPECT_FALSE(callback.has_following_text());
  EXPECT_FALSE(callback.has_zenz_following_text());
  EXPECT_EQ(callback.revision(), first.revision());
  EXPECT_FALSE(callback.has_preceding_text());
  EXPECT_FALSE(callback.has_zenz_preceding_text());
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 1);

  [controller_ deactivateServer:mock_client_];
  [controller_ activateServer:mock_client_];
  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_TRUE(after.local_lexicon_normal_input());
  EXPECT_TRUE(after.has_revision());
  EXPECT_NE(after.revision(), first.revision());
  EXPECT_FALSE(after.has_preceding_text());
}

TEST_F(MozcImkInputControllerTest, MitsumeVerifiedEmptySurroundings) {
  controller_.mode = commands::HIRAGANA;
  config::Config config;
  config.set_use_mitsume_unified_ranking(true);
  config.set_use_live_conversion(true);
  config.set_use_zenz_live_correction(true);
  EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
      .WillOnce(DoAll(SetArgPointee<0>(config), Return(true)));
  [controller_ handleConfig];
  controller_.useZenzContextAcquisitionForTest = true;
  controller_.secureEventInputStateForTest = 0;
  commands::Output request, result;
  request.set_zenz_preceding_text_request_length(24);
  request.set_zenz_following_text_request_length(6);
  result.set_consumed(true);
  commands::Context empty, selected, start, invalid;
  EXPECT_CALL(*mock_mozc_client_, TestSendKeyWithContext(_, _, NotNull()))
      .Times(4)
      .WillRepeatedly(DoAll(SetArgPointee<2>(request), Return(true)));
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&empty), SetArgPointee<2>(result), Return(true)))
      .WillOnce(DoAll(SaveArg<1>(&selected), SetArgPointee<2>(result), Return(true)))
      .WillOnce(DoAll(SaveArg<1>(&start), SetArgPointee<2>(result), Return(true)))
      .WillOnce(DoAll(SaveArg<1>(&invalid), SetArgPointee<2>(result), Return(true)));
  [mock_client_ setAttributedString:[[NSAttributedString alloc] initWithString:@""]];
  mock_client_.expectedRange = NSMakeRange(0, 0);
  ASSERT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_EQ(empty.verified_empty_surroundings(), mitsume::MacNanoEnabled());
  // Normal-input focus identity is independent of Nano and text availability.
  EXPECT_TRUE(empty.local_lexicon_normal_input());
  EXPECT_TRUE(empty.has_revision());
  EXPECT_EQ(empty.has_preceding_text(), mitsume::MacNanoEnabled());
  EXPECT_TRUE(empty.preceding_text().empty());
  EXPECT_TRUE(empty.has_zenz_preceding_text());
  EXPECT_TRUE(empty.zenz_preceding_text().empty());
  EXPECT_TRUE(empty.has_zenz_following_text());
  EXPECT_TRUE(empty.zenz_following_text().empty());
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 0);

  [mock_client_ setAttributedString:[[NSAttributedString alloc] initWithString:@"abc"]];
  mock_client_.expectedRange = NSMakeRange(0, 3);
  ASSERT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_FALSE(selected.verified_empty_surroundings());
  EXPECT_TRUE(selected.has_zenz_preceding_text());
  EXPECT_TRUE(selected.has_zenz_following_text());
  mock_client_.expectedRange = NSMakeRange(0, 0);
  ASSERT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_FALSE(start.verified_empty_surroundings());
  EXPECT_EQ(start.zenz_following_text(), "abc");
  EXPECT_TRUE(start.local_lexicon_normal_input());
  EXPECT_TRUE(start.has_revision());
  EXPECT_EQ(start.revision(), empty.revision());
  mock_client_.expectedRange = NSMakeRange(NSNotFound, 0);
  ASSERT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_FALSE(invalid.verified_empty_surroundings());
  EXPECT_TRUE(invalid.local_lexicon_normal_input());
  EXPECT_TRUE(invalid.has_revision());
  EXPECT_EQ(invalid.revision(), empty.revision());
  EXPECT_FALSE(invalid.has_preceding_text());
  EXPECT_FALSE(invalid.has_zenz_preceding_text());
  EXPECT_FALSE(invalid.has_zenz_following_text());
}

TEST_F(MozcImkInputControllerTest, MitsumeLongDocumentStartNeedsNoSubstring) {
  config::Config config;
  config.set_use_mitsume_unified_ranking(true);
  config.set_use_zenz_live_correction(false);
  EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
      .WillOnce(DoAll(SetArgPointee<0>(config), Return(true)));
  [controller_ handleConfig];
  NSString *text = [@"" stringByPaddingToLength:1001 withString:@"x" startingAtIndex:0];
  [mock_client_ setAttributedString:[[NSAttributedString alloc] initWithString:text]];
  commands::Context start, middle, selected;
  mock_client_.expectedRange = NSMakeRange(0, 0);
  [controller_ fillSurroundingContext:&start client:(id)mock_client_];
  EXPECT_EQ(start.has_preceding_text(), mitsume::MacNanoEnabled());
  EXPECT_TRUE(start.preceding_text().empty());
  mock_client_.expectedRange = NSMakeRange(1, 0);
  [controller_ fillSurroundingContext:&middle client:(id)mock_client_];
  EXPECT_FALSE(middle.has_preceding_text());
  mock_client_.expectedRange = NSMakeRange(0, 1);
  [controller_ fillSurroundingContext:&selected client:(id)mock_client_];
  EXPECT_FALSE(selected.has_preceding_text());
  EXPECT_EQ([mock_client_ getCounter:"attributedSubstringFromRange:"], 0);
}

TEST_F(MozcImkInputControllerTest, MitsumeEmptyDocumentAndSecureTransition) {
  controller_.mode = commands::HIRAGANA;
  config::Config config;
  config.set_use_mitsume_unified_ranking(true);
  config.set_use_live_conversion(false);
  EXPECT_CALL(*mock_mozc_client_, GetConfig(NotNull()))
      .WillOnce(DoAll(SetArgPointee<0>(config), Return(true)));
  [controller_ handleConfig];
  [mock_client_ setAttributedString:[[NSAttributedString alloc] initWithString:@""]];
  mock_client_.expectedRange = NSMakeRange(0, 0);
  commands::Output result;
  result.set_consumed(true);
  commands::Context empty, invalid, secure, resumed;
  EXPECT_CALL(*mock_mozc_client_, SendKeyWithContext(_, _, NotNull()))
      .WillOnce(DoAll(SaveArg<1>(&empty), SetArgPointee<2>(result), Return(true)))
      .WillOnce(DoAll(SaveArg<1>(&invalid), SetArgPointee<2>(result), Return(true)))
      .WillOnce(DoAll(SaveArg<1>(&secure), SetArgPointee<2>(result), Return(true)))
      .WillOnce(DoAll(SaveArg<1>(&resumed), SetArgPointee<2>(result), Return(true)));
  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_TRUE(empty.local_lexicon_normal_input());
  EXPECT_TRUE(empty.has_revision());
  EXPECT_EQ(empty.has_preceding_text(), mitsume::MacNanoEnabled());
  EXPECT_TRUE(empty.preceding_text().empty());
  mock_client_.expectedRange = NSMakeRange(NSNotFound, 0);
  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_FALSE(invalid.has_preceding_text());
  EXPECT_TRUE(invalid.local_lexicon_normal_input());
  EXPECT_TRUE(invalid.has_revision());
  EXPECT_EQ(invalid.revision(), empty.revision());
  controller_.secureEventInputStateForTest = 1;
  const auto reads = [mock_client_ getCounter:"selectedRange"];
  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_EQ(secure.input_field_type(), commands::Context::PASSWORD);
  EXPECT_FALSE(secure.verified_empty_surroundings());
  EXPECT_FALSE(secure.local_lexicon_normal_input());
  EXPECT_FALSE(secure.has_revision());
  EXPECT_FALSE(secure.has_following_text());
  EXPECT_FALSE(secure.has_zenz_preceding_text());
  EXPECT_FALSE(secure.has_zenz_following_text());
  EXPECT_FALSE(secure.has_preceding_text());
  EXPECT_EQ([mock_client_ getCounter:"selectedRange"], reads);
  mock_client_.expectedRange = NSMakeRange(0, 0);
  controller_.secureEventInputStateForTest = 0;
  EXPECT_TRUE(SendKeyEvent(kVK_Tab, controller_, mock_client_));
  EXPECT_TRUE(resumed.local_lexicon_normal_input());
  EXPECT_TRUE(resumed.has_revision());
  EXPECT_NE(empty.revision(), resumed.revision());
  EXPECT_EQ(resumed.has_preceding_text(), mitsume::MacNanoEnabled());
  EXPECT_TRUE(resumed.preceding_text().empty());
}

TEST_F(MozcImkInputControllerTest, fillSurroundingContext) {
  [mock_client_ setAttributedString:[[NSAttributedString alloc] initWithString:@"abcde"]];
  mock_client_.expectedRange = NSMakeRange(2, 1);
  commands::Context context;
  [controller_ fillSurroundingContext:&context client:(id)mock_client_];
  EXPECT_EQ(context.preceding_text(), "ab");
  EXPECT_EQ([mock_client_ getCounter:"selectedRange"], 1);
  EXPECT_EQ([mock_client_ getCounter:"markedRange"], 0);

  [mock_client_ setAttributedString:[[NSAttributedString alloc]
                                        initWithString:@"012345678901234567890abcde"]];

  mock_client_.expectedRange = NSMakeRange(1, 0);
  [controller_ fillSurroundingContext:&context client:(id)mock_client_];
  EXPECT_EQ(context.preceding_text(), "0");
  EXPECT_EQ([mock_client_ getCounter:"selectedRange"], 2);
  EXPECT_EQ([mock_client_ getCounter:"markedRange"], 0);

  mock_client_.expectedRange = NSMakeRange(22, 1);
  [controller_ fillSurroundingContext:&context client:(id)mock_client_];
  EXPECT_EQ(context.preceding_text(), "2345678901234567890a");
  EXPECT_EQ([mock_client_ getCounter:"selectedRange"], 3);
  EXPECT_EQ([mock_client_ getCounter:"markedRange"], 0);

  [mock_client_ setAttributedString:[[NSAttributedString alloc] initWithString:@"012abc345"]];
  commands::Preedit preedit;
  commands::Preedit::Segment *new_segment = preedit.add_segment();
  new_segment->set_annotation(commands::Preedit::Segment::HIGHLIGHT);
  new_segment->set_value("abc");
  new_segment->set_value_length(3);
  [controller_ updateComposedString:&preedit];
  mock_client_.expectedRange = NSMakeRange(3, 3);
  [controller_ fillSurroundingContext:&context client:(id)mock_client_];
  EXPECT_EQ(context.preceding_text(), "012");
  EXPECT_EQ([mock_client_ getCounter:"selectedRange"], 4);
  EXPECT_EQ([mock_client_ getCounter:"markedRange"], 0);
}

}  // namespace
}  // namespace mozc
