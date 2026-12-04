#pragma once
// Client side of IFC -> RVT conversion: finds the running Revit, talks to the MccRvtConverter add-in over
// its named pipe, and checks which Revit categories the exported elements landed in.
#include <atomic>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace mcc::exporter {

inline constexpr const wchar_t* kConverterPipe = L"\\\\.\\pipe\\mcc-rvt-converter";

struct RevitProcess {
  unsigned pid = 0;
  std::string path;  // UTF-8, empty if it could not be read
  std::string year;  // "2023", or "" when unknown
};

// All running Revit.exe processes with their release year (from the file version, else the install folder).
std::vector<RevitProcess> list_revit_processes();

// Release year from a Revit.exe path and file-version major number (23 -> "2023"); "" when unknown.
std::string revit_year(const std::string& path, int file_version_major);

// The single-Revit guard (design D11): nullopt when exactly one Revit 2023 is running, else why not.
std::optional<std::string> revit_guard_error(const std::vector<RevitProcess>& running);

// No converter answers on the pipe (Revit not running, add-in not loaded, or the pipe is busy).
class ConverterUnavailable : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Sends one JSON request line and waits for the one-line reply. Throws ConverterUnavailable when the
// pipe does not exist, std::runtime_error on a timeout, cancel or broken pipe.
nlohmann::json converter_request(const std::wstring& pipe, const nlohmann::json& request, int timeout_ms,
                                 const std::atomic<bool>* cancel = nullptr);

// IFC class -> the Revit category it should land in.
const std::map<std::string, std::string>& expected_categories();

// Compares what was exported (IFC class counts from export_ifc) with the converter's report. Each
// returned line describes one mismatch, e.g. elements that became Generic Models.
std::vector<std::string> check_category_mapping(const std::map<std::string, int>& exported, const nlohmann::json& report);

}  // namespace mcc::exporter
