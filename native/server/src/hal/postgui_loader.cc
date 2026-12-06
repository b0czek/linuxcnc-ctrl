#include "linuxcnc_grpc/hal/postgui_loader.hpp"

#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <iostream>
#include <sstream>
#include <system_error>
#include <utility>

#include "config.h"
#include "linuxcnc_grpc/hal/adapter.hpp"

extern char** environ;

namespace linuxcnc::server {
namespace {

constexpr auto kPollInterval = std::chrono::milliseconds(100);
constexpr auto kChildPollInterval = std::chrono::milliseconds(20);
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
  std::map<std::string, std::uint64_t> creations;
  {
    std::lock_guard lock(mutex_);
    creations = creations_;
  }
  for (const auto& name : plan_.components) {
    std::optional<HalAdapterComponentIdentity> component;
    try {
      component = adapter_.ready_component(name);
    } catch (const HalAdapterError&) {
      return false;
    }
    if (!component) return false;
    const auto found = creations.find(name);
    identities->push_back({component->id, component->pid,
                           found == creations.end() ? 0 : found->second});
  }
  return true;
}

bool PostGuiLoader::load(std::string* error) {
  const std::string ini = plan_.ini_file.string();
  for (const auto& file : plan_.hal_files) {
    log("loading " + file.string());
    const bool tcl = file.extension() == ".tcl";
    const std::vector<std::string> arguments =
        tcl ? std::vector<std::string>{kHaltcl, "-i", ini, file.string()}
            : std::vector<std::string>{kHalcmd, "-i", ini, "-f", file.string()};
    if (!run_halcmd(arguments, error)) return false;
  }
  for (const auto& command : plan_.hal_commands) {
    log("running " + command);
    std::vector<std::string> arguments{kHalcmd, "-i", ini};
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
  // start with LinuxCNC's ordinary signal handling.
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
  posix_spawnattr_setflags(&attributes,
                           POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
  pid_t child = -1;
  const int spawned =
      posix_spawn(&child, argv[0], nullptr, &attributes, argv.data(), environ);
  posix_spawnattr_destroy(&attributes);
  const std::string command = join(arguments);
  if (spawned != 0) {
    *error = "cannot start " + command + ": " +
             std::generic_category().message(spawned);
    return false;
  }

  bool terminated = false;
  int status = 0;
  while (true) {
    const pid_t waited = waitpid(child, &status, terminated ? 0 : WNOHANG);
    if (waited == child) break;
    if (waited < 0) {
      if (errno == EINTR) continue;
      *error = "cannot wait for " + command + ": " +
               std::generic_category().message(errno);
      return false;
    }
    std::unique_lock lock(mutex_);
    if (stopping_) {
      lock.unlock();
      kill(child, SIGTERM);
      terminated = true;
      continue;
    }
    wake_.wait_for(lock, kChildPollInterval, [this] { return stopping_; });
  }
  if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
  *error = command + " " + describe_status(status);
  return false;
}

}  // namespace linuxcnc::server
