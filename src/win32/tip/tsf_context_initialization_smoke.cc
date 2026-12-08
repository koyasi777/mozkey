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
    {0xa3, 0x5b, 0x06, 0xea, 0x77, 0x18, 0x0a, 0x18}};

enum class Action { kShortcut, kLeftClick, kTranslatedKey };
constexpr int kSetupFailure = 2;
constexpr int kRegression = 1;

bool CheckResult(HRESULT result, const char* operation) {
  if (SUCCEEDED(result)) {
    return true;
  }
  fprintf(stderr, "%s failed (0x%08lX)\n", operation,
          static_cast<unsigned long>(result));
  return false;
}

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
  const int count =
      GetKeyboardLayoutList(static_cast<int>(layouts.size()), layouts.data());
  for (int i = 0; i < count; ++i) {
    if (LOWORD(reinterpret_cast<ULONG_PTR>(layouts[i])) ==
        TsfProfile::GetLangId()) {
      // Flags 0 affect only the calling thread.
      return ActivateKeyboardLayout(layouts[i], 0) != nullptr;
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
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          static_cast<LPCWSTR>(vtable), &module)) {
    return false;
  }
  wchar_t path[32768];
  const DWORD length = GetModuleFileNameW(module, path, ARRAYSIZE(path));
  if (length == 0 || length >= ARRAYSIZE(path)) {
    return false;
  }
  printf("TIP module: %ls\n", path);
  std::error_code error;
  return std::filesystem::equivalent(path, expected, error) && !error;
}

std::optional<bool> ImeIsOpen(ITfThreadMgr* thread) {
  ComPtr<ITfCompartmentMgr> compartments;
  ComPtr<ITfCompartment> compartment;
  if (FAILED(thread->QueryInterface(IID_PPV_ARGS(&compartments))) ||
      FAILED(compartments->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE,
                                          &compartment))) {
    return std::nullopt;
  }
  VARIANT value;
  VariantInit(&value);
  const HRESULT result = compartment->GetValue(&value);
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
  do {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    const auto open = ImeIsOpen(thread);
    if (!open || *open) {
      return open;
    }
    Sleep(10);
  } while (GetTickCount64() < deadline);
  return false;
}

std::optional<bool> PressShortcut(ITfKeystrokeMgr* keystrokes,
                                  ITfContext* context) {
  const TF_PRESERVEDKEY chord{VK_OEM_3, TF_MOD_ALT};
  GUID command{};
  if (keystrokes->GetPreservedKey(context, &chord, &command) != S_OK ||
      !IsEqualGUID(command, kSwitchInputMode)) {
    fprintf(stderr,
            "Alt+backtick is not bound to Mozkey in the text context\n");
    return std::nullopt;
  }
  BOOL handled = FALSE;
  const HRESULT simulated =
      keystrokes->SimulatePreservedKey(context, command, &handled);
  if (simulated != S_OK) {
    fprintf(stderr, "Could not simulate the preserved key (0x%08lX)\n",
            static_cast<unsigned long>(simulated));
    return std::nullopt;
  }
  return handled != FALSE;
}

std::optional<bool> PressTranslatedKey(ITfFunctionProvider* provider,
                                       ITfContext* context) {
  ComPtr<ITfKeyEventSink> sink;
  if (!CheckResult(provider->QueryInterface(IID_PPV_ARGS(&sink)),
                   "Resolve Mozkey key sink")) {
    return std::nullopt;
  }
  // Exercise the TIP handler used when Windows translates the shortcut to
  // the double-byte switch key, without injecting a system-wide keystroke.
  const LPARAM scan_code = MapVirtualKeyW(VK_OEM_3, MAPVK_VK_TO_VSC);
  const LPARAM key_details = (scan_code << 16) | 1;
  BOOL handled = FALSE;
  if (!CheckResult(
          sink->OnTestKeyDown(context, VK_DBE_DBCSCHAR, key_details, &handled),
          "OnTestKeyDown")) {
    return std::nullopt;
  }
  if (!handled) {
    return false;
  }
  handled = FALSE;
  if (!CheckResult(
          sink->OnKeyDown(context, VK_DBE_DBCSCHAR, key_details, &handled),
          "OnKeyDown")) {
    return std::nullopt;
  }
  return handled != FALSE;
}

std::optional<bool> ClickInputMode() {
  ComPtr<ITfLangBarItemMgr> items;
  ComPtr<ITfLangBarItem> item;
  ComPtr<ITfLangBarItemButton> button;
  TF_LANGBARITEMINFO info{};
  if (FAILED(CoCreateInstance(CLSID_TF_LangBarItemMgr, nullptr,
                              CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&items))) ||
      !items ||
      items->GetItem(GUID_LBI_INPUTMODE, &item) != S_OK || !item ||
      !CheckResult(item->GetInfo(&info), "Get input mode item info") ||
      !IsEqualGUID(info.clsidService, TsfProfile::GetTextServiceGuid()) ||
      !CheckResult(item.As(&button), "Resolve Mozkey input mode button")) {
    fprintf(stderr, "Could not find the Mozkey input mode button\n");
    return std::nullopt;
  }
  const POINT point{};
  const RECT rect{};
  return CheckResult(button->OnClick(TF_LBI_CLK_LEFT, point, &rect),
                     "Mozkey input mode left click");
}

int RunTest(bool restore, Action action, const wchar_t* expected) {
  TestSession session;
  TfClientId client_id = TF_CLIENTID_NULL;
  if (!CheckResult(
          CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(&session.thread)),
          "Create TSF thread manager") ||
      !CheckResult(session.thread->ActivateEx(
                       &client_id, TF_TMAE_NOACTIVATETIP |
                                       TF_TMAE_NOACTIVATEKEYBOARDLAYOUT),
                   "Activate TSF without the TIP")) {
    return kSetupFailure;
  }
  session.activated = true;
  ComPtr<ITfDocumentMgr> empty;
  ComPtr<ITfContext> context;
  TfEditCookie edit_cookie = TF_INVALID_EDIT_COOKIE;
  if (!CheckResult(session.thread->CreateDocumentMgr(&session.text),
                   "Create text document") ||
      !CheckResult(session.text->CreateContext(client_id, 0, nullptr, &context,
                                               &edit_cookie),
                   "Create pre-existing input context") ||
      !CheckResult(session.text->Push(context.Get()), "Push input context")) {
    return kSetupFailure;
  }
  session.text_pushed = true;
  if ((restore && !CheckResult(session.thread->CreateDocumentMgr(&empty),
                               "Create empty document")) ||
      !CheckResult(
          session.thread->SetFocus(restore ? empty.Get() : session.text.Get()),
          "Set TSF focus before activating Mozkey")) {
    return kSetupFailure;
  }
  if (!SelectJapaneseLayoutForTestThread()) {
    fprintf(stderr, "Japanese keyboard layout must already be loaded\n");
    return kSetupFailure;
  }

  ComPtr<ITfInputProcessorProfileMgr> profiles;
  ComPtr<ITfFunctionProvider> provider;
  if (!CheckResult(
          CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr,
                           CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&profiles)),
          "Create profile manager")) {
    return kSetupFailure;
  }
  const HRESULT activated = profiles->ActivateProfile(
      TF_PROFILETYPE_INPUTPROCESSOR, TsfProfile::GetLangId(),
      TsfProfile::GetTextServiceGuid(), TsfProfile::GetProfileGuid(), nullptr,
      TF_IPPMF_FORPROCESS);
  if (activated != S_OK) {
    fprintf(stderr, "Could not activate the Mozkey profile (0x%08lX)\n",
            static_cast<unsigned long>(activated));
    return kSetupFailure;
  }
  // Resolve the provider to load the TIP while the test's logical focus is
  // still on this document. The test has no foreground window.
  if (!CheckResult(session.thread->GetFunctionProvider(
                       TsfProfile::GetTextServiceGuid(), &provider),
                   "Load Mozkey TIP") ||
      !provider || !VerifyTipModule(provider.Get(), expected)) {
    fprintf(stderr, "Could not activate the requested Mozkey DLL\n");
    return kSetupFailure;
  }

  ComPtr<ITfDocumentMgr> focused;
  ComPtr<ITfContext> top;
  ComPtr<IUnknown> context_identity;
  ComPtr<IUnknown> top_identity;
  ComPtr<ITfKeystrokeMgr> keystrokes;
  GUID foreground{};
  if ((restore && !CheckResult(session.thread->SetFocus(session.text.Get()),
                               "Restore focus to existing text document")) ||
      session.thread->GetFocus(&focused) != S_OK || !focused ||
      focused->GetTop(&top) != S_OK || !top ||
      FAILED(context.As(&context_identity)) || FAILED(top.As(&top_identity)) ||
      top_identity.Get() != context_identity.Get() ||
      !CheckResult(session.thread.As(&keystrokes),
                   "Resolve TSF keystroke manager") ||
      keystrokes->GetForeground(&foreground) != S_OK ||
      !IsEqualGUID(foreground, TsfProfile::GetTextServiceGuid()) ||
      ImeIsOpen(session.thread.Get()) != std::optional(false)) {
    fprintf(stderr,
            "Expected original text context, active Mozkey, and closed IME\n");
    return kSetupFailure;
  }

  std::optional<bool> handled;
  switch (action) {
    case Action::kShortcut:
      handled = PressShortcut(keystrokes.Get(), context.Get());
      break;
    case Action::kLeftClick:
      handled = ClickInputMode();
      break;
    case Action::kTranslatedKey:
      handled = PressTranslatedKey(provider.Get(), context.Get());
      break;
  }
  if (!handled) {
    return kSetupFailure;
  }
  const auto opened = *handled ? WaitForImeOpen(session.thread.Get())
                               : std::optional {false};
  if (!opened) {
    fputs("Could not read whether the IME opened\n", stderr);
    return kSetupFailure;
  }
  if (!*opened) {
    fprintf(stderr, "Did not open the IME (input handler accepted: %s)\n",
            *handled ? "yes" : "no");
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
