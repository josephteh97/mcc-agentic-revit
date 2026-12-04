#include "export/rvt_client.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <format>
#include <regex>

#include "core/utf8.hpp"

namespace mcc::exporter {

namespace {

int file_version_major(const std::wstring& path) {
  DWORD handle = 0;
  DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
  if (!size) return 0;
  std::vector<char> buf(size);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, buf.data())) return 0;
  VS_FIXEDFILEINFO* info = nullptr;
  UINT len = 0;
  if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info) return 0;
  return int(HIWORD(info->dwFileVersionMS));
}

struct Handle {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~Handle() {
    if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
  }
};

// Overlapped I/O with a deadline; returns false on timeout or cancel (the I/O is cancelled) or failure.
bool io(HANDLE h, bool write, char* data, DWORD len, DWORD& done, DWORD timeout_ms, bool* timed_out,
        const std::atomic<bool>* cancel = nullptr) {
  OVERLAPPED ov{};
  ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  BOOL ok = write ? WriteFile(h, data, len, nullptr, &ov) : ReadFile(h, data, len, nullptr, &ov);
  if (!ok && GetLastError() != ERROR_IO_PENDING) {
    CloseHandle(ov.hEvent);
    return false;
  }
  const ULONGLONG deadline = GetTickCount64() + timeout_ms;
  for (;;) {
    ULONGLONG now = GetTickCount64();
    DWORD slice = DWORD(std::min<ULONGLONG>(deadline > now ? deadline - now : 0, 250));
    if (WaitForSingleObject(ov.hEvent, slice) == WAIT_OBJECT_0) break;
    if (GetTickCount64() >= deadline || (cancel && cancel->load())) {
      CancelIoEx(h, &ov);
      GetOverlappedResult(h, &ov, &done, TRUE);
      CloseHandle(ov.hEvent);
      if (timed_out) *timed_out = true;
      return false;
    }
  }
  ok = GetOverlappedResult(h, &ov, &done, FALSE);
  CloseHandle(ov.hEvent);
  return ok != 0;
}

}  // namespace

std::string revit_year(const std::string& path, int file_version_major) {
  if (file_version_major >= 17 && file_version_major <= 60) return std::to_string(2000 + file_version_major);
  std::smatch m;
  static const std::regex re(R"(Revit[ _](20\d\d))", std::regex::icase);
  if (std::regex_search(path, m, re)) return m[1].str();
  return "";
}

std::vector<RevitProcess> list_revit_processes() {
  std::vector<RevitProcess> out;
  Handle snap{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)};
  if (snap.h == INVALID_HANDLE_VALUE) return out;
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof pe;
  for (BOOL ok = Process32FirstW(snap.h, &pe); ok; ok = Process32NextW(snap.h, &pe)) {
    if (_wcsicmp(pe.szExeFile, L"Revit.exe") != 0) continue;
    RevitProcess p;
    p.pid = pe.th32ProcessID;
    std::wstring wpath;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
      wchar_t buf[MAX_PATH * 2];
      DWORD n = DWORD(std::size(buf));
      if (QueryFullProcessImageNameW(h, 0, buf, &n)) wpath.assign(buf, n);
      CloseHandle(h);
    }
    p.path = core::to_utf8(std::filesystem::path(wpath));
    p.year = revit_year(p.path, wpath.empty() ? 0 : file_version_major(wpath));
    out.push_back(std::move(p));
  }
  return out;
}

std::optional<std::string> revit_guard_error(const std::vector<RevitProcess>& running) {
  if (running.empty())
    return "Revit 2023 is not running. Start Revit 2023 (with the MccRvtConverter add-in installed) and try again; "
           "the IFC export works without it.";
  if (running.size() > 1) {
    std::string list;
    for (const auto& p : running) list += std::format("{}pid {} ({})", list.empty() ? "" : ", ", p.pid, p.year.empty() ? "unknown version" : "Revit " + p.year);
    return std::format("{} Revit instances are running ({}). Keep only one Revit 2023 open and try again.", running.size(), list);
  }
  const auto& p = running.front();
  if (p.year != "2023")
    return std::format("The running Revit (pid {}) is {}, not Revit 2023. Close it, start Revit 2023 and try again.", p.pid,
                       p.year.empty() ? "an unknown version" : "Revit " + p.year);
  return std::nullopt;
}

nlohmann::json converter_request(const std::wstring& pipe, const nlohmann::json& request, int timeout_ms,
                                 const std::atomic<bool>* cancel) {
  Handle h;
  for (int attempt = 0;; ++attempt) {
    h.h = CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h.h != INVALID_HANDLE_VALUE) break;
    DWORD err = GetLastError();
    if (err == ERROR_PIPE_BUSY && attempt < 25) {
      WaitNamedPipeW(pipe.c_str(), 200);
      continue;
    }
    // Between two connections the server briefly has no pipe instance (it closes one, then creates the
    // next), so "not found" is only final after about a second.
    if (err == ERROR_FILE_NOT_FOUND && attempt < 10) {
      Sleep(100);
      continue;
    }
    if (err == ERROR_FILE_NOT_FOUND)
      throw ConverterUnavailable("no RVT converter answers on " + core::to_utf8(std::filesystem::path(pipe)) +
                                 ": Revit 2023 must be running with the MccRvtConverter add-in loaded (the IFC export works without it)");
    if (err == ERROR_PIPE_BUSY) throw ConverterUnavailable("the RVT converter is busy with another request; try again when it finishes");
    throw ConverterUnavailable(std::format("cannot open the RVT converter pipe (Win32 error {})", err));
  }
  DWORD mode = PIPE_READMODE_BYTE;
  SetNamedPipeHandleState(h.h, &mode, nullptr, nullptr);

  std::string line = request.dump() + "\n";
  DWORD done = 0;
  bool timed_out = false;
  if (!io(h.h, true, line.data(), DWORD(line.size()), done, 10000, &timed_out) || done != line.size())
    throw std::runtime_error(timed_out ? "timed out sending the request to the RVT converter" : "the RVT converter closed the pipe");

  std::string reply;
  const ULONGLONG deadline = GetTickCount64() + ULONGLONG(timeout_ms);
  char buf[8192];
  while (reply.find('\n') == std::string::npos) {
    ULONGLONG now = GetTickCount64();
    if (now >= deadline) throw std::runtime_error(std::format("the RVT converter did not answer within {} s", timeout_ms / 1000));
    if (!io(h.h, false, buf, sizeof buf, done, DWORD(deadline - now), &timed_out, cancel) || done == 0) {
      if (cancel && cancel->load()) throw std::runtime_error("RVT conversion cancelled (the app is closing)");
      if (timed_out) throw std::runtime_error(std::format("the RVT converter did not answer within {} s", timeout_ms / 1000));
      throw std::runtime_error("the RVT converter closed the pipe without answering");
    }
    reply.append(buf, done);
  }
  reply.resize(reply.find('\n'));
  auto j = nlohmann::json::parse(reply, nullptr, false);
  if (j.is_discarded() || !j.is_object()) throw std::runtime_error("the RVT converter sent an unreadable reply");
  return j;
}

const std::map<std::string, std::string>& expected_categories() {
  static const std::map<std::string, std::string> m = {{"IfcColumn", "Structural Columns"},
                                                       {"IfcBeam", "Structural Framing"},
                                                       {"IfcSlab", "Floors"},
                                                       {"IfcWall", "Walls"},
                                                       {"IfcGridAxis", "Grids"}};
  return m;
}

std::vector<std::string> check_category_mapping(const std::map<std::string, int>& exported, const nlohmann::json& report) {
  std::vector<std::string> flags;
  const nlohmann::json counts = report.value("counts", nlohmann::json::object());
  const nlohmann::json generic = report.value("generic_models", nlohmann::json::array());

  std::map<std::string, int> generic_by_class;
  for (const auto& g : generic) {
    std::string cls = g.value("ifc_class", std::string{});
    generic_by_class[cls.empty() ? "unknown IFC class" : cls]++;
  }
  for (const auto& [cls, category] : expected_categories()) {
    auto it = exported.find(cls);
    if (it == exported.end() || it->second == 0) continue;
    const int got = counts.value(category, 0);
    if (got >= it->second) continue;
    std::string why;
    // IFC class names come back in Revit's spelling (e.g. "IfcBeam" or "IFCBEAM"); compare case-insensitively.
    for (const auto& [g, n] : generic_by_class)
      if (_stricmp(g.c_str(), cls.c_str()) == 0) why = std::format("; {} became Generic Models", n);
    flags.push_back(std::format("{} of {} {} did not land in {} (found {}){}", it->second - got, it->second, cls, category, got, why));
  }
  int listed = 0;
  for (const auto& [_, n] : generic_by_class) listed += n;
  const int total_generic = counts.value("Generic Models", listed);
  if (total_generic > 0) {
    std::string by;
    for (const auto& [g, n] : generic_by_class) by += std::format("{}{}: {}", by.empty() ? "" : ", ", g, n);
    flags.push_back(std::format("{} element{} imported as Generic Models{}", total_generic, total_generic == 1 ? "" : "s",
                                by.empty() ? "" : " (" + by + ")"));
  }
  return flags;
}

}  // namespace mcc::exporter
