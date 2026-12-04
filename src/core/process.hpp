#pragma once
// Runs a child process, capturing stdout/stderr, with a timeout. No shell is involved.
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

namespace mcc::core {

struct ProcessResult {
  bool started = false;
  bool timed_out = false;
  unsigned long exit_code = 0;
  std::string out, err;
  std::string error;  // why it could not start
};

ProcessResult run_process(const std::filesystem::path& exe, const std::vector<std::wstring>& args,
                          std::chrono::milliseconds timeout, const std::filesystem::path& cwd = {});

}  // namespace mcc::core
