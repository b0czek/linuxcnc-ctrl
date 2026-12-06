#include "linuxcnc_grpc/hal/postgui_loader.hpp"

#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <iostream>
#include <optional>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>

#include "config.h"
#include "linuxcnc_grpc/hal/adapter.hpp"

extern char** environ;

namespace linuxcnc::server {
namespace {

constexpr auto kPollInterval = std::chrono::milliseconds(100);
constexpr auto kChildPollInterval = std::chrono::milliseconds(20);
// How long a child may take to exit after SIGTERM before it is killed.
constexpr auto kChildTerminateGrace = std::chrono::seconds(2);
constexpr const char* kHalcmd = EMC2_BIN_DIR "/halcmd";
constexpr const char* kHaltcl = EMC2_BIN_DIR "/haltcl";

void log(const std::string& message) {
  std::cerr << "linuxcnc-grpc-server: post-GUI HAL: " << message << '\n'
            << std::flush;
}

std::string join(const std::vector<std::string>& words) {
  std::string joined;
  for (const auto& word : words) {
    if (!joined.empty()) joined += ' ';
    joined += word;
  }
  return joined;
}

std::string describe_status(int status) {
  if (WIFEXITED(status))
    return "exited with status " + std::to_string(WEXITSTATUS(status));
  if (WIFSIGNALED(status))
    return "was killed by signal " + std::to_string(WTERMSIG(status));
  return "ended abnormally";
}

}  // namespace

PostGuiPlan make_postgui_plan(const std::filesystem::path& ini_file,
                              const std::vector<IniEntry>& entries,
                              const std::vector<std::string>& components) {
  PostGuiPlan plan;
  plan.ini_file = ini_file;
  plan.components = components;
  const auto directory = ini_file.parent_path();
  for (const auto& entry : entries) {
    if (entry.section != "HAL") continue;
    if (entry.key == "POSTGUI_HALFILE") {
      std::filesystem::path path(entry.value);
      plan.hal_files.push_back(path.is_absolute() ? path : directory / path);
    } else if (entry.key == "POSTGUI_HALCMD") {
      plan.hal_commands.push_back(entry.value);
    } else if (entry.key == "POSTGUI_COMPONENT") {
      plan.components.push_back(entry.value);
    }
  }
  return plan;
}

PostGuiLoader::PostGuiLoader(PostGuiPlan plan,
                             const LinuxCncHalAdapter& adapter,
                             FailureHandler on_failure)
    : plan_(std::move(plan)),
      adapter_(adapter),
      on_failure_(std::move(on_failure)) {
  thread_ = std::thread([this] { run(); });
}

PostGuiLoader::~PostGuiLoader() { stop(); }

void PostGuiLoader::component_created(const std::string& name) {
  {
    std::lock_guard lock(mutex_);
    ++creations_[name];
  }
  wake_.notify_all();
}

void PostGuiLoader::stop() noexcept {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id())
    thread_.join();
}

void PostGuiLoader::run() noexcept {
  try {
    log("waiting for " + join(plan_.components));
    bool loaded = false;
    std::vector<Identity> loaded_identities;
    while (true) {
      std::vector<Identity> identities;
      if (observe(&identities) &&
          (!loaded || identities != loaded_identities)) {
        if (loaded) log("a component was replaced; loading again");
        std::string error;
        const bool succeeded = load(&error);
        {
          std::lock_guard lock(mutex_);
          if (stopping_) return;
        }
        std::vector<Identity> after;
        if (!observe(&after) || after != identities) {
          // Its result belongs to a component that no longer exists.
          log("a component changed while loading; waiting to load again");
          continue;
        }
        if (!succeeded) {
          log(error);
          on_failure_(error);
          return;
        }
        loaded = true;
        loaded_identities = std::move(identities);
        log("loaded");
      }
      std::unique_lock lock(mutex_);
      wake_.wait_for(lock, kPollInterval, [this] { return stopping_; });
      if (stopping_) return;
    }
  } catch (const std::exception& exception) {
    const std::string reason =
        std::string("post-GUI HAL loader failed: ") + exception.what();
    log(reason);
    on_failure_(reason);
  } catch (...) {
    log("post-GUI HAL loader failed");
    on_failure_("post-GUI HAL loader failed");
  }
}

bool PostGuiLoader::observe(std::vector<Identity>* identities) {
  identities->clear();
  // Query HAL before reading the creation counters. The registry counts a
  // creation before it makes the component ready, so a ready component's
  // creation is always already counted; the opposite order could pair a
  // recreated component with its predecessor's count.
  std::vector<HalAdapterComponentIdentity> components;
  components.reserve(plan_.components.size());
  for (const auto& name : plan_.components) {
    std::optional<HalAdapterComponentIdentity> component;
    try {
      component = adapter_.ready_component(name);
    } catch (const HalAdapterError& error) {
      if (!query_failed_) log(std::string("cannot query HAL: ") + error.what());
      query_failed_ = true;
      return false;
    }
    query_failed_ = false;
    if (!component) return false;
    components.push_back(*component);
  }
  std::lock_guard lock(mutex_);
  for (std::size_t index = 0; index < components.size(); ++index) {
    const auto found = creations_.find(plan_.components[index]);
    identities->push_back({components[index].id, components[index].pid,
                           found == creations_.end() ? 0 : found->second});
  }
  return true;
}

bool PostGuiLoader::load(std::string* error) {
  const std::string ini = plan_.ini_file.string();
  for (const auto& file : plan_.hal_files) {
    log("loading " + file.string());
    auto extension = file.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    const bool tcl = extension == ".tcl";
    const std::vector<std::string> arguments =
        tcl ? std::vector<std::string>{kHaltcl, "-i", ini, file.string()}
            : std::vector<std::string>{kHalcmd, "-i", ini, "-f", file.string()};
    if (!run_halcmd(arguments, error)) return false;
  }
  for (const auto& command : plan_.hal_commands) {
    log("running " + command);
    // As LinuxCNC's displays run them: halcmd accepts -i only with -f.
    std::vector<std::string> arguments{kHalcmd};
    std::istringstream words(command);
    for (std::string word; words >> word;) arguments.push_back(word);
    if (!run_halcmd(arguments, error)) return false;
  }
  return true;
}

bool PostGuiLoader::run_halcmd(const std::vector<std::string>& arguments,
                               std::string* error) {
  std::vector<char*> argv;
  argv.reserve(arguments.size() + 1);
  for (const auto& argument : arguments)
    argv.push_back(const_cast<char*>(argument.c_str()));
  argv.push_back(nullptr);

  // The daemon blocks its shutdown signals in every thread; the child must
  // start with LinuxCNC's ordinary signal handling. Its own process group
  // keeps a terminal's interrupt, meant for the daemon, from failing the
  // load; the loader terminates the group when it stops.
  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
  sigset_t empty;
  sigset_t defaults;
  sigemptyset(&empty);
  sigemptyset(&defaults);
  sigaddset(&defaults, SIGINT);
  sigaddset(&defaults, SIGTERM);
  sigaddset(&defaults, SIGPIPE);
  posix_spawnattr_setsigmask(&attributes, &empty);
  posix_spawnattr_setsigdefault(&attributes, &defaults);
  posix_spawnattr_setpgroup(&attributes, 0);
  posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK |
                                            POSIX_SPAWN_SETSIGDEF |
                                            POSIX_SPAWN_SETPGROUP);
  // Listener and session sockets must not outlive the daemon in a child, or
  // in a program a post-GUI file starts with loadusr.
  posix_spawn_file_actions_t files;
  posix_spawn_file_actions_init(&files);
  posix_spawn_file_actions_addclosefrom_np(&files, STDERR_FILENO + 1);
  pid_t child = -1;
  const int spawned =
      posix_spawn(&child, argv[0], &files, &attributes, argv.data(), environ);
  posix_spawn_file_actions_destroy(&files);
  posix_spawnattr_destroy(&attributes);
  const std::string command = join(arguments);
  if (spawned != 0) {
    *error = "cannot start " + command + ": " +
             std::generic_category().message(spawned);
    return false;
  }

  std::optional<std::chrono::steady_clock::time_point> kill_at;
  bool killed = false;
  int status = 0;
  while (true) {
    const pid_t waited = waitpid(child, &status, WNOHANG);
    if (waited == child) break;
    if (waited < 0) {
      if (errno == EINTR) continue;
      *error = "cannot wait for " + command + ": " +
               std::generic_category().message(errno);
      return false;
    }
    std::unique_lock lock(mutex_);
    if (stopping_ && !kill_at) {
      lock.unlock();
      kill(-child, SIGTERM);
      kill_at = std::chrono::steady_clock::now() + kChildTerminateGrace;
      continue;
    }
    if (kill_at && !killed && std::chrono::steady_clock::now() >= *kill_at) {
      lock.unlock();
      kill(-child, SIGKILL);
      killed = true;
      continue;
    }
    if (stopping_) {
      lock.unlock();
      std::this_thread::sleep_for(kChildPollInterval);
    } else {
      wake_.wait_for(lock, kChildPollInterval, [this] { return stopping_; });
    }
  }
  if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
  *error = command + " " + describe_status(status);
  return false;
}

}  // namespace linuxcnc::server
