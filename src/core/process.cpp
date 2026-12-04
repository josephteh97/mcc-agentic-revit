#include "core/process.hpp"

#include <windows.h>

#include <format>
#include <thread>

namespace mcc::core {

namespace {

std::wstring quote(const std::wstring& a) {
  if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
  std::wstring q = L"\"";
  int bs = 0;
  for (wchar_t c : a) {
    if (c == L'\\') { ++bs; continue; }
    if (c == L'"') q.append(bs * 2 + 1, L'\\');
    else q.append(bs, L'\\');
    bs = 0;
    q += c;
  }
  q.append(bs * 2, L'\\');
  return q + L"\"";
}

void drain(HANDLE h, std::string* out) {
  char buf[8192];
  DWORD n;
  while (ReadFile(h, buf, sizeof buf, &n, nullptr) && n > 0) out->append(buf, n);
}

}  // namespace

ProcessResult run_process(const std::filesystem::path& exe, const std::vector<std::wstring>& args,
                          std::chrono::milliseconds timeout, const std::filesystem::path& cwd) {
  ProcessResult r;
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE out_r, out_w, err_r, err_w;
  if (!CreatePipe(&out_r, &out_w, &sa, 0) || !CreatePipe(&err_r, &err_w, &sa, 0)) {
    r.error = std::format("CreatePipe failed ({})", GetLastError());
    return r;
  }
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

  std::wstring cmd = quote(exe.wstring());
  for (const auto& a : args) cmd += L" " + quote(a);
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = nul;
  si.hStdOutput = out_w;
  si.hStdError = err_w;
  PROCESS_INFORMATION pi{};
  BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                           cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
  CloseHandle(out_w);
  CloseHandle(err_w);
  CloseHandle(nul);
  if (!ok) {
    r.error = std::format("could not start {} (Win32 error {})", exe.string(), GetLastError());
    CloseHandle(out_r);
    CloseHandle(err_r);
    return r;
  }
  r.started = true;
  std::thread t_out(drain, out_r, &r.out), t_err(drain, err_r, &r.err);
  if (WaitForSingleObject(pi.hProcess, DWORD(timeout.count())) == WAIT_TIMEOUT) {
    r.timed_out = true;
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 5000);
  }
  GetExitCodeProcess(pi.hProcess, &r.exit_code);
  t_out.join();
  t_err.join();
  CloseHandle(out_r);
  CloseHandle(err_r);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return r;
}

}  // namespace mcc::core
