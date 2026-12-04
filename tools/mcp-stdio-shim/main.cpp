// mcc-mcp-stdio: lets standard MCP clients (Claude Desktop / Claude Code) talk to a running
// MCC BIM Studio. It relays newline-delimited JSON-RPC between stdin/stdout and the app's named pipe.
//
//   mcc-mcp-stdio.exe [--pipe \\.\pipe\mcc-bim-studio-mcp]
//
// If the app is not running, every request is answered with an MCP error saying so.
#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <iostream>
#include <string>
#include <thread>

namespace {

std::wstring widen(const std::string& s) {
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
  std::wstring w(n ? n - 1 : 0, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
  return w;
}

std::string narrow(const std::wstring& w) {
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
  std::string s(n ? n - 1 : 0, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
  return s;
}

std::string json_escape(const std::string& s) {
  std::string o;
  for (char c : s) {
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if (c == '\n') o += "\\n";
    else o += c;
  }
  return o;
}

// Extracts the raw JSON value of "id" from a request line (enough for error replies; no JSON library needed).
std::string extract_id(const std::string& line) {
  auto k = line.find("\"id\"");
  if (k == std::string::npos) return "";
  auto c = line.find(':', k);
  if (c == std::string::npos) return "";
  auto b = line.find_first_not_of(" \t", c + 1);
  if (b == std::string::npos) return "";
  if (line[b] == '"') {
    auto e = b + 1;
    while (e < line.size() && !(line[e] == '"' && line[e - 1] != '\\')) ++e;
    return line.substr(b, e - b + 1);
  }
  auto e = line.find_first_of(",}", b);
  return line.substr(b, e - b);
}

int run_not_running(const std::wstring& pipe) {
  std::string msg = "MCC BIM Studio is not running (named pipe " + narrow(pipe) +
                    " not found). Start MccBimStudio.exe and reconnect.";
  std::string line;
  while (std::getline(std::cin, line)) {
    std::string id = extract_id(line);
    if (id.empty()) continue;  // notification: no reply
    std::string reply = "{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"error\":{\"code\":-32000,\"message\":\"" +
                        json_escape(msg) + "\"}}\n";
    std::fwrite(reply.data(), 1, reply.size(), stdout);
    std::fflush(stdout);
  }
  return 1;
}

bool overlapped_io(HANDLE h, bool write, char* data, DWORD len, DWORD& done) {
  OVERLAPPED ov{};
  ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  BOOL ok = write ? WriteFile(h, data, len, nullptr, &ov) : ReadFile(h, data, len, nullptr, &ov);
  if (!ok && GetLastError() != ERROR_IO_PENDING) {
    CloseHandle(ov.hEvent);
    return false;
  }
  ok = GetOverlappedResult(h, &ov, &done, TRUE);
  CloseHandle(ov.hEvent);
  return ok != 0;
}

}  // namespace

int main(int argc, char** argv) {
  _setmode(_fileno(stdout), _O_BINARY);
  _setmode(_fileno(stdin), _O_BINARY);
  std::wstring pipe = L"\\\\.\\pipe\\mcc-bim-studio-mcp";
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--pipe" && i + 1 < argc) pipe = widen(argv[++i]);
    else {
      std::fprintf(stderr, "usage: mcc-mcp-stdio [--pipe NAME]\n");
      return 64;
    }
  }

  HANDLE h = INVALID_HANDLE_VALUE;
  for (int attempt = 0; attempt < 50; ++attempt) {
    h = CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h != INVALID_HANDLE_VALUE) break;
    DWORD err = GetLastError();
    if (err == ERROR_PIPE_BUSY) {
      WaitNamedPipeW(pipe.c_str(), 200);
      continue;
    }
    if (err == ERROR_FILE_NOT_FOUND) return run_not_running(pipe);
    std::fprintf(stderr, "mcc-mcp-stdio: cannot open %s (Win32 error %lu)\n", narrow(pipe).c_str(), err);
    return 1;
  }
  if (h == INVALID_HANDLE_VALUE) return run_not_running(pipe);

  std::atomic<bool> done{false};
  std::thread to_stdout([&] {
    char buf[65536];
    DWORD n = 0;
    while (overlapped_io(h, false, buf, sizeof buf, n) && n > 0) {
      std::fwrite(buf, 1, n, stdout);
      std::fflush(stdout);
    }
    // The app closed the pipe: nothing more can be relayed, so end the process (the stdin reader
    // may be blocked and cannot be woken portably).
    done = true;
    std::fflush(stdout);
    std::_Exit(0);
  });

  std::string line;
  while (!done && std::getline(std::cin, line)) {
    line += '\n';
    DWORD n = 0;
    if (!overlapped_io(h, true, line.data(), DWORD(line.size()), n)) break;
  }
  CancelIoEx(h, nullptr);
  CloseHandle(h);
  to_stdout.join();
  return 0;
}
