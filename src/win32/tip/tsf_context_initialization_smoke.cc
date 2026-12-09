// Copyright 2026, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
// * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
// * Redistributions in binary form must reproduce the above copyright
// notice, this list of conditions and the following disclaimer in the
// documentation and/or other materials provided with the distribution.
// * Neither the name of Google Inc. nor the names of its contributors may
// be used to endorse or promote products derived from this software without
// specific prior written permission.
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

// Windows x64 smoke test for a pre-existing TSF input context. Run with Mozkey
// and the Japanese keyboard layout already configured on the test machine.
// Put the test manifest beside the mozc_tip64.dll being tested. The manifest
// selects that DLL only within the test process. Start a new process for each
// case so one input operation cannot initialize the context for another.

#include <ctffunc.h>
#include <ime.h>
#include <msctf.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

#include "win32/base/tsf_profile.h"

namespace {
using Microsoft::WRL::ComPtr;
using mozc::win32::TsfProfile;

constexpr GUID kSwitchInputMode = {
    0xf16b7d92,
    0x84b0,
    0x4ac6,
    {0xa3, 0x5b, 0x06, 0xea, 0x77, 0x18, 0x0a, 0x18}
};

enum class Action { kShortcut, kLeftClick, kTranslatedKey };
constexpr int kSetupFailure = 2;
constexpr int kRegression = 1;

bool CheckResult(HRESULT result, const char* operation) {
  if (SUCCEEDED(result)) {
    return true;
  }
  fprintf(stderr,
    "%s failed (0x%08lX)\n", 
    operation, static_cast<unsigned long>(result)
  );
  return false;
}

struct InputUnderTest {
  ITfContext* context;
  ITfThreadMgrEventSink* mozkey_events;

  bool ResetPrivateContext() const {
    // The TSF context stays attached and focused during Mozkey's cleanup.
    if (mozkey_events == nullptr) {
      return true;
    }
    const HRESULT pop_result = mozkey_events->OnPopContext(context);
    return CheckResult(pop_result, "Clear Mozkey private context");
  }
};

struct TestSession {
  ComPtr<ITfThreadMgrEx> thread;
  ComPtr<ITfDocumentMgr> text;
  bool activated = false;
  bool text_pushed = false;

  ~TestSession() {
    if (text_pushed) {
      text->Pop(TF_POPF_ALL);
    }
    if (activated) {
      thread->Deactivate();
    }
  }
};

bool SelectJapaneseLayoutForTestThread() {
  std::vector<HKL> layouts(GetKeyboardLayoutList(0, nullptr));
  if (layouts.empty()) {
    return false;
  }
  const int count = GetKeyboardLayoutList(
    static_cast<int>(layouts.size()), layouts.data()
  );
  for (int i = 0; i < count; ++i) {
    const HKL layout = layouts[i];
    const LANGID layout_language = LOWORD(reinterpret_cast<ULONG_PTR>(layout));
    if (layout_language == TsfProfile::GetLangId()) {
      // Flags 0 affect only the calling thread.
      return ActivateKeyboardLayout(layout, 0) != nullptr;
    }
  }
  return false;
}

bool VerifyTipModule(ITfFunctionProvider* provider, const wchar_t* expected) {
  // Verify the DLL implementing the TSF-loaded COM object. The DLL's mere
  // presence in the process would not prove TSF used the requested binary.
  const void* vtable {};
  std::memcpy(&vtable, static_cast<const void*>(provider), sizeof(vtable));
  HMODULE module {};
  constexpr DWORD kModuleLookupFlags =
    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
  const BOOL module_found = GetModuleHandleExW(
    kModuleLookupFlags, static_cast<LPCWSTR>(vtable), &module
  );
  if (!module_found) {
    return false;
  }
  wchar_t path[32768] {};
  const DWORD length = GetModuleFileNameW(module, path, ARRAYSIZE(path));
  if (length == 0 || length >= ARRAYSIZE(path)) {
    return false;
  }
  printf("TIP module: %ls\n", path);
  std::error_code error {};
  return std::filesystem::equivalent(path, expected, error) && !error;
}

std::optional<bool> ImeIsOpen(ITfThreadMgr* thread) {
  ComPtr<ITfCompartmentMgr> compartment_manager;
  const HRESULT compartment_manager_result = thread->QueryInterface(
    IID_PPV_ARGS(&compartment_manager)
  );
  if (FAILED(compartment_manager_result)) {
    return std::nullopt;
  }
  ComPtr<ITfCompartment> ime_open_close_compartment;
  const HRESULT compartment_result = compartment_manager->GetCompartment(
    GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &ime_open_close_compartment
  );
  if (FAILED(compartment_result)) {
    return std::nullopt;
  }
  VARIANT value {};
  VariantInit(&value);
  const HRESULT result = ime_open_close_compartment->GetValue(&value);
  std::optional<bool> open;
  if (result == S_FALSE && value.vt == VT_EMPTY) {
    open = false;
  }
  if (result == S_OK && value.vt == VT_I4) {
    open = V_I4(&value) != 0;
  }
  VariantClear(&value);
  return open;
}

std::optional<bool> WaitForImeOpen(ITfThreadMgr* thread) {
  // Left click can request an asynchronous TSF edit session.
  const ULONGLONG deadline = GetTickCount64() + 1000;
  MSG message {};
  do {
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (const auto open = ImeIsOpen(thread); !open || *open) {
      return open;
    }
    Sleep(10);
  } while (GetTickCount64() < deadline);
  return false;
}

std::optional<bool> PressShortcut(
    ITfKeystrokeMgr* keystrokes,
    const InputUnderTest& input
) {
  const TF_PRESERVEDKEY chord{VK_OEM_3, TF_MOD_ALT};
  GUID command {};
  const HRESULT lookup_result = keystrokes->GetPreservedKey(
    input.context, &chord, &command
  );
  if (lookup_result != S_OK || !IsEqualGUID(command, kSwitchInputMode)) {
    fprintf(
        stderr, "Alt+backtick is not bound to Mozkey in the text context\n"
    );
    return std::nullopt;
  }
  if (!input.ResetPrivateContext()) {
    return std::nullopt;
  }
  BOOL handled = FALSE;
  const HRESULT simulated = keystrokes->SimulatePreservedKey(
    input.context, command, &handled
  );
  if (simulated != S_OK) {
    fprintf(stderr,
      "Could not simulate the preserved key (0x%08lX)\n",
      static_cast<unsigned long>(simulated)
    );
    return std::nullopt;
  }
  return handled != FALSE;
}

std::optional<bool> PressTranslatedKey(
    ITfFunctionProvider* provider,
    const InputUnderTest& input
) {
  ComPtr<ITfKeyEventSink> sink;
  const HRESULT sink_result = provider->QueryInterface(IID_PPV_ARGS(&sink));
  if (!CheckResult(sink_result, "Resolve Mozkey key sink")) {
    return std::nullopt;
  }
  // Exercise the TIP handler used when Windows translates the shortcut to
  // the double-byte switch key, without injecting a system-wide keystroke.
  const LPARAM scan_code = MapVirtualKeyW(VK_OEM_3, MAPVK_VK_TO_VSC);
  const LPARAM key_details = (scan_code << 16) | 1;
  BOOL handled = FALSE;
  if (!input.ResetPrivateContext()) {
    return std::nullopt;
  }
  const HRESULT test_key_down_result = sink->OnTestKeyDown(
    input.context, VK_DBE_DBCSCHAR, key_details, &handled
  );
  if (!CheckResult(test_key_down_result, "OnTestKeyDown")) {
    return std::nullopt;
  }
  if (!handled) {
    return false;
  }
  handled = FALSE;
  const HRESULT key_down_result = sink->OnKeyDown(
    input.context, VK_DBE_DBCSCHAR, key_details, &handled
  );
  if (!CheckResult(key_down_result, "OnKeyDown")) {
    return std::nullopt;
  }
  return handled != FALSE;
}

std::optional<bool> ClickInputMode(const InputUnderTest& input) {
  ComPtr<ITfLangBarItemMgr> items;
  ComPtr<ITfLangBarItem> item;
  ComPtr<ITfLangBarItemButton> button;
  TF_LANGBARITEMINFO info{};
  const HRESULT manager_result = CoCreateInstance(
    CLSID_TF_LangBarItemMgr, nullptr,
    CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&items)
  );
  if (!CheckResult(manager_result, "Create language bar item manager") ||
      !items) {
    return std::nullopt;
  }
  const HRESULT item_result = items->GetItem(GUID_LBI_INPUTMODE, &item);
  if (item_result != S_OK || !item) {
    fputs("Could not find the input mode item\n", stderr);
    return std::nullopt;
  }
  if (!CheckResult(item->GetInfo(&info), "Get input mode item info")) {
    return std::nullopt;
  }
  if (!IsEqualGUID(info.clsidService, TsfProfile::GetTextServiceGuid())) {
    fputs("Input mode item does not belong to Mozkey\n", stderr);
    return std::nullopt;
  }
  if (!CheckResult(item.As(&button), "Resolve Mozkey input mode button")) {
    return std::nullopt;
  }
  if (!input.ResetPrivateContext()) {
    return std::nullopt;
  }
  const POINT point {};
  const RECT rect {};
  const HRESULT click_result = button->OnClick(TF_LBI_CLK_LEFT, point, &rect);
  return CheckResult(click_result, "Mozkey input mode left click");
}

int RunTest(bool restore, Action action, const wchar_t* expected) {
  TestSession session{};
  TfClientId client_id = TF_CLIENTID_NULL;
  const HRESULT thread_manager_result = CoCreateInstance(
    CLSID_TF_ThreadMgr,
    nullptr,
    CLSCTX_INPROC_SERVER,
    IID_PPV_ARGS(&session.thread)
  );
  if (!CheckResult(thread_manager_result, "Create TSF thread manager")) {
    return kSetupFailure;
  }
  constexpr DWORD kActivationFlags =
    TF_TMAE_NOACTIVATETIP | TF_TMAE_NOACTIVATEKEYBOARDLAYOUT;
  const HRESULT activation_result =
    session.thread->ActivateEx(&client_id, kActivationFlags);
  if (!CheckResult(activation_result, "Activate TSF without the TIP")) {
    return kSetupFailure;
  }
  session.activated = true;
  ComPtr<ITfDocumentMgr> empty;
  ComPtr<ITfContext> context;
  TfEditCookie edit_cookie = TF_INVALID_EDIT_COOKIE;
  const HRESULT document_result =
    session.thread->CreateDocumentMgr(&session.text);
  if (!CheckResult(document_result, "Create text document")) {
    return kSetupFailure;
  }
  const HRESULT context_result = session.text->CreateContext(
    client_id, 0, nullptr, &context, &edit_cookie
  );
  if (!CheckResult(context_result, "Create pre-existing input context")) {
    return kSetupFailure;
  }
  if (!CheckResult(session.text->Push(context.Get()), "Push input context")) {
    return kSetupFailure;
  }
  session.text_pushed = true;
  if (restore) {
    const HRESULT empty_document_result =
      session.thread->CreateDocumentMgr(&empty);
    if (!CheckResult(empty_document_result, "Create empty document")) {
      return kSetupFailure;
    }
  }
  ITfDocumentMgr* initial_focus = restore ? empty.Get() : session.text.Get();
  const HRESULT initial_focus_result = session.thread->SetFocus(initial_focus);
  if (
    !CheckResult(initial_focus_result, "Set focus before activating Mozkey")
  ) {
    return kSetupFailure;
  }
  if (!SelectJapaneseLayoutForTestThread()) {
    fprintf(stderr, "Japanese keyboard layout must already be loaded\n");
    return kSetupFailure;
  }

  ComPtr<ITfInputProcessorProfileMgr> profiles;
  ComPtr<ITfFunctionProvider> provider;
  const HRESULT profile_manager_result = CoCreateInstance(
    CLSID_TF_InputProcessorProfiles,
    nullptr,
    CLSCTX_INPROC_SERVER,
    IID_PPV_ARGS(&profiles)
  );
  if (!CheckResult(profile_manager_result, "Create profile manager")) {
    return kSetupFailure;
  }
  const HRESULT activated = profiles->ActivateProfile(
      TF_PROFILETYPE_INPUTPROCESSOR, TsfProfile::GetLangId(),
      TsfProfile::GetTextServiceGuid(), TsfProfile::GetProfileGuid(), nullptr,
      TF_IPPMF_FORPROCESS
  );
  if (activated != S_OK) {
    fprintf(stderr,
      "Could not activate the Mozkey profile (0x%08lX)\n",
      static_cast<unsigned long>(activated)
    );
    return kSetupFailure;
  }
  // Resolve the provider to load the TIP while the test's logical focus is
  // still on this document. The test has no foreground window.
  const HRESULT provider_result = session.thread->GetFunctionProvider(
      TsfProfile::GetTextServiceGuid(), &provider
  );
  if (!CheckResult(provider_result, "Load Mozkey TIP")) {
    return kSetupFailure;
  }
  if (!provider || !VerifyTipModule(provider.Get(), expected)) {
    fprintf(stderr, "Could not activate the requested Mozkey DLL\n");
    return kSetupFailure;
  }

  if (restore) {
    const HRESULT restore_focus_result =
        session.thread->SetFocus(session.text.Get());
    if (!CheckResult(restore_focus_result, "Restore focus to text document")) {
      return kSetupFailure;
    }
  }

  ComPtr<ITfDocumentMgr> focused;
  if (session.thread->GetFocus(&focused) != S_OK || !focused) {
    fputs("Could not get the focused TSF document\n", stderr);
    return kSetupFailure;
  }
  ComPtr<ITfContext> top;
  if (focused->GetTop(&top) != S_OK || !top) {
    fputs("Could not get the top TSF context\n", stderr);
    return kSetupFailure;
  }
  ComPtr<IUnknown> context_identity;
  ComPtr<IUnknown> top_identity;
  if (FAILED(context.As(&context_identity)) ||
      FAILED(top.As(&top_identity)) ||
      top_identity.Get() != context_identity.Get()
  ) {
    fputs("Expected the original text context\n", stderr);
    return kSetupFailure;
  }
  ComPtr<ITfKeystrokeMgr> keystrokes;
  if (!CheckResult(
        session.thread.As(&keystrokes),
        "Resolve keystroke manager"
  )) {
    return kSetupFailure;
  }
  GUID foreground {};
  const HRESULT foreground_result = keystrokes->GetForeground(&foreground);
  if (foreground_result != S_OK ||
      !IsEqualGUID(foreground, TsfProfile::GetTextServiceGuid())
  ) {
    fputs("Expected Mozkey to be the foreground text service\n", stderr);
    return kSetupFailure;
  }
  const auto initially_open = ImeIsOpen(session.thread.Get());
  if (initially_open != std::optional{false}) {
    fputs("Expected the IME to be closed before input\n", stderr);
    return kSetupFailure;
  }

  ComPtr<ITfThreadMgrEventSink> mozkey_events;
  if (restore) {
    // Mozkey keys its private state by ITfContext pointer. 
    // The left click retrieves the base context,
    // while focus handling uses the top context.
    ComPtr<ITfContext> base_context;
    const HRESULT base_result = focused->GetBase(&base_context);
    if (base_result != S_OK ||
        base_context.Get() != context.Get() ||
        top.Get() != context.Get()
    ) {
      fputs("Expected the same context pointer for focus and input\n", stderr);
      return kSetupFailure;
    }
    if (!CheckResult(
          provider.As(&mozkey_events),
          "Resolve Mozkey document sink"
    )) {
      return kSetupFailure;
    }
  }

  const InputUnderTest input{context.Get(), mozkey_events.Get()};
  std::optional<bool> handled {};
  switch (action) {
    case Action::kShortcut:
      handled = PressShortcut(keystrokes.Get(), input);
      break;
    case Action::kLeftClick:
      handled = ClickInputMode(input);
      break;
    case Action::kTranslatedKey:
      handled = PressTranslatedKey(provider.Get(), input);
      break;
  }
  if (!handled) {
    return kSetupFailure;
  }
  const auto opened = *handled
      ? WaitForImeOpen(session.thread.Get())
      : std::optional{false};
  if (!opened) {
    fputs("Could not read whether the IME opened\n", stderr);
    return kSetupFailure;
  }
  if (!*opened) {
    fprintf(stderr,
      "Did not open the IME (input handler accepted: %s)\n",
      *handled ? "yes" : "no"
    );
    return kRegression;
  }
  puts("IME opened");
  return 0;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 5) {
    fputws(
        L"usage: tsf_context_initialization_smoke_x64 {focused|restored} "
        L"{key|left|translated} manifest expected-dll\n",
        stderr);
    return kSetupFailure;
  }
  const std::wstring_view phase {argv[1]};
  const bool restore = phase == L"restored";
  if (!restore && phase != L"focused") {
    return kSetupFailure;
  }
  const std::wstring_view operation {argv[2]};
  Action action;
  if (operation == L"key") {
    action = Action::kShortcut;
  } else if (operation == L"left") {
    action = Action::kLeftClick;
  } else if (operation == L"translated") {
    action = Action::kTranslatedKey;
  } else {
    return kSetupFailure;
  }

  ACTCTXW activation{};
  activation.cbSize = sizeof(activation);
  activation.lpSource = argv[3];
  HANDLE context = CreateActCtxW(&activation);
  if (context == INVALID_HANDLE_VALUE) {
    fprintf(stderr, "Cannot load COM test manifest (%lu)\n", GetLastError());
    return kSetupFailure;
  }
  ULONG_PTR cookie{};
  int result = kSetupFailure;
  if (ActivateActCtx(context, &cookie)) {
    if (CheckResult(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED),
                    "Initialize COM")) {
      result = RunTest(restore, action, argv[4]);
      CoUninitialize();
    }
    DeactivateActCtx(0, cookie);
  } else {
    fprintf(stderr, "Cannot activate COM test manifest (%lu)\n",
            GetLastError());
  }
  ReleaseActCtx(context);
  return result;
}
