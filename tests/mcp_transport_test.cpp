#include <gtest/gtest.h>

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include "mcp/dispatcher.hpp"
#include "mcp/model_tools.hpp"
#include "mcp/pipe_server.hpp"
#include "mcp/server.hpp"
#include "model/demo.hpp"

using namespace mcc;
using nlohmann::json;

namespace {

std::wstring unique_pipe(const char* tag) {
  return std::wstring(L"\\\\.\\pipe\\mcc-test-") + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::wstring(tag, tag + std::strlen(tag));
}

struct PipeClient {
  HANDLE h = INVALID_HANDLE_VALUE;
  std::string buf;
  explicit PipeClient(const std::wstring& name) {
    for (int i = 0; i < 50 && h == INVALID_HANDLE_VALUE; ++i) {
      h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
      if (h == INVALID_HANDLE_VALUE) Sleep(20);
    }
  }
  ~PipeClient() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
  json request(const json& msg) {
    std::string line = msg.dump() + "\n";
    DWORD n;
    WriteFile(h, line.data(), DWORD(line.size()), &n, nullptr);
    while (buf.find('\n') == std::string::npos) {
      char tmp[4096];
      if (!ReadFile(h, tmp, sizeof tmp, &n, nullptr) || n == 0) return nullptr;
      buf.append(tmp, n);
    }
    auto nl = buf.find('\n');
    json r = json::parse(buf.substr(0, nl));
    buf.erase(0, nl + 1);
    return r;
  }
};

}  // namespace

TEST(Dispatcher, SerialisesCallsOntoOwnerThread) {
  mcp::Dispatcher disp;
  std::atomic<bool> stop{false};
  std::thread::id owner_id;
  std::thread owner([&] {
    disp.set_owner_thread();
    owner_id = std::this_thread::get_id();
    while (!stop) {
      disp.wait_for_work(std::chrono::milliseconds(5));
      disp.run_pending();
    }
    disp.run_pending();
  });
  while (owner_id == std::thread::id{}) std::this_thread::yield();

  int counter = 0;  // deliberately not atomic: only the owner thread touches it
  std::atomic<int> wrong_thread{0};
  std::vector<std::thread> clients;
  for (int c = 0; c < 4; ++c)
    clients.emplace_back([&] {
      for (int i = 0; i < 50; ++i)
        disp.call_sync([&] {
          if (std::this_thread::get_id() != owner_id) ++wrong_thread;
          ++counter;
          return 0;
        });
    });
  for (auto& t : clients) t.join();
  stop = true;
  owner.join();
  EXPECT_EQ(counter, 200);
  EXPECT_EQ(wrong_thread, 0);
}

TEST(Dispatcher, StopUnblocksCallers) {
  mcp::Dispatcher disp;
  disp.set_owner_thread();  // this thread owns it but never pumps
  std::atomic<bool> threw{false};
  std::thread t([&] {
    try {
      disp.call_sync([] { return 1; });
    } catch (...) {
      threw = true;
    }
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  disp.stop();
  t.join();
  EXPECT_TRUE(threw);
}

TEST(PipeServer, RoundTripOverNamedPipe) {
  model::Document doc;
  model::build_demo_storey(doc);
  mcp::McpServer server("mcc-bim-studio", "test");
  mcp::register_model_tools(server, doc);
  auto name = unique_pipe("rt");
  mcp::PipeServer pipe(name, server);
  std::string err;
  ASSERT_TRUE(pipe.start(&err)) << err;

  PipeClient client(name);
  ASSERT_NE(client.h, INVALID_HANDLE_VALUE);
  json init = client.request({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", json::object()}});
  EXPECT_EQ(init["result"]["serverInfo"]["name"], "mcc-bim-studio");
  json list = client.request({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}});
  EXPECT_GE(list["result"]["tools"].size(), 15u);
  json summary = client.request({{"jsonrpc", "2.0"}, {"id", 3}, {"method", "tools/call"},
                                 {"params", {{"name", "get_model_summary"}, {"arguments", json::object()}}}});
  EXPECT_EQ(summary["result"]["structuredContent"]["total"], doc.size());
  EXPECT_EQ(pipe.client_count(), 1);
  pipe.stop();
}

TEST(PipeServer, SecondOwnerOfSamePipeIsRejected) {
  model::Document doc;
  mcp::McpServer server("x", "1");
  auto name = unique_pipe("dup");
  mcp::PipeServer a(name, server), b(name, server);
  std::string err;
  ASSERT_TRUE(a.start(&err)) << err;
  EXPECT_FALSE(b.start(&err));
  EXPECT_NE(err.find("already in use"), std::string::npos) << err;
}

TEST(StdioShim, ReportsAppNotRunning) {
  namespace fs = std::filesystem;
  auto in = fs::temp_directory_path() / "mcc_shim_in.jsonl";
  {
    std::ofstream f(in, std::ios::binary);
    f << R"({"jsonrpc":"2.0","id":7,"method":"initialize","params":{}})" << "\n";
    f << R"({"jsonrpc":"2.0","method":"notifications/initialized"})" << "\n";
  }
  std::string cmd = std::string("\"\"") + MCC_SHIM_PATH + "\" --pipe \\\\.\\pipe\\mcc-test-nobody-home < \"" + in.string() + "\"\"";
  FILE* p = _popen(cmd.c_str(), "rb");
  ASSERT_NE(p, nullptr);
  std::string out;
  char buf[512];
  while (size_t n = fread(buf, 1, sizeof buf, p)) out.append(buf, n);
  _pclose(p);
  auto nl = out.find('\n');
  ASSERT_NE(nl, std::string::npos) << out;
  json r = json::parse(out.substr(0, nl));
  EXPECT_EQ(r["id"], 7);
  EXPECT_EQ(r["error"]["code"], -32000);
  EXPECT_NE(r["error"]["message"].get<std::string>().find("not running"), std::string::npos);
  EXPECT_EQ(out.find('\n', nl + 1), std::string::npos);  // notification got no reply
}
