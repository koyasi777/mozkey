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

#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import <InputMethodKit/IMKInputController.h>
#import <InputMethodKit/IMKServer.h>

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <utility>

#import "mac/KeyCodeMap.h"
#include "mac/typing_sound.h"
#import "mac/renderer_receiver.h"
#include "mac/zenz_context_acquisition.h"

#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "base/const.h"
#include "base/mac/mac_process.h"
#include "base/mac/mac_util.h"
#include "base/process.h"
#include "base/util.h"
#include "client/client.h"
#include "ipc/ipc.h"
#include "mitsume/mac_runtime.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "renderer/renderer_client.h"

using mozc::kProductNameInEnglish;
using mozc::MacProcess;
using mozc::commands::Capability;
using mozc::commands::CompositionMode;
using mozc::commands::KeyEvent;
using mozc::commands::Output;
using mozc::commands::Preedit;
using mozc::commands::RendererCommand;
using mozc::commands::SessionCommand;
using mozc::config::Config;
// less<> is necessary to compare between std::string and absl::string_view.
using SetOfString = std::set<std::string, std::less<>>;

@interface MozcImkInputController ()
- (void)cancelDelayedSessionCommand;
- (void)invalidateMitsumeFocus;
- (BOOL)isSecureEventInputEnabledForContext;
- (void)delayedInvokeSessionCommandFromTimer:(NSTimer *)timer;
- (void)dispatchSessionCommand:(const SessionCommand *)command client:(id)sender;
- (void)resetWritingDirection;
- (void)ensureWritingDirectionForConversion:(id)sender;
- (void)updateWritingDirectionFromAttributes:(NSDictionary *)attributes;
- (void)updateComposedString:(const Preedit *)preedit
              liveConversion:(bool)live_conversion
       zenzCorrectionApplied:(bool)zenz_correction_applied;
@end

namespace {
// Global object used as a singleton used as a proxy to receive messages from
// the renderer process.
RendererReceiver *gRendererReceiver = nil;

// TODO(horo): This value should be get from system configuration.
//  DoubleClickInterval can be get from NSEvent (MacOSX ver >= 10.6)
constexpr NSTimeInterval kDoubleTapInterval = 0.5;

constexpr int kMaxSurroundingLength = 20;
// Legacy generic surrounding-context acquisition keeps the historical client
// length cap because some applications make attributedSubstringFromRange:
// expensive on large documents. Zenz-specific acquisition is independently
// bounded to a small native range and does not inherit this document-size cap.
constexpr int kGenericSurroundingTextClientLengthLimit = 1000;

constexpr absl::string_view kRomanModeId = "com.apple.inputmethod.Roman";
constexpr absl::string_view kKatakanaModeId = "com.apple.inputmethod.Japanese.Katakana";
constexpr absl::string_view kHalfWidthKanaModeId = "com.apple.inputmethod.Japanese.HalfWidthKana";
constexpr absl::string_view kFullWidthRomanModeId = "com.apple.inputmethod.Japanese.FullWidthRoman";
constexpr absl::string_view kHiraganaModeId = "com.apple.inputmethod.Japanese";

CompositionMode GetCompositionMode(absl::string_view mode_id) {
  if (mode_id.empty()) {
    LOG(ERROR) << "mode_id is initialized.";
    return mozc::commands::DIRECT;
  }
  DLOG(INFO) << mode_id;

  // The information for ID names was available at
  // /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/System/Library/Frameworks/
  // Carbon.framework/Versions/A/Frameworks/HIToolbox.framework/Versions/A/Headers/TextServices.h
  // These IDs are also defined in Info.plist.
  if (mode_id == kRomanModeId) {
    return mozc::commands::HALF_ASCII;
  }
  if (mode_id == kKatakanaModeId) {
    return mozc::commands::FULL_KATAKANA;
  }
  if (mode_id == kHalfWidthKanaModeId) {
    return mozc::commands::HALF_KATAKANA;
  }
  if (mode_id == kFullWidthRomanModeId) {
    return mozc::commands::FULL_ASCII;
  }
  if (mode_id == kHiraganaModeId) {
    return mozc::commands::HIRAGANA;
  }

  LOG(ERROR) << "The code should not reach here.";
  return mozc::commands::DIRECT;
}

absl::string_view GetModeId(CompositionMode mode) {
  switch (mode) {
    case mozc::commands::DIRECT:
    case mozc::commands::HALF_ASCII:
      return kRomanModeId;
    case mozc::commands::FULL_KATAKANA:
      return kKatakanaModeId;
    case mozc::commands::HALF_KATAKANA:
      return kHalfWidthKanaModeId;
    case mozc::commands::FULL_ASCII:
      return kFullWidthRomanModeId;
    case mozc::commands::HIRAGANA:
      return kHiraganaModeId;
    default:
      LOG(ERROR) << "The code should not reach here.";
      return kRomanModeId;
  }
}

// The IDs are assigned by mozc_macos_qt_application in bazel/qt.bzl,
// using MACOS_BUNDLE_ID_PREFIX from config.bzl. Match only dictionary tools.
bool ShouldSuppressLiveConversion(absl::string_view bundle_id) {
  return bundle_id ==
             "org.mozc.inputmethod.Japanese.Tool.DictionaryCostInspector" ||
         bundle_id == "org.mozc.inputmethod.Japanese.Tool.DictionaryTool" ||
         bundle_id == "org.mozc.inputmethod.Japanese.Tool.WordRegisterDialog";
}

bool CanOpenLink(absl::string_view bundle_id) {
  // Should not open links during screensaver.
  return bundle_id != "com.apple.securityagent";
}

bool CanSelectedRange(absl::string_view bundle_id) {
  // Do not call selectedRange: method for the following
  // applications because it could lead to application crash.
  const bool is_supported = bundle_id != "com.microsoft.Excel" &&
                            bundle_id != "com.microsoft.Powerpoint" &&
                            bundle_id != "com.microsoft.Word";
  return is_supported;
}

bool CanDisplayModeSwitch(absl::string_view bundle_id) {
  // Do not call selectInputMode: method for the following
  // applications because it could cause some unexpected behavior.
  // MS-Word: When the display mode goes to ASCII but there is no
  // compositions, it goes to direct input mode instead of Half-ASCII
  // mode.  When the first composition character is alphanumeric (such
  // like pressing Shift-A at first), that character is directly
  // inserted into application instead of composition starting "A".
  return bundle_id != "com.microsoft.Word";
}

bool CanSurroundingText(absl::string_view bundle_id) {
  // Disables the surrounding text feature for the following application
  // because calling attributedSubstringFromRange to it is very heavy.
  return bundle_id != "com.evernote.Evernote";
}

bool HasLiveConversionReading(const Output &output) {
  return output.has_preedit() &&
         (output.live_conversion() || output.pre_live_conversion_reading());
}

bool ShouldDisplayRendererForOutput(const Output &output,
                                    bool show_conversion_status_indicator) {
  const bool status_visible = show_conversion_status_indicator &&
      output.has_preedit() && output.preedit().segment_size() > 0;
  return (output.has_candidate_window() &&
          output.candidate_window().candidate_size() > 0) ||
         HasLiveConversionReading(output) || status_visible;
}

bool ShouldSuppressCandidateWindowForLiveConversion(
    const Output &output, bool use_live_conversion) {
  if (!use_live_conversion ||
      !output.has_candidate_window() ||
      output.candidate_window().candidate_size() == 0 ||
      output.live_conversion()) {
    return false;
  }

  const mozc::commands::CandidateWindow &candidate_window =
      output.candidate_window();

  // focused_index is the protocol-level distinction between an actual
  // candidate-selection state and a passive suggestion state.  Do not infer
  // this state from the physical key or require a particular category.
  return !candidate_window.has_focused_index();
}

bool ShouldRecalculateRendererPosition(const RendererCommand &command,
                                       bool show_conversion_status_indicator) {
  return !command.visible() || (command.has_output() &&
      (HasLiveConversionReading(command.output()) ||
       (show_conversion_status_indicator &&
        command.output().has_preedit())));
}

int32_t GetRendererAnchorPosition(const Output &output) {
  // CandidateWindow::position is the protocol-defined position within the
  // composition.  Live conversion must not replace it with cursor - 1,
  // because doing so moves a suggestion toward the end of a multi-character
  // preedit.
  if (output.has_candidate_window()) {
    return output.candidate_window().position();
  }

  // A live-conversion ruby window can be displayed without a candidate
  // window.  Such a window is anchored to the start of the composition.
  return 0;
}

void SetRendererRectangle(
    const NSRect &line_rect, const NSPoint &baseline,
    RendererCommand::Rectangle *rectangle) {
  const int right_offset = line_rect.size.width;
  const int top_offset = -line_rect.size.height;

  rectangle->set_left(baseline.x);
  rectangle->set_right(baseline.x + right_offset);
  rectangle->set_top(baseline.y + top_offset);
  rectangle->set_bottom(baseline.y);
}

NSUInteger CodePointOffsetToUtf16Offset(NSString *text, uint32_t code_point_offset) {
  const NSUInteger length = [text length];
  NSUInteger utf16_offset = 0;
  uint32_t current_code_point = 0;
  while (utf16_offset < length && current_code_point < code_point_offset) {
    const unichar first = [text characterAtIndex:utf16_offset];
    ++utf16_offset;
    if (first >= 0xD800 && first <= 0xDBFF && utf16_offset < length) {
      const unichar second = [text characterAtIndex:utf16_offset];
      if (second >= 0xDC00 && second <= 0xDFFF) {
        ++utf16_offset;
      }
    }
    ++current_code_point;
  }
  return utf16_offset;
}
bool IsHighSurrogate(unichar value) {
  return value >= 0xD800 && value <= 0xDBFF;
}

bool IsLowSurrogate(unichar value) {
  return value >= 0xDC00 && value <= 0xDFFF;
}

NSString *TrimIncompleteSurrogateEdges(NSString *text) {
  if (text == nil) {
    return nil;
  }

  NSUInteger begin = 0;
  NSUInteger end = [text length];

  if (begin < end && IsLowSurrogate([text characterAtIndex:begin])) {
    ++begin;
  }
  if (begin < end && IsHighSurrogate([text characterAtIndex:end - 1])) {
    --end;
  }

  if (begin == 0 && end == [text length]) {
    return text;
  }
  return [text substringWithRange:NSMakeRange(begin, end - begin)];
}

// Some IMK clients report zero document length even at a nonzero
// insertion point. Only the interval strictly before that caret is known.
// Do not infer the end of the document or read through a selection.
std::optional<std::string> ReadLeftOfUnmeasuredCaret(
    id<IMKTextInput> client, NSRange caret, NSUInteger budget) {
  if (!client || caret.length != 0 || caret.location == 0 ||
      caret.location >= static_cast<NSUInteger>(NSNotFound) || !budget) {
    return std::nullopt;
  }
  const NSUInteger count = std::min(caret.location, budget);
  const NSRange range = NSMakeRange(caret.location - count, count);
  @try {
    NSString *raw = [[client attributedSubstringFromRange:range] string];
    if (!raw || [raw length] != count) return std::nullopt;
    if (!NSEqualRanges(caret, [client selectedRange])) return std::nullopt;
    // A leading low surrogate may be the far edge of our bounded window.
    // A dangling high surrogate at the caret is not a safe suffix.
    if (IsHighSurrogate([raw characterAtIndex:count - 1])) return std::nullopt;
    NSString *text = TrimIncompleteSurrogateEdges(raw);
    const char *bytes = [text UTF8String];
    if (!bytes || !*bytes || std::char_traits<char>::length(bytes) !=
                                [text lengthOfBytesUsingEncoding:NSUTF8StringEncoding]) {
      return std::nullopt;
    }
    return std::string(bytes);
  } @catch (NSException *exception) {
    (void)exception;
    return std::nullopt;
  }
}

}  // namespace

@implementation MozcImkInputController
#pragma mark accessors for testing
@synthesize keyCodeMap = keyCodeMap_;
@synthesize yenSignCharacter = yenSignCharacter_;
@synthesize mode = mode_;
@synthesize rendererCommand = rendererCommand_;
@synthesize replacementRange = replacementRange_;
@synthesize imkClientForTest = imkClientForTest_;
@synthesize useLiveConversionForTest = useLiveConversion_;
@synthesize useZenzContextAcquisitionForTest = useZenzContextAcquisition_;
@synthesize secureEventInputStateForTest = secureEventInputStateForTest_;
- (mozc::client::ClientInterface *)mozcClient {
  return mozcClient_.get();
}
- (void)setMozcClient:(std::unique_ptr<mozc::client::ClientInterface>)newMozcClient {
  mozcClient_ = std::move(newMozcClient);
}
- (mozc::renderer::RendererInterface *)renderer {
  return mozcRenderer_.get();
}
- (void)setRenderer:(std::unique_ptr<mozc::renderer::RendererInterface>)newRenderer {
  mozcRenderer_ = std::move(newRenderer);
}

#pragma mark object init/dealloc
// Initializer designated in IMKInputController. see:
// https://developer.apple.com/documentation/inputmethodkit/imkinputcontroller?language=objc

- (id)initWithServer:(IMKServer *)server delegate:(id)delegate client:(id)inputClient {
  // If server is nil, we are in the unit test environment.
  if (server == nil) {
    self = [super init];
    imkClientForTest_ = inputClient;
  } else {
    self = [super initWithServer:server delegate:delegate client:inputClient];
    imkClientForTest_ = nil;
  }
  if (!self) {
    return self;
  }
  keyCodeMap_ = [[KeyCodeMap alloc] init];
  replacementRange_ = NSMakeRange(NSNotFound, 0);
  originalString_ = [[NSMutableString alloc] init];
  composedString_ = [[NSMutableAttributedString alloc] init];
  cursorPosition_ = -1;
  useUnspecifiedSelectionRange_ = false;
  mode_ = mozc::commands::DIRECT;
  suppressSuggestion_ = false;
  yenSignCharacter_ = mozc::config::Config::YEN_SIGN;
  hasWritingDirection_ = false;
  verticalWriting_ = false;
  liveConversionAnchorLeft_ = 0;
  hasLiveConversionAnchorLeft_ = false;
  suppressLiveConversion_ = false;
  useLiveConversion_ = false;
  useConversionStatusIndicator_ = false;
  useZenzContextAcquisition_ = false;
  useMitsume_ = false;
  focusRevision_ = 1;
  secureEventInputStateForTest_ = (server == nil) ? 0 : -1;
  // Unit tests inject mock renderer/client objects immediately after
  // construction. Avoid creating production process/IPC dependencies in the
  // server == nil test environment.
  if (server != nil) {
    mozcRenderer_ = mozc::renderer::RendererClient::Create();
    mozcClient_ = mozc::client::ClientFactory::NewClient();
  }
  lastKeyDownTime_ = 0;
  lastKeyCode_ = 0;

  // We don't check the return value of NSBundle because it fails during tests.
  [[NSBundle mainBundle] loadNibNamed:@"Config" owner:self topLevelObjects:nil];
  const bool hasRuntimeDependencies =
      server == nil || (mozcRenderer_ != nullptr && mozcClient_ != nullptr);
  if (!originalString_ || !composedString_ || !hasRuntimeDependencies) {
    self = nil;
  } else {
    DLOG(INFO) << [[NSString
        stringWithFormat:@"initWithServer: %@ %@ %@", server, delegate, inputClient] UTF8String];
    if (mozcRenderer_ && !mozcRenderer_->Activate()) {
      LOG(ERROR) << "Cannot activate renderer";
      mozcRenderer_.reset();
    }
    [self setupClientBundle:inputClient];
    if (mozcClient_) {
      [self setupCapability];
    }
    RendererCommand::ApplicationInfo *applicationInfo = rendererCommand_.mutable_application_info();
    applicationInfo->set_process_id(::getpid());
    // thread_id and receiver_handle are not used currently in Mac but
    // set some values to prevent warning.
    applicationInfo->set_thread_id(0);
    applicationInfo->set_receiver_handle(0);
  }

  return self;
}

- (void)dealloc {
  [self cancelDelayedSessionCommand];
  keyCodeMap_ = nil;
  originalString_ = nil;
  composedString_ = nil;
  imkClientForTest_ = nil;
  mozcRenderer_.reset();
  mozcClient_.reset();
  DLOG(INFO) << "dealloc server";
}

- (id)client {
  if (imkClientForTest_) {
    return imkClientForTest_;
  }
  return [super client];
}

- (NSMenu *)menu {
  return menu_;
}

#pragma mark IMKStateSetting Protocol
// Currently it just ignores the following methods:
//   Modes, showPreferences, valueForTag
// They are described at
// https://developer.apple.com/documentation/inputmethodkit/imkstatesetting?language=objc

- (void)invalidateMitsumeFocus {
  mitsumePrefix_.reset();
  mitsumeClient_ = nil;
  focusRevision_ = focusRevision_ == std::numeric_limits<int32_t>::max()
                       ? 1
                       : focusRevision_ + 1;
}

- (void)activateServer:(id)sender {
  [self invalidateMitsumeFocus];
  if (useMitsume_) [self cancelDelayedSessionCommand];
  if (imkClientForTest_) {
    return;
  }
  [super activateServer:sender];
  [self setupClientBundle:sender];
  if (rendererCommand_.visible() && mozcRenderer_) {
    mozcRenderer_->ExecCommand(rendererCommand_);
  }
  [self handleConfig];
  if (secureEventInputStateForTest_ < 0) {
    mozc::typing_sound::WarmUp();
  }

  // Sets this controller as the active controller to receive messages from the renderer process.
  [gRendererReceiver setCurrentController:self];

  std::string window_name, window_owner;
  if (mozc::MacUtil::GetFrontmostWindowNameAndOwner(&window_name, &window_owner)) {
    DLOG(INFO) << "frontmost window name: \"" << window_name << "\" " << "owner: \"" << window_owner
               << "\"";
    suppressSuggestion_ = mozc::MacUtil::IsSuppressSuggestionWindow(window_name, window_owner);
  }

  DLOG(INFO) << kProductNameInEnglish << " client (" << self << "): activated for " << sender;
  DLOG(INFO) << "sender bundleID: " << clientBundle_;
}

- (void)deactivateServer:(id)sender {
  [keyCodeMap_ updateCommandBindings:nullptr];
  [self invalidateMitsumeFocus];
  [keyCodeMap_ resetModifierState];
  [self cancelDelayedSessionCommand];
  if (imkClientForTest_) {
    return;
  }

  RendererCommand clearCommand;
  clearCommand.set_type(RendererCommand::UPDATE);
  clearCommand.set_visible(false);
  clearCommand.clear_output();
  if (mozcRenderer_) {
    mozcRenderer_->ExecCommand(clearCommand);
  }
  DLOG(INFO) << kProductNameInEnglish << " client (" << self << "): deactivated";
  DLOG(INFO) << "sender bundleID: " << clientBundle_;
  [super deactivateServer:sender];
}

- (NSUInteger)recognizedEvents:(id)sender {
  // Because we want to handle single Shift key pressing later, now I
  // turned on NSFlagsChanged also.  NSEventMaskLeftMouseDown is for
  // committing the composition on a mouse click in |handleEvent:client:|.
  return NSEventMaskKeyDown | NSEventMaskFlagsChanged | NSEventMaskLeftMouseDown;
}

// This method is called when a user changes the input mode.
- (void)setValue:(id)value forTag:(long)tag client:(id)sender {
  if (imkClientForTest_) {
    return;
  }

  CompositionMode new_mode = [value isKindOfClass:[NSString class]]
                                 ? GetCompositionMode([value UTF8String])
                                 : mozc::commands::DIRECT;
  if (new_mode == mozc::commands::HALF_ASCII && [composedString_ length] == 0) {
    new_mode = mozc::commands::DIRECT;
  }

  [self switchMode:new_mode client:sender];
  [self handleConfig];
  [super setValue:value forTag:tag client:sender];
}

#pragma mark internal methods

- (void)handleConfig {
  [keyCodeMap_ updateCommandBindings:nullptr];
  // Get the config and set client-side behaviors
  Config config;
  if (!mozcClient_->GetConfig(&config)) {
    useMitsume_ = false;
    [self invalidateMitsumeFocus];
    LOG(ERROR) << "Cannot obtain the current config";
    return;
  }

  InputMode input_mode = ASCII;
  if (config.preedit_method() == Config::KANA) {
    input_mode = KANA;
  }
  [keyCodeMap_ setInputMode:input_mode];
  yenSignCharacter_ = config.yen_sign_character();
  useLiveConversion_ =
      config.use_live_conversion() && !suppressLiveConversion_;
  useConversionStatusIndicator_ = config.show_conversion_status_indicator();
  const bool mitsume = mozc::mitsume::MacNanoEnabled() &&
                       config.use_mitsume_unified_ranking() &&
                       !config.use_auto_conversion() && !config.incognito_mode() &&
                       !config.presentation_mode() &&
                       config.history_learning_level() == Config::DEFAULT_HISTORY;
  if (useMitsume_ != mitsume) [self invalidateMitsumeFocus];
  useMitsume_ = mitsume;
  // Avoid an extra TEST_SEND_KEY round trip for ordinary Mozc input.
  useZenzContextAcquisition_ =
      useLiveConversion_ && config.use_zenz_live_correction();

  if (config.use_japanese_layout()) {
    // Apple does not have "Japanese" layout actually -- here sets
    // "US" layout, which means US-ASCII layout or JIS layout
    // depending on which type of keyboard is actually connected.
    [[self client] overrideKeyboardWithKeyboardNamed:@"com.apple.keylayout.US"];
  }
}

- (void)setupClientBundle:(id)sender {
  NSString *bundleIdentifier = [sender bundleIdentifier];
  if (bundleIdentifier != nil && [bundleIdentifier length] > 0) {
    clientBundle_.assign([bundleIdentifier UTF8String]);
  }
}

- (void)setupCapability {
  Capability capability;
  // InputMethodKit creates one controller per client input session. Bind
  // this policy at capability setup, before the client creates its session.
  suppressLiveConversion_ = ShouldSuppressLiveConversion(clientBundle_);
  capability.set_suppress_live_conversion(suppressLiveConversion_);

  if (CanSelectedRange(clientBundle_)) {
    capability.set_text_deletion(Capability::DELETE_PRECEDING_TEXT);
  } else {
    capability.set_text_deletion(Capability::NO_TEXT_DELETION_CAPABILITY);
  }

  mozcClient_->set_client_capability(capability);
}

// Mode changes to direct and clean up the status.
- (void)switchModeToDirect:(id)sender {
  mode_ = mozc::commands::DIRECT;
  DLOG(INFO) << "Mode switch: HIRAGANA, KATAKANA, etc. -> DIRECT";
  KeyEvent keyEvent;
  Output output;
  keyEvent.set_special_key(mozc::commands::KeyEvent::OFF);
  mozcClient_->SendKey(keyEvent, &output);
  if (output.has_result()) {
    [self commitText:output.result().value().c_str() client:sender];
  }
  if ([composedString_ length] > 0) {
    [self updateComposedString:nullptr];
    [self clearCandidates];
  }
}

- (void)switchMode:(CompositionMode)new_mode client:(id)sender {
  if (mode_ == new_mode) {
    return;
  }

  if (new_mode == mozc::commands::DIRECT) {
    // Turn off the IME and commit the composing text.
    DLOG(INFO) << "Mode switch: HIRAGANA, KATAKANA, etc. -> DIRECT";
    KeyEvent keyEvent;
    Output output;
    keyEvent.set_special_key(mozc::commands::KeyEvent::OFF);
    mozcClient_->SendKey(keyEvent, &output);
    if (output.has_result()) {
      [self commitText:output.result().value().c_str() client:sender];
    }
    if ([composedString_ length] > 0) {
      [self updateComposedString:nullptr];
      [self clearCandidates];
    }
    mode_ = mozc::commands::DIRECT;
    return;
  }

  if (mode_ == mozc::commands::DIRECT) {
    // Turn on the IME as the mode is changed from DIRECT to an active mode.
    DLOG(INFO) << "Mode switch: DIRECT -> HIRAGANA, KATAKANA, etc.";
    KeyEvent keyEvent;
    Output output;
    keyEvent.set_special_key(mozc::commands::KeyEvent::ON);
    mozcClient_->SendKey(keyEvent, &output);
  }

  // Switch composition mode.
  DLOG(INFO) << "Switch composition mode.";
  SessionCommand command;
  command.set_type(mozc::commands::SessionCommand::SWITCH_COMPOSITION_MODE);
  command.set_composition_mode(new_mode);
  Output output;
  mozcClient_->SendCommand(command, &output);
  mode_ = new_mode;
}

- (void)switchDisplayMode {
  if (!CanDisplayModeSwitch(clientBundle_)) {
    return;
  }

  absl::string_view mode_id = GetModeId(mode_);
  [[self client] selectInputMode:[NSString stringWithUTF8String:mode_id.data()]];
}

- (void)commitText:(const char *)text client:(id)sender {
  if (text == nullptr) {
    return;
  }

  mitsumePrefix_.reset();
  [sender insertText:[NSString stringWithUTF8String:text] replacementRange:replacementRange_];
  replacementRange_ = NSMakeRange(NSNotFound, 0);
}

- (void)launchWordRegisterTool:(id)client {
  ::setenv(mozc::kWordRegisterEnvironmentName, "", 1);
  if (CanSelectedRange(clientBundle_)) {
    NSRange selectedRange = [client selectedRange];
    if (selectedRange.location != NSNotFound && selectedRange.length != NSNotFound &&
        selectedRange.length > 0) {
      NSString *text = [[client attributedSubstringFromRange:selectedRange] string];
      if (text != nil) {
        ::setenv(mozc::kWordRegisterEnvironmentName, [text UTF8String], 1);
      }
    }
  }
  MacProcess::LaunchMozcTool("word_register_dialog");
}

- (void)invokeReconvert:(const SessionCommand *)command client:(id)sender {
  if (!CanSelectedRange(clientBundle_)) {
    return;
  }

  NSRange selectedRange = [sender selectedRange];
  if (selectedRange.location == NSNotFound || selectedRange.length == NSNotFound) {
    // the application does not support reconversion.
    return;
  }

  DLOG(INFO) << selectedRange.location << ", " << selectedRange.length;
  SessionCommand sending_command;
  Output output;
  sending_command = *command;

  if (selectedRange.length == 0) {
    // Currently no range is selected for reconversion.  Tries to
    // invoke UNDO instead.
    [self invokeUndo:sender];
    return;
  }

  if (!sending_command.has_text()) {
    NSString *text = [[sender attributedSubstringFromRange:selectedRange] string];
    if (!text) {
      return;
    }
    sending_command.set_text([text UTF8String]);
  }

  if (mozcClient_->SendCommand(sending_command, &output)) {
    replacementRange_ = selectedRange;
    [self processOutput:&output client:sender];
  }
}

- (void)invokeUndo:(id)sender {
  if (!CanSelectedRange(clientBundle_)) {
    return;
  }

  NSRange selectedRange = [sender selectedRange];
  if (selectedRange.location == NSNotFound || selectedRange.length == NSNotFound ||
      // Some applications such like iTunes does not return NSNotFound
      // range but (0, 0).  However, the range starting with negative
      // location has to be invalid, then we can reject such apps.
      selectedRange.location == 0) {
    return;
  }

  DLOG(INFO) << selectedRange.location << ", " << selectedRange.length;
  SessionCommand command;
  Output output;
  command.set_type(SessionCommand::UNDO);
  if (mozcClient_->SendCommand(command, &output)) {
    [self processOutput:&output client:sender];
  }
}

- (void)processOutput:(const mozc::commands::Output *)output client:(id)sender {
  if (output == nullptr) {
    return;
  }
  if (!output->consumed()) {
    return;
  }

  DLOG(INFO) << output->Utf8DebugString();
  if (output->has_url()) {
    NSString *url = [NSString stringWithUTF8String:output->url().c_str()];
    [self openLink:[NSURL URLWithString:url]];
  }

  if (output->has_result()) {
    [self commitText:output->result().value().c_str() client:sender];
  }

  // Handles deletion range.  We do not even handle it for some
  // applications to prevent application crashes.
  if (output->has_deletion_range() && CanSelectedRange(clientBundle_)) {
    if ([composedString_ length] == 0 && replacementRange_.location == NSNotFound) {
      NSRange selectedRange = [sender selectedRange];
      const mozc::commands::DeletionRange &deletion_range = output->deletion_range();
      if (selectedRange.location != NSNotFound || selectedRange.length != NSNotFound ||
          selectedRange.location + deletion_range.offset() > 0) {
        // The offset is a negative value.  See protocol/commands.proto for
        // the details.
        selectedRange.location += deletion_range.offset();
        selectedRange.length += deletion_range.length();
        replacementRange_ = selectedRange;
      }
    } else {
      // We have to consider the case that there is already
      // composition and/or we already set the position of the
      // composition by replacementRange_.  We do nothing here at this
      // time because we already found that it will involve several
      // buggy behaviors with Carbon apps and MS Office.
      // TODO(mukai): find the right behavior.
    }
  }

  [keyCodeMap_ updateCommandBindings:output];
  [self updateComposedString:&(output->preedit())
                liveConversion:output->live_conversion()
         zenzCorrectionApplied:output->zenz_live_correction_applied()];
  [self updateCandidates:output];

  if (output->has_mode()) {
    CompositionMode new_mode = output->mode();
    // Do not allow HALF_ASCII with empty composition.  This should be
    // handled in the converter, but just in case.
    if (new_mode == mozc::commands::HALF_ASCII &&
        (!output->has_preedit() || output->preedit().segment_size() == 0)) {
      new_mode = mozc::commands::DIRECT;
      [self switchMode:new_mode client:sender];
    }
    if (new_mode != mode_) {
      mode_ = new_mode;
      [self switchDisplayMode];
    }
  }

  if (output->has_launch_tool_mode()) {
    switch (output->launch_tool_mode()) {
      case mozc::commands::Output::CONFIG_DIALOG:
        MacProcess::LaunchMozcTool("config_dialog");
        break;
      case mozc::commands::Output::DICTIONARY_TOOL:
        MacProcess::LaunchMozcTool("dictionary_tool");
        break;
      case mozc::commands::Output::WORD_REGISTER_DIALOG:
        [self launchWordRegisterTool:sender];
        break;
      default:
        // do nothing
        break;
    }
  }

  // Handle callbacks.
  if (output->has_callback() && output->callback().has_session_command()) {
    const Output::Callback &callback = output->callback();
    const SessionCommand &callback_command = callback.session_command();
    if (callback.has_delay_millisec() && callback.delay_millisec() > 0) {
      [self cancelDelayedSessionCommand];
      delayedSessionCommand_ = std::make_unique<SessionCommand>(callback_command);
      delayedSessionCommandClient_ = sender;
      const NSTimeInterval delay =
          static_cast<NSTimeInterval>(callback.delay_millisec()) / 1000.0;
      delayedSessionCommandTimer_ =
          [NSTimer scheduledTimerWithTimeInterval:delay
                                           target:self
                                         selector:@selector(delayedInvokeSessionCommandFromTimer:)
                                         userInfo:nil
                                          repeats:NO];
    } else {
      [self dispatchSessionCommand:&callback_command client:sender];
    }
  }
}

- (void)cancelDelayedSessionCommand {
  [delayedSessionCommandTimer_ invalidate];
  delayedSessionCommandTimer_ = nil;
  delayedSessionCommand_.reset();
  delayedSessionCommandClient_ = nil;
}

- (void)delayedInvokeSessionCommandFromTimer:(NSTimer *)timer {
  if (timer != delayedSessionCommandTimer_) {
    return;
  }
  if (!delayedSessionCommand_) {
    return;
  }

  SessionCommand command = *delayedSessionCommand_;
  id sender = delayedSessionCommandClient_;
  [self cancelDelayedSessionCommand];
  [self dispatchSessionCommand:&command client:sender];
}

- (void)dispatchSessionCommand:(const SessionCommand *)command client:(id)sender {
  // A callback may outlive the input conditions of the original key.
  // Recheck before resuming a macro or asking the client for its selection.
  if (command->type() == SessionCommand::RESUME_COMMAND_SEQUENCE ||
      command->type() == SessionCommand::CONVERT_REVERSE ||
      command->type() == SessionCommand::UNDO) {
    if (!sender || sender != [self client] || [self isSecureEventInputEnabledForContext]) {
      [keyCodeMap_ updateCommandBindings:nullptr];
      [keyCodeMap_ resetModifierState];
      [self invalidateMitsumeFocus];
      return;
    }
  }
  if (command->type() == SessionCommand::CONVERT_REVERSE) {
    [self invokeReconvert:command client:sender];
  } else if (command->type() == SessionCommand::UNDO) {
    [self invokeUndo:sender];
  } else {
    Output output_for_callback;
    mozc::commands::Context current;
    if (command->type() == SessionCommand::APPLY_LIVE_CONVERSION ||
        command->type() == SessionCommand::APPLY_ZENZ_LIVE_CORRECTION) {
      // A callback is not a key. Recheck the client and secure-input state,
      // and reuse the focus revision without a second document snapshot.
      if (!sender || sender != [self client] ||
          [self isSecureEventInputEnabledForContext]) {
        [self invalidateMitsumeFocus];
        return;
      }
      if (sender == mitsumeClient_) {
        current.set_revision(focusRevision_);
      }
    }
    if (command->type() == SessionCommand::APPLY_LIVE_CONVERSION &&
        sender && sender == [self client] &&
        ![self isSecureEventInputEnabledForContext]) {
      [self ensureWritingDirectionForConversion:sender];
      if (hasWritingDirection_ && verticalWriting_) {
        current.set_vertical_writing(true);
      }
    }
    const auto &context = current.has_revision() || current.has_vertical_writing()
                              ? current
                              : mozc::commands::Context::default_instance();
    if (mozcClient_->SendCommandWithContext(*command, context, &output_for_callback)) {
      [self processOutput:&output_for_callback client:sender];
    }
  }
}

#pragma mark Mozc Server methods

#pragma mark IMKServerInput Protocol
// Currently MozcImkInputController uses handleEvent:client:
// method to handle key events.  It does not support inputText:client:
// nor inputText:key:modifiers:client:.
// Because MozcImkInputController does not use IMKCandidates,
// the following methods are not needed to implement:
//   candidates
//
// The meaning of these methods are described at:
// https://developer.apple.com/documentation/inputmethodkit/imkserverinput?language=objc

- (NSAttributedString *)originalString:(id)sender {
  // IMK expects attributed text. Keep the mutable keystroke buffer private.
  return [[NSAttributedString alloc] initWithString:originalString_];
}

- (void)updateComposedString:(const Preedit *)preedit {
  [self updateComposedString:preedit liveConversion:false];
}

- (void)updateComposedString:(const Preedit *)preedit
              liveConversion:(bool)live_conversion {
  [self updateComposedString:preedit
                liveConversion:live_conversion
         zenzCorrectionApplied:false];
}

- (void)updateComposedString:(const Preedit *)preedit
              liveConversion:(bool)live_conversion
       zenzCorrectionApplied:(bool)zenz_correction_applied {
  if (!preedit || preedit->segment_size() == 0) mitsumePrefix_.reset();
  // If the last and the current composed string length is 0,
  // we don't update the composition.
  if (([composedString_ length] == 0) &&
      ((preedit == nullptr || preedit->segment_size() == 0))) {
    // No composition owns the cached writing direction at this point.  Clear
    // it even though there is no marked-text update to send to the client.
    [self resetWritingDirection];
    return;
  }

  [composedString_ deleteCharactersInRange:NSMakeRange(0, [composedString_ length])];
  cursorPosition_ = -1;
  useUnspecifiedSelectionRange_ = false;
  if (preedit != nullptr) {
    NSDictionary *highlightAttributes =
        [self markForStyle:kTSMHiliteSelectedConvertedText
                   atRange:NSMakeRange(NSNotFound, 0)];
    NSDictionary *underlineAttributes =
        [self markForStyle:kTSMHiliteConvertedText
                   atRange:NSMakeRange(NSNotFound, 0)];

    const bool whole_live =
        live_conversion && preedit->transliteration_scope() ==
                               Preedit::TRANSLITERATION_SCOPE_WHOLE;
    const bool focused_conversion =
        !live_conversion && preedit->transliteration_scope() ==
                                Preedit::TRANSLITERATION_SCOPE_FOCUSED;
    // Apply thin native clause styling to ordinary whole-scope live previews,
    // including one clause. Preserve the existing single-span presentation
    // of an applied Zenz correction (including the legacy multi-span case
    // with a pending roman tail). The client owns the actual underline drawing.
    const bool style_live_clauses =
        whole_live && (!zenz_correction_applied || preedit->segment_size() > 1);
    bool styled_retained_clause = false;
    for (size_t i = 0; i < preedit->segment_size(); ++i) {
      const Preedit::Segment &seg = preedit->segment(static_cast<int32_t>(i));
      NSString *seg_string = [NSString stringWithUTF8String:seg.value().c_str()];
      NSDictionary *attributes = nil;
      const bool retained_clause =
          live_conversion && !zenz_correction_applied &&
          seg.is_stable_mozc_clause();
      if ((style_live_clauses || retained_clause || focused_conversion) &&
          !seg.is_pending_roman() &&
          (seg.annotation() == Preedit::Segment::HIGHLIGHT ||
           seg.annotation() == Preedit::Segment::UNDERLINE)) {
        // A thick underline can be interpreted as a selected clause by a
        // text input client. Reserve it for explicitly focused conversion.
        const bool selected = focused_conversion &&
                              seg.annotation() == Preedit::Segment::HIGHLIGHT;
        const NSRange range =
            NSMakeRange([composedString_ length], [seg_string length]);
        NSMutableDictionary *clause =
            [[self markForStyle:(selected ? kTSMHiliteSelectedConvertedText
                                          : kTSMHiliteConvertedText)
                        atRange:range] mutableCopy];
        if (clause == nil) {
          clause = [NSMutableDictionary dictionary];
        }
        // Keep IMK's native attributes, including its marked-clause value.
        clause[NSUnderlineStyleAttributeName] =
            @(selected ? NSUnderlineStyleThick : NSUnderlineStyleSingle);
        attributes = clause;
        styled_retained_clause |= retained_clause;
      } else if (!live_conversion) {
        attributes = (seg.annotation() == Preedit::Segment::HIGHLIGHT)
                         ? highlightAttributes
                         : underlineAttributes;
      }
      NSAttributedString *seg_attributed_string =
          [[NSAttributedString alloc] initWithString:seg_string attributes:attributes];
      [composedString_ appendAttributedString:seg_attributed_string];
    }

    if (live_conversion && [composedString_ length] > 0) {
      if (whole_live || styled_retained_clause) {
        // Whole-scope and retained-clause live previews are unfocused.
        // Send a collapsed UTF-16 selection at its end, not an unspecified
        // selection that a text input client may interpret differently.
        cursorPosition_ = static_cast<int>([composedString_ length]);
      } else {
        // Preserve the existing selection behavior outside whole scope.
        useUnspecifiedSelectionRange_ = true;
      }
    } else {
      cursorPosition_ = static_cast<int>(
          CodePointOffsetToUtf16Offset([composedString_ string], preedit->cursor()));
    }
  }
  if ([composedString_ length] == 0) {
    [keyCodeMap_ updateCommandBindings:nullptr];
    [originalString_ setString:@""];
    replacementRange_ = NSMakeRange(NSNotFound, 0);
    [self resetWritingDirection];
  }

  // Update the composed string of the client applications.
  [[self client] setMarkedText:composedString_
                selectionRange:[self selectionRange]
              replacementRange:replacementRange_];
}

- (void)commitComposition:(id)sender {
  if ([composedString_ length] == 0) {
    DLOG(INFO) << "Nothing is committed.";
    return;
  }
  [self commitText:[[composedString_ string] UTF8String] client:sender];

  SessionCommand command;
  Output output;
  command.set_type(SessionCommand::SUBMIT);
  mozcClient_->SendCommand(command, &output);
  [self clearCandidates];
  [self updateComposedString:nullptr];
}

- (id)composedString:(id)sender {
  return composedString_;
}


- (void)clearCandidates {
  hasLiveConversionAnchorLeft_ = false;
  rendererCommand_.set_type(RendererCommand::UPDATE);
  rendererCommand_.set_visible(false);
  rendererCommand_.clear_output();
  if (mozcRenderer_) {
    mozcRenderer_->ExecCommand(rendererCommand_);
  }
}

// |selecrionRange| method is defined at IMKInputController class and
// means the position of cursor actually.
- (NSRange)selectionRange {
  if (useUnspecifiedSelectionRange_) {
    return NSMakeRange(NSNotFound, 0);
  }
  if (imkClientForTest_) {
    return NSMakeRange(cursorPosition_, 0);
  }

  return (cursorPosition_ == -1)
             ? [super selectionRange]  // default behavior defined at super class
             : NSMakeRange(cursorPosition_, 0);
}

- (void)resetWritingDirection {
  hasWritingDirection_ = false;
  verticalWriting_ = false;

  if (rendererCommand_.has_application_info() &&
      rendererCommand_.application_info().has_composition_target()) {
    rendererCommand_.mutable_application_info()
        ->mutable_composition_target()
        ->clear_vertical_writing();
  }
}

- (void)updateWritingDirectionFromAttributes:(NSDictionary *)attributes {
  // IMKTextOrientationName is returned by
  // attributesForCharacterIndex:lineHeightRectangle:.  Its NSNumber value is
  // YES for horizontal layout and NO for vertical layout.
  if (hasWritingDirection_ || attributes == nil) {
    return;
  }

  id orientation = attributes[IMKTextOrientationName];
  if (![orientation isKindOfClass:[NSNumber class]]) {
    return;
  }

  hasWritingDirection_ = true;
  verticalWriting_ = ![orientation boolValue];
  rendererCommand_.mutable_application_info()
      ->mutable_composition_target()
      ->set_vertical_writing(verticalWriting_);
}

// With suggestions hidden the renderer may not have measured the marked
// text yet. Query orientation only on conversion and never request text.
- (void)ensureWritingDirectionForConversion:(id)sender {
  if (hasWritingDirection_ || !sender || [composedString_ length] == 0 ||
      sender != [self client]) {
    return;
  }
  @try {
    NSRect rect = NSZeroRect;
    NSDictionary *attributes =
        [[self client] attributesForCharacterIndex:0 lineHeightRectangle:&rect];
    [self updateWritingDirectionFromAttributes:attributes];
  } @catch (NSException *exception) {
    // Clients may not implement IMK layout queries. Keep direction unknown.
    (void)exception;
  }
}

- (void)delayedUpdateCandidates {
  if (!mozcRenderer_) {
    return;
  }

  if (!rendererCommand_.has_output() ||
      !ShouldDisplayRendererForOutput(rendererCommand_.output(),
                                      useConversionStatusIndicator_)) {
    hasLiveConversionAnchorLeft_ = false;
    rendererCommand_.set_visible(false);
    mozcRenderer_->ExecCommand(rendererCommand_);
    return;
  }

  if (!HasLiveConversionReading(rendererCommand_.output())) {
    hasLiveConversionAnchorLeft_ = false;
  }

  // The candidate window position is not recalculated if the
  // candidate already appears on the screen.  Therefore, if a user
  // moves client application window by mouse, candidate window won't
  // follow the move of window.  This is done because:
  //  - some applications like Emacs or Google Chrome don't return the
  //    cursor position correctly.  The candidate window moves
  //    frequently with those application, which irritates users.
  //  - Kotoeri does this too.
  if (!ShouldRecalculateRendererPosition(rendererCommand_,
                                         useConversionStatusIndicator_)) {
    // Call ExecCommand anyway to update other information like candidate words.
    mozcRenderer_->ExecCommand(rendererCommand_);
    return;
  }

  rendererCommand_.set_visible(true);
  rendererCommand_.clear_conversion_status_preedit_bounds();

  NSRect preeditRect = NSZeroRect;
  const Output &output = rendererCommand_.output();
  const int32_t position = GetRendererAnchorPosition(output);

  // Some applications throw an exception from
  // attributesForCharacterIndex:lineHeightRectangle:.
  DLOG(INFO) << "attributesForCharacterIndex: " << position;
  @try {
    NSDictionary *clientData =
        [[self client] attributesForCharacterIndex:position
                              lineHeightRectangle:&preeditRect];
    [self updateWritingDirectionFromAttributes:clientData];

    // IMKBaseline is the left-bottom coordinate of the requested character.
    const NSPoint baseline = [clientData[@"IMKBaseline"] pointValue];

    int candidate_left = baseline.x;
    if (HasLiveConversionReading(output)) {
      if (!hasLiveConversionAnchorLeft_) {
        liveConversionAnchorLeft_ = baseline.x;
        hasLiveConversionAnchorLeft_ = true;
      }
      candidate_left = liveConversionAnchorLeft_;
    }

    SetRendererRectangle(
        preeditRect, NSMakePoint(candidate_left, baseline.y),
        rendererCommand_.mutable_preedit_rectangle());

    rendererCommand_.clear_conversion_status_preedit_bounds();
    // A character-specific line-height rectangle is NOT the entire preedit.
    // Ask for line fragments of the marked range, keeping the established
    // candidate anchor untouched. Some IMK hosts do not implement reliable
    // full-range geometry, so failure is an optional-data path.
    if (useConversionStatusIndicator_ && output.has_preedit() &&
        [composedString_ length] > 0) {
      @try {
        const NSRange marked = [[self client] markedRange];
        const NSUInteger length = [composedString_ length];
        if (marked.location != NSNotFound && marked.length == length &&
            marked.location <= NSUIntegerMax - marked.length &&
            length <= 1024 && position >= 0 &&
            static_cast<NSUInteger>(position) < length) {
          const NSUInteger end = NSMaxRange(marked);
          const NSRange anchor_range = NSMakeRange(
              marked.location + static_cast<NSUInteger>(position), 1);
          NSRect reference = [[self client]
              firstRectForCharacterRange:anchor_range actualRange:nullptr];
          reference = NSRectFromCGRect(
              CGRectStandardize(NSRectToCGRect(reference)));
          if (!NSIsEmptyRect(reference)) {
            NSRect total = NSZeroRect;
            NSUInteger cursor = marked.location;
            bool complete = false;
            // Bounded by line fragments, not characters, on ordinary hosts.
            for (int fragment = 0; fragment < 64 && cursor < end;
                 ++fragment) {
              NSRange actual = NSMakeRange(NSNotFound, 0);
              NSRect part = [[self client]
                  firstRectForCharacterRange:NSMakeRange(cursor, end - cursor)
                  actualRange:&actual];
              part = NSRectFromCGRect(
                  CGRectStandardize(NSRectToCGRect(part)));
              if (NSIsEmptyRect(part) || actual.location == NSNotFound ||
                  actual.length == 0 || actual.location > cursor ||
                  NSMaxRange(actual) <= cursor || NSMaxRange(actual) > end) {
                break;
              }
              total = cursor == marked.location ? part : NSUnionRect(total, part);
              cursor = NSMaxRange(actual);
              complete = cursor == end;
            }
            if (complete && std::isfinite(NSMinX(total)) &&
                std::isfinite(NSMaxX(total)) &&
                std::isfinite(NSMinY(total)) &&
                std::isfinite(NSMaxY(total)) &&
                std::isfinite(NSMinX(reference)) &&
                std::isfinite(NSMaxY(reference))) {
              // Use the anchor to translate and invert the Cocoa Y-axis into
              // the same legacy host coordinates as preedit_rectangle.
              const auto& anchor = rendererCommand_.preedit_rectangle();
              const double x0 = baseline.x - NSMinX(reference);
              const double y0 = anchor.top() + NSMaxY(reference);
              const double left = x0 + NSMinX(total);
              const double right = x0 + NSMaxX(total);
              const double top = y0 - NSMaxY(total);
              const double bottom = y0 - NSMinY(total);
              if (left < right && top < bottom &&
                  left >= std::numeric_limits<int32_t>::min() &&
                  right <= std::numeric_limits<int32_t>::max() &&
                  top >= std::numeric_limits<int32_t>::min() &&
                  bottom <= std::numeric_limits<int32_t>::max()) {
                auto* box = rendererCommand_
                    .mutable_conversion_status_preedit_bounds();
                box->set_left(static_cast<int32_t>(std::floor(left)));
                box->set_top(static_cast<int32_t>(std::floor(top)));
                box->set_right(static_cast<int32_t>(std::ceil(right)));
                box->set_bottom(static_cast<int32_t>(std::ceil(bottom)));
              }
            }
          }
        }
      } @catch (NSException *exception) {
        // The main renderer command and its anchor remain usable.
        DLOG(WARNING) << "Cannot obtain complete IMK preedit bounds: "
                      << [[exception name] UTF8String];
      }
    }

    rendererCommand_.clear_ruby_preedit_rectangle();

    if (HasLiveConversionReading(output)) {
      if (position == 0) {
        rendererCommand_.mutable_ruby_preedit_rectangle()->CopyFrom(
            rendererCommand_.preedit_rectangle());
      } else {
        // A passive suggestion may be anchored partway through the
        // composition. Ruby represents the reading of the entire preedit and
        // therefore needs the geometry of character index zero.
        NSRect rubyPreeditRect = NSZeroRect;
        NSDictionary *rubyClientData =
            [[self client] attributesForCharacterIndex:0
                                  lineHeightRectangle:&rubyPreeditRect];
        [self updateWritingDirectionFromAttributes:rubyClientData];
        const NSPoint rubyBaseline =
            [rubyClientData[@"IMKBaseline"] pointValue];

        SetRendererRectangle(
            rubyPreeditRect, rubyBaseline,
            rendererCommand_.mutable_ruby_preedit_rectangle());
      }
    }

  } @catch (NSException *exception) {
    LOG(ERROR) << "Exception from [" << clientBundle_ << "] " << [[exception name] UTF8String]
               << "," << [[exception reason] UTF8String];
  }

  mozcRenderer_->ExecCommand(rendererCommand_);
}

- (void)updateCandidates:(const Output *)output {
  if (output == nullptr) {
    [self clearCandidates];
    return;
  }

  const bool suppress_candidate_window =
      ShouldSuppressCandidateWindowForLiveConversion(
          *output, useLiveConversion_);
  if (suppress_candidate_window &&
      !output->pre_live_conversion_reading()) {
    [self clearCandidates];
    return;
  }

  rendererCommand_.set_type(RendererCommand::UPDATE);
  *rendererCommand_.mutable_output() = *output;
  if (suppress_candidate_window) {
    // Keep the pre-live reading output, but preserve the existing behavior of
    // suppressing the unfocused ordinary suggestion while live conversion is
    // enabled.
    rendererCommand_.mutable_output()->clear_candidate_window();
  }

  // Runs delayedUpdateCandidates in the next event loop.
  // This is because some applications like Google Docs with Chrome returns
  // incorrect cursor position if we call attributesForCharacterIndex here.
  [self performSelector:@selector(delayedUpdateCandidates) withObject:nil afterDelay:0];
}

- (void)openLink:(NSURL *)url {
  // Open a link specified by |url|.  Any opening link behavior should
  // call this method because it checks the capability of application.
  // On some application like login window of screensaver, opening
  // link behavior should not happen because it can cause some
  // security issues.
  if (CanOpenLink(clientBundle_)) {
    [[NSWorkspace sharedWorkspace] openURL:url];
  }
}

- (BOOL)fillSurroundingContext:(mozc::commands::Context *)context client:(id<IMKTextInput>)client {
  NSInteger totalLength = [client length];
  const bool overLimit = totalLength > kGenericSurroundingTextClientLengthLimit;
  if (totalLength < 0 || totalLength == NSNotFound ||
      (!useMitsume_ && (totalLength == 0 || overLimit))) {
    return false;
  }
  NSRange selectedRange = [client selectedRange];
  if (selectedRange.location == NSNotFound || selectedRange.length == NSNotFound) {
    return false;
  }
  // A caret at the start needs no substring, even in a long document.
  if (overLimit && (selectedRange.location != 0 || selectedRange.length != 0)) {
    return NO;
  }
  if (useMitsume_ && totalLength == 0 && selectedRange.location > 0) {
    const auto prefix = ReadLeftOfUnmeasuredCaret(client, selectedRange, kMaxSurroundingLength);
    if (!prefix) return NO;
    context->set_preceding_text(*prefix);
    return YES;
  }
  if (selectedRange.location > static_cast<NSUInteger>(totalLength) ||
      selectedRange.length > static_cast<NSUInteger>(totalLength) - selectedRange.location) {
    return NO;
  }
  if (useMitsume_ && selectedRange.location == 0) {
    // A verified document start has a valid empty prefix. Missing context
    // (unsupported app, invalid range or failed read) remains unavailable.
    context->set_preceding_text("");
    return YES;
  }
  NSRange precedingRange = NSMakeRange(0, selectedRange.location);
  if (selectedRange.location > kMaxSurroundingLength) {
    precedingRange =
        NSMakeRange(selectedRange.location - kMaxSurroundingLength, kMaxSurroundingLength);
  }
  NSString *precedingString = [[client attributedSubstringFromRange:precedingRange] string];
  if (!precedingString || [precedingString length] != precedingRange.length) return NO;
  NSString *prefix = TrimIncompleteSurrogateEdges(precedingString);
  const char *utf8 = [prefix UTF8String];
  if (!utf8 || std::char_traits<char>::length(utf8) !=
                   [prefix lengthOfBytesUsingEncoding:NSUTF8StringEncoding]) return NO;
  context->set_preceding_text(utf8);
  return YES;
}

- (BOOL)fillZenzSurroundingContext:(mozc::commands::Context *)context
                            client:(id<IMKTextInput>)client
                   precedingLength:(uint32_t)precedingLength
                   followingLength:(uint32_t)followingLength {
  if (context == nullptr || client == nil) {
    return false;
  }
  if (precedingLength == 0 && followingLength == 0) {
    return true;
  }

  const NSUInteger totalLength = [client length];
  if (totalLength == NSNotFound) {
    return false;
  }

  const NSRange selectedRange = [client selectedRange];
  if (selectedRange.location == NSNotFound ||
      selectedRange.length == NSNotFound) {
    return false;
  }

  if (totalLength == 0 && selectedRange.location > 0) {
    if (!precedingLength || selectedRange.length != 0 ||
        selectedRange.location >= static_cast<NSUInteger>(NSNotFound)) return NO;
    // Compute the existing Zenz budget over the known prefix only. The
    // following field must remain absent, even for a bidirectional request.
    const auto left = mozc::mac::GetZenzContextNativeRanges(
        selectedRange.location, selectedRange.location, 0, precedingLength, 0);
    if (!left || !left->preceding) return NO;
    const auto prefix = ReadLeftOfUnmeasuredCaret(client, selectedRange, left->preceding->length);
    if (!prefix) return NO;
    context->set_zenz_preceding_text(
        mozc::mac::TakeTrailingZenzContextCharacters(*prefix, precedingLength));
    return YES;
  }

  const std::optional<mozc::mac::ZenzContextNativeRanges> ranges =
      mozc::mac::GetZenzContextNativeRanges(
          static_cast<size_t>(totalLength),
          static_cast<size_t>(selectedRange.location),
          static_cast<size_t>(selectedRange.length), precedingLength,
          followingLength);
  if (!ranges.has_value()) {
    return false;
  }

  bool succeeded = true;

  if (precedingLength > 0 && ranges->preceding.has_value()) {
    if (context->has_preceding_text() &&
        mozc::Util::CharsLen(context->preceding_text()) >= precedingLength) {
      context->set_zenz_preceding_text(
          mozc::mac::TakeTrailingZenzContextCharacters(
              context->preceding_text(), precedingLength));
    } else {
      const mozc::mac::ZenzContextNativeRange range = *ranges->preceding;
      if (range.length == 0) {
        context->set_zenz_preceding_text("");
      } else {
        @try {
          NSString *nativeText =
              [[client attributedSubstringFromRange:NSMakeRange(
                           static_cast<NSUInteger>(range.location),
                           static_cast<NSUInteger>(range.length))]
                  string];
          nativeText = TrimIncompleteSurrogateEdges(nativeText);
          const char *utf8 =
              nativeText == nil ? nullptr : [nativeText UTF8String];
          if (utf8 == nullptr) {
            succeeded = false;
          } else {
            context->set_zenz_preceding_text(
                mozc::mac::TakeTrailingZenzContextCharacters(
                    utf8, precedingLength));
          }
        } @catch (NSException *exception) {
          LOG(ERROR)
              << "Exception while acquiring Zenz preceding context from ["
              << clientBundle_ << "]: " << [[exception reason] UTF8String];
          succeeded = false;
        }
      }
    }
  }

  if (followingLength > 0 && ranges->following.has_value()) {
    const mozc::mac::ZenzContextNativeRange range = *ranges->following;
    if (range.length == 0) {
      context->set_zenz_following_text("");
    } else {
      @try {
        NSString *nativeText =
            [[client attributedSubstringFromRange:NSMakeRange(
                         static_cast<NSUInteger>(range.location),
                         static_cast<NSUInteger>(range.length))]
                string];
        nativeText = TrimIncompleteSurrogateEdges(nativeText);
        const char *utf8 =
            nativeText == nil ? nullptr : [nativeText UTF8String];
        if (utf8 == nullptr) {
          succeeded = false;
        } else {
          context->set_zenz_following_text(
              mozc::mac::TakeLeadingZenzContextCharacters(
                  utf8, followingLength));
        }
      } @catch (NSException *exception) {
        LOG(ERROR)
            << "Exception while acquiring Zenz following context from ["
            << clientBundle_ << "]: " << [[exception reason] UTF8String];
        succeeded = false;
      }
    }
  }

  // The validated native ranges must describe an empty document, not a
  // selection spanning the document or a read that returned empty text.
  // Keep both explicit Zenz fields intact, including their fallback veto.
  if (useMitsume_ && succeeded && totalLength == 0 &&
      selectedRange.location == 0 && selectedRange.length == 0 &&
      precedingLength > 0 && followingLength > 0 && context->has_revision() &&
      context->has_preceding_text() && context->preceding_text().empty()) {
    context->set_verified_empty_surroundings(true);
  }
  return succeeded;
}

- (BOOL)isSecureEventInputEnabledForContext {
  if (secureEventInputStateForTest_ >= 0) {
    return secureEventInputStateForTest_ != 0;
  }
  return IsSecureEventInputEnabled();
}

- (BOOL)handleEvent:(NSEvent *)event client:(id)sender {
  if (event == nullptr || [event isEqual:[NSNull null]]) {
    return NO;
  }
  if ([event type] == NSEventTypeCursorUpdate) {
    [[self client] setMarkedText:composedString_
                  selectionRange:[self selectionRange]
                replacementRange:replacementRange_];
    return NO;
  }
  if ([event type] == NSEventTypeLeftMouseDown) {
    // IMKit commits the composition on a click by itself only for input
    // methods whose |recognizedEvents:| returns just NSEventMaskKeyDown.
    // Commits even when the click is inside of the composition because
    // clients end the marked text and move the caret there anyway.
    [self commitComposition:sender];
    // Returns NO to let the client move its own caret to the clicked position.
    return NO;
  }
  if ([event type] != NSEventTypeKeyDown && [event type] != NSEventTypeFlagsChanged) {
    return NO;
  }

  if (event.type == NSEventTypeFlagsChanged &&
      (event.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagShift)) &&
      (mode_ == mozc::commands::DIRECT || !composedString_.length || !sender ||
       sender != [self client] || [self isSecureEventInputEnabledForContext])) {
    [keyCodeMap_ updateCommandBindings:nullptr];
  }

  // Command shortcuts have their own input path: no raw-text append, typing
  // sound, surrounding text acquisition, or speculative TEST_SEND_KEY.
  if (event.type == NSEventTypeKeyDown && (event.modifierFlags & NSEventModifierFlagCommand)) {
    lastKeyDownTime_ = 0;
    if (mode_ == mozc::commands::DIRECT || composedString_.length == 0 ||
        !sender || sender != [self client] || [self isSecureEventInputEnabledForContext]) {
      [keyCodeMap_ updateCommandBindings:nullptr];
    }
    KeyEvent chord;
    if (![keyCodeMap_ getMozcKeyCodeFromKeyEvent:event toMozcKeyEvent:&chord]) return NO;
    chord.set_mode(mode_);
    mozc::commands::Context context;
    if (hasWritingDirection_ && verticalWriting_) context.set_vertical_writing(true);
    Output output;
    if (!mozcClient_->SendKeyWithContext(chord, context, &output) || !output.consumed()) {
      [keyCodeMap_ updateCommandBindings:nullptr];
      return NO;
    }
    [self processOutput:&output client:sender];
    return YES;
  }

  // Handle KANA key and EISU key.  We explicitly handles this here
  // for mode switch because some text area such like iPhoto person
  // name editor does not call setValue:forTag:client: method.
  // see:
  // http://www.google.com/support/forum/p/ime/thread?tid=3aafb74ff71a1a69&hl=ja&fid=3aafb74ff71a1a690004aa3383bc9f5d
  if ([event type] == NSEventTypeKeyDown) {
    NSTimeInterval currentTime = [[NSDate date] timeIntervalSince1970];
    const NSTimeInterval elapsedTime = currentTime - lastKeyDownTime_;
    const bool isDoubleTap =
        ([event keyCode] == lastKeyCode_) && (elapsedTime < kDoubleTapInterval);
    lastKeyDownTime_ = currentTime;
    lastKeyCode_ = [event keyCode];

    // these calling of switchMode: can be duplicated if the
    // application sends the setValue:forTag:client: and handleEvent:
    // at the same key event, but that's okay because switchMode:
    // method does nothing if the new mode is same as the current
    // mode.
    if ([event keyCode] == kVK_JIS_Kana) {
      [self switchMode:mozc::commands::HIRAGANA client:sender];
      [self switchDisplayMode];
      if (isDoubleTap) {
        SessionCommand command;
        command.set_type(SessionCommand::CONVERT_REVERSE);
        [self invokeReconvert:&command client:sender];
      }
    } else if ([event keyCode] == kVK_JIS_Eisu) {
      if (isDoubleTap) {
        SessionCommand command;
        command.set_type(SessionCommand::COMMIT_RAW_TEXT);
        [self sendCommand:command];
      }
      CompositionMode new_mode =
          ([composedString_ length] == 0) ? mozc::commands::DIRECT : mozc::commands::HALF_ASCII;
      [self switchMode:new_mode client:sender];
      [self switchDisplayMode];
    }
  }

  if ([keyCodeMap_ isModeSwitchingKey:event]) {
    [keyCodeMap_ updateCommandBindings:nullptr];
    // Special hack for Eisu/Kana keys.  Sometimes those key events
    // come to this method but we should ignore them because some
    // applications like PhotoShop is stuck.
    return YES;
  }

  // Get the Mozc key event
  KeyEvent keyEvent;
  if (![keyCodeMap_ getMozcKeyCodeFromKeyEvent:event toMozcKeyEvent:&keyEvent]) {
    // Modifier flags change (not submitted to the server yet), or
    // unsupported key pressed.
    return NO;
  }

  // If the key event is turn on event, the key event has to be sent
  // to the server anyway.
  if (mode_ == mozc::commands::DIRECT && !mozcClient_->IsDirectModeCommand(keyEvent)) {
    // Yen sign special hack: although the current mode is DIRECT,
    // backslash is sent instead of yen sign for JIS yen key with no
    // modifiers.  This behavior is based on the configuration.
    if ([event keyCode] == kVK_JIS_Yen && [event modifierFlags] == 0 &&
        yenSignCharacter_ == mozc::config::Config::BACKSLASH) {
      [self commitText:"\\" client:sender];
      return YES;
    }
    return NO;
  }

  // Send the key event to the server actually
  Output output;

  if (isprint(keyEvent.key_code())) {
    [originalString_ appendFormat:@"%c", keyEvent.key_code()];
  }

  mozc::commands::Context context;
  if (suppressSuggestion_) {
    // TODO(komatsu, horo): Support Google Omnibox too.
    context.add_experimental_features("google_search_box");
  }
  keyEvent.set_mode(mode_);

  const bool secureEventInput =
      [self isSecureEventInputEnabledForContext];
  if (!secureEventInput && (keyEvent.special_key() == KeyEvent::SPACE ||
                            keyEvent.key_code() == ' ')) {
    [self ensureWritingDirectionForConversion:sender];
  }
  if (hasWritingDirection_ && verticalWriting_) {
    context.set_vertical_writing(true);
  }

  // Optional feedback for typing events, including autorepeat. The audio
  // worker receives no key codes, text or surrounding context.
  if (secureEventInputStateForTest_ < 0 && !secureEventInput &&
      mode_ != mozc::commands::DIRECT &&
      [event type] == NSEventTypeKeyDown &&
      ([event modifierFlags] & (NSEventModifierFlagCommand |
                               NSEventModifierFlagControl |
                               NSEventModifierFlagOption)) == 0 &&
      (keyEvent.has_key_code() || keyEvent.has_key_string() ||
       keyEvent.special_key() == KeyEvent::SPACE ||
       keyEvent.special_key() == KeyEvent::ENTER ||
       keyEvent.special_key() == KeyEvent::BACKSPACE ||
       keyEvent.special_key() == KeyEvent::TAB)) {
    mozc::typing_sound::TryPlay();
  }

  const bool canAcquireSurroundingContext =
      [composedString_ length] == 0 &&
      CanSelectedRange(clientBundle_) &&
      CanSurroundingText(clientBundle_);

  if (secureEventInput) {
    // Match the Windows password-scope privacy boundary. Do not inspect
    // application surrounding text while macOS Secure Event Input is active.
    context.set_input_field_type(mozc::commands::Context::PASSWORD);
    [self invalidateMitsumeFocus];
  } else if (canAcquireSurroundingContext) {
    // Preserve the historical generic-context behavior as a best-effort path.
    @try {
      [self fillSurroundingContext:&context client:sender];
    } @catch (NSException *exception) {
      (void)exception;
      // A client can invalidate a range between the length and text calls.
      context.clear_preceding_text();
    }
  }

  // No new document read. Only the active IMK client on a normal key event.
  if (!secureEventInput && !suppressSuggestion_ && sender &&
      sender == [self client] && [event type] == NSEventTypeKeyDown &&
      mode_ != mozc::commands::DIRECT) {
    context.set_local_lexicon_normal_input(true);
    if (mitsumeClient_ != sender) {
      [self invalidateMitsumeFocus];
      mitsumeClient_ = sender;
    }
    context.set_revision(focusRevision_);
  }

  // IMK reads surrounding text only before marking. Reuse that bounded
  // snapshot for subsequent keys including Space, never the marked text or
  // extended Zenz fields. Session still validates context and eligibility.
  if (useMitsume_ && !secureEventInput && sender && sender == [self client]) {
    if (mitsumeClient_ != sender) {
      [self invalidateMitsumeFocus];
      mitsumeClient_ = sender;
    }
    if ([composedString_ length] == 0) {
      mitsumePrefix_.reset();
      if (context.has_preceding_text()) mitsumePrefix_ = context.preceding_text();
    } else if (mitsumePrefix_) {
      context.set_preceding_text(*mitsumePrefix_);
    }
    if (mitsumePrefix_) context.set_revision(focusRevision_);
  } else if (useMitsume_ && !secureEventInput) {
    [self invalidateMitsumeFocus];
  }

  // Zenz-specific acquisition is independently bounded, so a legacy generic
  // context failure (for example, a document longer than 1000 UTF-16 units)
  // must not suppress the TEST_SEND_KEY preflight.
  if (!secureEventInput && useZenzContextAcquisition_ &&
      canAcquireSurroundingContext) {
    Output testOutput;
    if (mozcClient_->TestSendKeyWithContext(keyEvent, context, &testOutput)) {
      const uint32_t precedingLength =
          testOutput.zenz_preceding_text_request_length();
      const uint32_t followingLength =
          testOutput.zenz_following_text_request_length();
      if (precedingLength > 0 || followingLength > 0) {
        [self fillZenzSurroundingContext:&context
                                  client:sender
                         precedingLength:precedingLength
                         followingLength:followingLength];
      }
    }
  }

  if (!mozcClient_->SendKeyWithContext(keyEvent, context, &output)) {
    [self invalidateMitsumeFocus];
    return NO;
  }
  if (!output.consumed()) mitsumePrefix_.reset();

  [self processOutput:&output client:sender];
  return output.consumed();
}

#pragma mark ControllerCallback
- (void)sendCommand:(const SessionCommand &)command {
  Output output;
  if (!mozcClient_->SendCommand(command, &output)) {
    return;
  }

  [self processOutput:&output client:[self client]];
}

- (void)outputResult:(const mozc::commands::Output &)output {
  if (!output.has_result()) {
    return;
  }
  [self commitText:output.result().value().c_str() client:[self client]];
}

#pragma mark callbacks
- (IBAction)reconversionClicked:(id)sender {
  SessionCommand command;
  command.set_type(SessionCommand::CONVERT_REVERSE);
  [self invokeReconvert:&command client:[self client]];
}

- (IBAction)configClicked:(id)sender {
  MacProcess::LaunchMozcTool("config_dialog");
}

- (IBAction)englishSpellingClicked:(id)sender {
  MacProcess::LaunchMozcTool("english_spelling_dictionary");
}

- (IBAction)dictionaryToolClicked:(id)sender {
  MacProcess::LaunchMozcTool("dictionary_tool");
}

- (IBAction)registerWordClicked:(id)sender {
  [self launchWordRegisterTool:[self client]];
}

- (IBAction)aboutDialogClicked:(id)sender {
  MacProcess::LaunchMozcTool("about_dialog");
}

+ (void)setGlobalRendererReceiver:(RendererReceiver *)rendererReceiver {
  gRendererReceiver = rendererReceiver;
}
@end

// An alias of MozcImkInputController for backward compatibility.
@implementation GoogleJapaneseInputController
@end
