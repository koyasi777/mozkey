// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause
#include "mitsume/nano_win.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// Windows types must be declared before including bcrypt.h.
#include <bcrypt.h>
#include <wow64apiset.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/system_util.h"
#include "base/win32/wide_char.h"
#include "mitsume/nano_win_internal.h"
#include "mitsume/protocol.h"

namespace mozc::mitsume {
namespace {
using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;
class Handle {
 public:
  explicit Handle(HANDLE h = nullptr) : h_(h) {}
  ~Handle() { reset(); }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  HANDLE get() const { return h_; }
  bool valid() const { return h_ && h_ != INVALID_HANDLE_VALUE; }
  void reset(HANDLE h = nullptr) {
    if (valid()) ::CloseHandle(h_);
    h_ = h;
  }

 private:
  HANDLE h_;
};

DWORD Remaining(Deadline deadline) {
  const auto now = Clock::now();
  if (now >= deadline) return 0;
  return static_cast<DWORD>(std::min<int64_t>(
      std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count(),
      0x7fffffff));
}
bool Io(HANDLE pipe, bool write, void* data, DWORD size, Deadline deadline,
        DWORD* transferred) {
  if (Remaining(deadline) == 0) return false;
  Handle event(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!event.valid()) return false;
  OVERLAPPED op{};
  op.hEvent = event.get();
  const BOOL immediate = write ? ::WriteFile(pipe, data, size, nullptr, &op)
                               : ::ReadFile(pipe, data, size, nullptr, &op);
  if (!immediate) {
    if (::GetLastError() != ERROR_IO_PENDING) return false;
    if (::WaitForSingleObject(event.get(), Remaining(deadline)) !=
        WAIT_OBJECT_0) {
      // The OVERLAPPED and data must remain alive until cancellation completes.
      ::CancelIoEx(pipe, &op);
      DWORD ignored = 0;
      ::GetOverlappedResult(pipe, &op, &ignored, TRUE);
      return false;
    }
  }
  return ::GetOverlappedResult(pipe, &op, transferred, FALSE) &&
         *transferred != 0 && Remaining(deadline) != 0;
}
bool WriteFrame(HANDLE pipe, std::string& frame, Deadline deadline) {
  size_t cursor = 0;
  while (cursor < frame.size()) {
    DWORD n = 0;
    if (!Io(pipe, true, frame.data() + cursor,
            static_cast<DWORD>(frame.size() - cursor), deadline, &n))
      return false;
    cursor += n;
  }
  return true;
}
bool ReadFrame(HANDLE pipe, Deadline deadline, std::string* frame) {
  frame->clear();
  std::array<char, 4096> buf;
  while (frame->size() < kMaxResponseBytes) {
    DWORD n = 0;
    if (!Io(pipe, false, buf.data(), static_cast<DWORD>(buf.size()), deadline,
            &n))
      return false;
    const std::string_view chunk(buf.data(), n);
    const size_t newline = chunk.find('\n');
    if (newline != std::string_view::npos && newline != chunk.size() - 1)
      return false;
    const size_t bytes =
        newline == std::string_view::npos ? chunk.size() : newline;
    if (bytes > kMaxResponseBytes - frame->size()) return false;
    frame->append(chunk.data(), bytes);
    if (newline != std::string_view::npos) return true;
  }
  return false;
}

std::wstring PipeName() {
  std::array<unsigned char, 16> bytes{};
  if (::BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    return {};
  constexpr wchar_t hex[] = L"0123456789abcdef";
  std::wstring result = L"\\\\.\\pipe\\MozkeyMitsume-";
  for (auto b : bytes) {
    result += hex[b >> 4];
    result += hex[b & 15];
  }
  return result;
}
// The parent creates BOTH endpoints before spawn. Only the child end is
// inherited; neither the name nor an externally reachable server is used by
// the worker. Verify the connected client belongs to this parent process.
bool MakePipe(bool parent_writes, Handle* parent, Handle* child) {
  const std::wstring name = PipeName();
  if (name.empty()) return false;
  parent->reset(::CreateNamedPipeW(
      name.c_str(),
      (parent_writes ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND) |
          FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
      PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
          PIPE_REJECT_REMOTE_CLIENTS,
      1, 65536, 65536, 0, nullptr));
  if (!parent->valid()) return false;
  SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  child->reset(
      ::CreateFileW(name.c_str(), parent_writes ? GENERIC_READ : GENERIC_WRITE,
                    0, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!child->valid()) return false;
  // Client was opened above, so ConnectNamedPipe must observe the connected
  // endpoint. Use an OVERLAPPED even in the expected ERROR_PIPE_CONNECTED case.
  Handle event(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!event.valid()) return false;
  OVERLAPPED op{};
  op.hEvent = event.get();
  if (!::ConnectNamedPipe(parent->get(), &op)) {
    const DWORD error = ::GetLastError();
    if (error == ERROR_IO_PENDING) {
      ::CancelIoEx(parent->get(), &op);
      DWORD ignored = 0;
      ::GetOverlappedResult(parent->get(), &op, &ignored, TRUE);
      return false;
    }
    if (error != ERROR_PIPE_CONNECTED) return false;
  }
  ULONG pid = 0;
  return ::GetNamedPipeClientProcessId(parent->get(), &pid) &&
         pid == ::GetCurrentProcessId();
}

// CommandLineToArgvW/MSVC-compatible escaping including trailing backslashes.
std::wstring Quote(const std::wstring& arg) {
  std::wstring result = L"\"";
  size_t slashes = 0;
  for (wchar_t c : arg) {
    if (c == L'\\') {
      ++slashes;
      continue;
    }
    result.append(c == L'\"' ? slashes * 2 + 1 : slashes, L'\\');
    slashes = 0;
    result += c;
  }
  result.append(slashes * 2, L'\\');
  result += L'\"';
  return result;
}
bool Absolute(const std::wstring& path) {
  // A UNC or device path cannot be an installed Worker here.
  return path.size() >= 3 &&
         ((path[0] >= L'A' && path[0] <= L'Z') ||
          (path[0] >= L'a' && path[0] <= L'z')) &&
         path[1] == L':' && (path[2] == L'\\' || path[2] == L'/') &&
         path.find(L'\0') == std::wstring::npos;
}
class Attributes {
 public:
  ~Attributes() {
    if (ptr_) ::DeleteProcThreadAttributeList(ptr_);
  }
  bool Init(HANDLE* handles, size_t size) {
    SIZE_T bytes = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    if (!bytes) return false;
    storage_.resize((bytes + sizeof(std::max_align_t) - 1) /
                    sizeof(std::max_align_t));
    auto* p = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
    if (!::InitializeProcThreadAttributeList(p, 1, 0, &bytes)) return false;
    ptr_ = p;
    return ::UpdateProcThreadAttribute(ptr_, 0,
                                       PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       handles, size, nullptr, nullptr);
  }
  LPPROC_THREAD_ATTRIBUTE_LIST get() const { return ptr_; }

 private:
  std::vector<std::max_align_t> storage_;
  LPPROC_THREAD_ATTRIBUTE_LIST ptr_ = nullptr;
};
struct Process {
  Handle process;
  Handle input;
  Handle output;
  // Declared last so the kill-on-close job is closed first.
  Handle job;
};

bool Regular(const std::wstring& path, bool directory) {
  const DWORD attributes = ::GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         !(attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
         !!(attributes & FILE_ATTRIBUTE_DIRECTORY) == directory;
}

class DirectBackend final : public Backend {
 public:
  bool Start(Model model) override;
  void Stop() override { state_.reset(); }
  std::shared_ptr<const Evidence> Convert(
      const Query& query, const PublishForward& publish) override;

 private:
  std::unique_ptr<Process> state_;
  uint32_t next_ = 0;
};

bool DirectBackend::Start(Model model) {
  if (state_ && ::WaitForSingleObject(state_->process.get(), 0) == WAIT_TIMEOUT)
    return true;
  Stop();
  // Require both the installed server identity and a fixed relative layout.
  // Do not search PATH, environment overrides, profiles or model metadata.
  const std::wstring installed = win32::Utf8ToWide(SystemUtil::GetServerPath());
  std::wstring module(32768, L'\0');
  const DWORD n = ::GetModuleFileNameW(nullptr, module.data(),
                                       static_cast<DWORD>(module.size()));
  if (!n || n >= module.size()) return false;
  module.resize(n);
  if (!Absolute(installed) || !Absolute(module) ||
      ::CompareStringOrdinal(installed.c_str(), -1, module.c_str(), -1, TRUE) !=
          CSTR_EQUAL)
    return false;
  const auto directory = module.substr(0, module.find_last_of(L"\\/"));
  const auto root = directory + L"\\mitsume";
  if (!Regular(directory, true) || !Regular(root, true)) return false;
#ifdef MOZKEY_WINDOWS_MITSUME_UNIVERSAL
  USHORT process_machine = 0;
  USHORT native_machine = 0;
  if (!::IsWow64Process2(::GetCurrentProcess(), &process_machine,
                         &native_machine)) {
    return false;
  }
  const auto worker_dir =
      internal::UniversalWorkerDirectory(directory, native_machine, Regular);
  if (worker_dir.empty()) return false;
#else
  const auto& worker_dir = directory;
#endif
  const auto executable = worker_dir + L"\\mozkey_mitsume_worker.exe";
  const auto argument =
      root + (model == Model::kMedium ? L"\\medium" : L"\\nano");
  if (!Regular(executable, false) || !Regular(argument, true)) return false;
  for (const auto* file :
       {L"config.json", L"model.safetensors", L"vocab.json"}) {
    if (!Regular(argument + L"\\" + file, false)) return false;
  }
  const Deadline deadline = Clock::now() + std::chrono::seconds(5);
  auto child = std::make_unique<Process>();
  Handle child_in, child_out;
  if (!MakePipe(true, &child->input, &child_in) ||
      !MakePipe(false, &child->output, &child_out))
    return false;
  SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  Handle child_err(
      ::CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!child_err.valid()) return false;
  HANDLE inherited[] = {child_in.get(), child_out.get(), child_err.get()};
  Attributes attributes;
  if (!attributes.Init(inherited, sizeof(inherited))) return false;
  child->job.reset(::CreateJobObjectW(nullptr, nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!child->job.valid() ||
      !::SetInformationJobObject(child->job.get(),
                                 JobObjectExtendedLimitInformation, &limits,
                                 sizeof(limits)))
    return false;
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = child_in.get();
  si.StartupInfo.hStdOutput = child_out.get();
  si.StartupInfo.hStdError = child_err.get();
  si.lpAttributeList = attributes.get();
  PROCESS_INFORMATION pi{};
  std::wstring cmd = Quote(executable) + L" " + Quote(argument);
  if (Remaining(deadline) == 0 ||
      !::CreateProcessW(
          executable.c_str(), cmd.data(), nullptr, nullptr, TRUE,
          CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
          nullptr, worker_dir.c_str(), &si.StartupInfo, &pi))
    return false;
  child->process.reset(pi.hProcess);
  Handle thread(pi.hThread);
  if (!::AssignProcessToJobObject(child->job.get(), child->process.get())) {
    ::TerminateProcess(child->process.get(), 1);
    return false;
  }
  child_in.reset();
  child_out.reset();
  child_err.reset();
  if (::ResumeThread(thread.get()) == static_cast<DWORD>(-1)) return false;

  std::string frame;
  if (!ReadFrame(child->output.get(), deadline, &frame) ||
      !ParseReady(frame, model) || Remaining(deadline) == 0)
    return false;
  state_ = std::move(child);
  return true;
}

std::shared_ptr<const Evidence> DirectBackend::Convert(
    const Query& query, const PublishForward& publish) {
  if (!state_) return nullptr;
  if (++next_ == 0) ++next_;
  const auto deadline = Clock::now() + std::chrono::seconds(1);
  return ScoreQuery(
      next_, query, publish, [&](std::string& frame, std::string* reply) {
        return WriteFrame(state_->input.get(), frame, deadline) &&
               (!reply || ReadFrame(state_->output.get(), deadline, reply));
      });
}

}  // namespace

std::shared_ptr<Worker> MakeMitsumeWorker() {
  return MakeWorker(std::make_unique<DirectBackend>());
}
}  // namespace mozc::mitsume
