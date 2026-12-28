#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "core/config.hpp"

namespace fs = std::filesystem;

TEST(Config, LocalFileOverridesStudioJson) {
  const fs::path root = fs::temp_directory_path() / "mcc_config_test";
  fs::create_directories(root / "config");
  std::ofstream(root / "config" / "studio.json") << R"({"vlm": {"model": "a", "timeout_s": 60}})";
  std::ofstream(root / "config" / "studio.local.json") << R"({"vlm": {"model": "b", "api_key": "k"}})";
  const auto vlm = mcc::core::load_config(root).raw.at("vlm");
  fs::remove_all(root);
  EXPECT_EQ(vlm, (nlohmann::json{{"model", "b"}, {"api_key", "k"}, {"timeout_s", 60}}));
}
