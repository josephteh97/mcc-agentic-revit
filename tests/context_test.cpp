// Context meter numbers and conversation compaction.
#include <gtest/gtest.h>

#include "agent/agent_loop.hpp"
#include "agent/context.hpp"
#include "mock_vlm.hpp"

using namespace mcc::agent;
using namespace mcc_test;

TEST(Context, TokensAndWindow) {
  EXPECT_EQ(context_tokens({{"prompt_tokens", 900}, {"completion_tokens", 100}}), 1000);
  EXPECT_EQ(context_tokens(json()), 0);
  json m = {{"a", 262144}, {"*", 32768}};
  EXPECT_EQ(context_window_for(m, "a"), 262144);
  EXPECT_EQ(context_window_for(m, "b"), 32768);
  EXPECT_EQ(context_window_for(m, "a", 16384), 16384);
  EXPECT_EQ(context_window_for(json(), "a"), 0);
}

TEST(Context, CompactKeepsSystemPromptAndTask) {
  MockServer srv([](const json&) { return reply_text("C1 is 800x800."); });
  const std::vector<ChatMessage> before{ChatMessage::system("sys"), ChatMessage::user("old question"), {"assistant", "old answer"},
                                        ChatMessage::user("the task", {"png"})};
  auto h = before;
  compact_history(VlmClient(srv.config()), h, 3);
  ASSERT_EQ(h.size(), 3u);
  EXPECT_EQ(h[0].content, "sys");
  EXPECT_EQ(h[1].content, "the task");
  EXPECT_NE(h[2].content.find("C1 is 800x800."), std::string::npos);
  EXPECT_NE(srv.requests[0].dump().find("old answer"), std::string::npos);

  h = before;
  compact_history(VlmClient(srv.config()), h);
  ASSERT_EQ(h.size(), 3u);
  EXPECT_EQ(h[2].role, "assistant");  // ready for the next question
}

TEST(Context, FailedCompactionChangesNothing) {
  MockServer srv([](const json&) { return reply_text(""); });
  std::vector<ChatMessage> h{ChatMessage::system("sys"), ChatMessage::user("q"), {"assistant", "a"}};
  EXPECT_THROW(compact_history(VlmClient(srv.config()), h), std::runtime_error);
  EXPECT_EQ(h.size(), 3u);
}

TEST(Context, LoopCompactsWhenFull) {
  int n = 0;
  MockServer srv([&](const json&) {
    json r = ++n == 1 ? reply_tool("nope", "{}") : n == 2 ? reply_text("SUMMARY") : reply_text("done");
    r["usage"] = {{"prompt_tokens", n == 1 ? 900 : 90}, {"completion_tokens", 10}};
    return r;
  });
  mcc::mcp::McpServer server("test", "1");
  VlmClient client(srv.config());
  AgentLoop loop(server, client, ToolMode::ToolCalling);
  std::vector<ChatMessage> h{ChatMessage::system("sys"), ChatMessage::user("task")};
  const json tools = json::array({{{"name", "nope"}, {"inputSchema", {{"type", "object"}}}}});
  std::vector<int> seen;
  LoopEvents ev;
  ev.on_context = [&](int t) { seen.push_back(t); };
  ev.compact_at = 700;
  EXPECT_EQ(loop.run(h, tools, 5, nullptr, ev).text, "done");
  EXPECT_EQ(seen, (std::vector<int>{910, 0, 100}));
  EXPECT_EQ(h[1].content, "task");
  EXPECT_NE(h[2].content.find("SUMMARY"), std::string::npos);
}

TEST(Context, LoopDoesNotCompactForeverWhenTheTaskAloneIsTooBig) {
  int summaries = 0, n = 0;
  MockServer srv([&](const json& req) {
    const bool summary = !req.contains("tools");
    if (summary) ++summaries;
    json r = summary ? reply_text("SUMMARY") : ++n < 5 ? reply_tool("nope", "{}") : reply_text("done");
    r["usage"] = {{"prompt_tokens", 900}, {"completion_tokens", 10}};
    return r;
  });
  mcc::mcp::McpServer server("test", "1");
  VlmClient client(srv.config());
  AgentLoop loop(server, client, ToolMode::ToolCalling);
  std::vector<ChatMessage> h{ChatMessage::system("sys"), ChatMessage::user("task")};
  LoopEvents ev;
  ev.compact_at = 700;
  EXPECT_EQ(loop.run(h, json::array({{{"name", "nope"}, {"inputSchema", {{"type", "object"}}}}}), 9, nullptr, ev).text, "done");
  EXPECT_EQ(summaries, 1);
}
