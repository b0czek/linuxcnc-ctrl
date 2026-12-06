#pragma once

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "linuxcnc_grpc/linuxcnc/active_ini.hpp"

namespace linuxcnc::server {

class LinuxCncHalAdapter;

// What the post-GUI step runs and what it waits for. LinuxCNC leaves
// [HAL] POSTGUI_HALFILE and POSTGUI_HALCMD to the display program, which runs
// them once its own HAL pins exist. When this daemon is the display, the pins
// those files connect belong to the components named here: remote components
// that clients create through RunComponent, or ordinary HAL components.
struct PostGuiPlan {
  std::filesystem::path ini_file;
  std::vector<std::string> components;
  std::vector<std::filesystem::path> hal_files;
  std::vector<std::string> hal_commands;

  // Nothing runs unless at least one component is named.
  bool enabled() const noexcept { return !components.empty(); }
};

// Builds the plan from the active INI's [HAL] POSTGUI_HALFILE, POSTGUI_HALCMD
// and POSTGUI_COMPONENT entries, in file order. `components` (from the command
// line) come first; the INI's POSTGUI_COMPONENT entries add to them. Relative
// HAL file paths resolve against the INI's directory.
PostGuiPlan make_postgui_plan(const std::filesystem::path& ini_file,
                              const std::vector<IniEntry>& entries,
                              const std::vector<std::string>& components);

/**
 * Runs the post-GUI HAL files and commands once every component in the plan
 * is ready, and again whenever one of them is created anew: a new component
 * starts with no links, so the nets made to the one it replaces are gone. A
 * remote component that a client reattaches keeps its links and is not
 * reloaded. It waits for the components without a time limit.
 *
 * A failed halcmd ends the loader and calls `on_failure` once with the
 * reason, from the loader's own thread, unless a component was replaced while
 * loading; then it loads again for the new component. Work interrupted by
 * stop() reports nothing.
 */
class PostGuiLoader final {
 public:
  using FailureHandler = std::function<void(const std::string& reason)>;

  // `adapter` must outlive the loader. Starts the loader thread.
  PostGuiLoader(PostGuiPlan plan, const LinuxCncHalAdapter& adapter,
                FailureHandler on_failure);
  ~PostGuiLoader();

  PostGuiLoader(const PostGuiLoader&) = delete;
  PostGuiLoader& operator=(const PostGuiLoader&) = delete;

  // Records that this daemon created the remote component `name`. Safe from
  // any thread.
  void component_created(const std::string& name);

  // Stops the loader thread, terminating a running halcmd, and joins it.
  void stop() noexcept;

 private:
  struct Identity {
    int id = 0;
    int pid = 0;
    std::uint64_t creations = 0;
    bool operator==(const Identity&) const = default;
  };

  void run() noexcept;
  bool observe(std::vector<Identity>* identities);
  bool load(std::string* error);
  bool run_halcmd(const std::vector<std::string>& arguments,
                  std::string* error);

  const PostGuiPlan plan_;
  const LinuxCncHalAdapter& adapter_;
  const FailureHandler on_failure_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::map<std::string, std::uint64_t> creations_;
  bool stopping_ = false;
  // Touched only by the loader thread.
  bool query_failed_ = false;
  std::thread thread_;
};

}  // namespace linuxcnc::server
