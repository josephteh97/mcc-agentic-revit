// MCC BIM Studio entry point.
//   MccBimStudio.exe [project.mccbim] [--demo] [--drawing file.pdf]... [--detect-grids] [--pipe PIPE_NAME]
//                    [--model OLLAMA_MODEL] [--no-agent] [--new-project]
//   (started with no arguments, e.g. from the desktop shortcut, it opens the New Project window)
//   MccBimStudio.exe [project.mccbim] [--demo] --snapshot out.png [--level L2] [--plan | --view front] [--size 1600x1000]
//   MccBimStudio.exe --probe [--model OLLAMA_MODEL]      (prints the VLM capability report as JSON)
#include <cstdio>
#include <string>

#include <spdlog/spdlog.h>

#include "agent/probe.hpp"
#include "app/version.hpp"
#include "core/config.hpp"
#include "core/utf8.hpp"
#include "ui/studio_app.hpp"

int main(int argc, char** argv) {
  mcc::ui::StudioApp::Options opts;
  bool probe_only = false;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) {
        spdlog::error("{} needs a value", a);
        std::exit(64);
      }
      return argv[++i];
    };
    if (a == "--demo") opts.demo = true;
    else if (a == "--drawing") opts.drawings.push_back(std::filesystem::path(next()));  // argv is in the ANSI code page, as is path(std::string)
    else if (a == "--detect-grids") opts.detect_grids = true;
    else if (a == "--ui-capture") opts.ui_capture = std::filesystem::path(next());
    else if (a == "--pipe") { std::string v = next(); opts.pipe_name.assign(v.begin(), v.end()); }  // ASCII pipe names
    else if (a == "--model") opts.model_override = next();
    else if (a == "--no-agent") opts.probe_agent = false;
    else if (a == "--new-project") opts.new_project_window = true;
    else if (a == "--probe") probe_only = true;
    else if (a == "--build") opts.build = true;
    else if (a == "--ask") opts.ask = next();
    else if (a == "--confirm-teaching") opts.confirm_teaching = true;  // test only: skips the user's confirmation
    else if (a == "--resume") opts.resume = true;
    else if (a == "--memory-dir") opts.memory_dir = std::filesystem::path(next());
    else if (a == "--save-as") opts.save_as = std::filesystem::path(next());
    else if (a == "--export-rvt") opts.export_rvt = std::filesystem::path(next());
    // TEST ONLY: attach an image (or "capture" = the 3D view), mark x0,y0,x1,y1 (pixels, or fractions <= 1), send, Apply.
    else if (a == "--attach-image") { std::string v = next(); opts.attach_image = v == "capture" ? v : mcc::core::to_utf8(std::filesystem::path(v)); }
    else if (a == "--attach-mark") {
      std::array<float, 4> m{};
      if (std::sscanf(next().c_str(), "%f,%f,%f,%f", &m[0], &m[1], &m[2], &m[3]) != 4) {
        spdlog::error("--attach-mark expects x0,y0,x1,y1");
        return 64;
      }
      opts.attach_mark = m;
    }
    else if (a == "--attach-message") opts.attach_message = next();
    else if (a == "--start-view") opts.start_view = next();  // view cube name, e.g. front or top-front-left
    else if (a == "--apply-edit") opts.apply_edit = true;  // test only: presses Apply (and Yes) unattended
    else if (a == "--snapshot") { opts.snapshot.emplace(); opts.snapshot->output = next(); }
    else if (a == "--level") { if (!opts.snapshot) opts.snapshot.emplace(); opts.snapshot->level = next(); }
    else if (a == "--plan") { if (!opts.snapshot) opts.snapshot.emplace(); opts.snapshot->plan = true; }
    else if (a == "--view") { if (!opts.snapshot) opts.snapshot.emplace(); opts.snapshot->view = next(); }
    else if (a == "--size") {
      if (!opts.snapshot) opts.snapshot.emplace();
      if (std::sscanf(next().c_str(), "%dx%d", &opts.snapshot->width, &opts.snapshot->height) != 2) {
        spdlog::error("--size expects WxH");
        return 64;
      }
    } else if (a == "--version") { std::printf("%s\n", std::string(mcc::version()).c_str()); return 0; }
    else if (!a.starts_with("--")) opts.project = a;
    else { spdlog::error("unknown option {}", a); return 64; }
  }
  if (argc == 1) opts.new_project_window = true;  // a plain start: offer to start a project
  if (opts.snapshot && opts.snapshot->output.empty()) {
    spdlog::error("--level/--plan/--view/--size need --snapshot PATH");
    return 64;
  }

  if (probe_only) {
    auto cfg = mcc::core::load_config(mcc::core::find_app_root());
    auto vlm = mcc::agent::VlmConfig::from_json(cfg.raw.value("vlm", nlohmann::json::object()));
    if (opts.model_override) vlm.model = *opts.model_override;
    try {
      vlm.served_model = mcc::agent::VlmClient(vlm).ensure_context_variant();
      auto report = mcc::agent::probe_capabilities(mcc::agent::VlmClient(vlm));
      std::printf("%s\n", report.to_json().dump(2).c_str());
      return report.online() ? 0 : 1;
    } catch (const std::exception& ex) {
      spdlog::error("{}", ex.what());
      return 1;
    }
  }

  spdlog::info("MCC BIM Studio {}", mcc::version());
  return mcc::ui::StudioApp{}.run(opts);
}
