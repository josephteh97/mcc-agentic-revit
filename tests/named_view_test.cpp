// View cube names (design D13) and the VLM context-size copy name.
#include <gtest/gtest.h>

#include <cmath>
#include <numbers>
#include <set>

#include "agent/vlm_client.hpp"
#include "core/named_view.hpp"

using namespace mcc;

TEST(NamedView, TwentySixUniqueNamesThatAllParse) {
  auto names = core::all_view_names();
  ASSERT_EQ(names.size(), 26u);
  EXPECT_EQ(std::set<std::string>(names.begin(), names.end()).size(), 26u);
  EXPECT_EQ(names.front().find('-'), std::string::npos);  // faces first
  for (const auto& n : names) {
    auto d = core::named_view_direction(n);
    ASSERT_TRUE(d) << n;
    EXPECT_NEAR(std::hypot((*d)[0], (*d)[1], (*d)[2]), 1.0, 1e-9) << n;
  }
}

TEST(NamedView, DirectionsFollowTheCube) {
  auto front = *core::named_view_direction("front");  // looks north, eye to the south
  EXPECT_NEAR(front[1], -1, 1e-9);
  auto c = *core::named_view_direction("Top_Front Left");  // any case and separator, any order
  EXPECT_LT(c[0], 0);
  EXPECT_LT(c[1], 0);
  EXPECT_GT(c[2], 0);
  EXPECT_EQ(core::named_view_direction("left-top-front"), core::named_view_direction("top-front-left"));
  EXPECT_EQ(core::view_name(1, -1, 1), "top-front-right");
  EXPECT_EQ(core::view_name(0, 1, 0), "back");
  EXPECT_FALSE(core::named_view_direction("left-right"));
  EXPECT_FALSE(core::named_view_direction("sideways"));
  EXPECT_FALSE(core::named_view_direction(""));
  EXPECT_TRUE(core::named_view_direction("home"));
}

TEST(NamedView, CameraAnglesLookAlongTheDirection) {
  float yaw = 0, pitch = 0;
  core::view_angles(*core::named_view_direction("right"), yaw, pitch);
  EXPECT_NEAR(yaw, 0, 1e-6);
  EXPECT_NEAR(pitch, 0, 1e-6);
  core::view_angles(*core::named_view_direction("front"), yaw, pitch);
  EXPECT_NEAR(yaw, -std::numbers::pi / 2, 1e-6);
  core::view_angles(*core::named_view_direction("top"), yaw, pitch);  // straight down: front stays at the bottom
  EXPECT_NEAR(yaw, -std::numbers::pi / 2, 1e-6);
  EXPECT_NEAR(pitch, 89 * std::numbers::pi / 180, 1e-5);
  core::view_angles(*core::named_view_direction("top-front-right"), yaw, pitch);
  EXPECT_NEAR(yaw, -std::numbers::pi / 4, 1e-6);
  EXPECT_NEAR(pitch, std::atan(1 / std::sqrt(2.0)), 1e-6);
}

TEST(VlmContext, CopyNameIsAValidOllamaName) {
  EXPECT_EQ(agent::VlmClient::context_variant_name("aisingapore/Gemma-SEA-LION-v4-4B-VL:q8_0", 32768),
            "mcc/aisingapore-gemma-sea-lion-v4-4b-vl-q8_0-ctx32k");
  agent::VlmConfig cfg;
  cfg.model = "m";
  EXPECT_EQ(cfg.request_model(), "m");
  cfg.served_model = "mcc/m-ctx32k";
  EXPECT_EQ(cfg.request_model(), "mcc/m-ctx32k");
  agent::VlmClient client(cfg);
  EXPECT_EQ(client.build_request({agent::ChatMessage::user("hi")}, {}).at("model"), "mcc/m-ctx32k");
  EXPECT_EQ(agent::VlmConfig::from_json({{"num_ctx", 16384}}).num_ctx, 16384);
}
