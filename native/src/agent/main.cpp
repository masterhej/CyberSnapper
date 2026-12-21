#include "agent/PlatformTray.h"
#include "core/AgentService.h"
#include "core/Paths.h"
#include "core/Rpc.h"

#include <nuski/core/process.h>

#include <functional>
#include <iostream>
#include <memory>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mutex>
#else
#include <atomic>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace CyberSnapper;

namespace {

#ifdef _WIN32
// Console callbacks run on a system thread. Serialize posting with teardown.
std::mutex consoleMutex;
std::function<bool()> postQuit;

BOOL WINAPI consoleHandler(DWORD event) {
  if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT && event != CTRL_CLOSE_EVENT &&
      event != CTRL_LOGOFF_EVENT && event != CTRL_SHUTDOWN_EVENT)
    return FALSE;
  std::lock_guard lock(consoleMutex);
  return postQuit && postQuit();
}

struct StopSignals {
  bool install(nuski::EventLoop &loop, const std::function<void()> &quit) {
    std::lock_guard lock(consoleMutex);
    postQuit = [&loop, quit] { return loop.post(quit); };
    // A detached agent may have no console.
    return SetConsoleCtrlHandler(consoleHandler, TRUE) || GetLastError() == ERROR_INVALID_HANDLE;
  }

  ~StopSignals() {
    SetConsoleCtrlHandler(consoleHandler, FALSE);
    std::lock_guard lock(consoleMutex);
    postQuit = {};
  }
};
#else
// A signal may arrive on any thread. Only lock-free atomics are signal-safe.
static_assert(std::atomic<int>::is_always_lock_free);
std::atomic<int> signalWriter{-1};

void requestStop(int) {
  const int saved = errno;
  const int fd = signalWriter.load(std::memory_order_relaxed);
  // A full pipe already has a pending wakeup.
  if (fd >= 0) {
    while (::write(fd, "q", 1) < 0 && errno == EINTR) {}
  }
  errno = saved;
}

struct StopSignals {
  nuski::EventLoop *owner = nullptr;
  nuski::EventLoop::FdWatchId watch = 0;
  int pipeFds[2] = {-1, -1};

  bool install(nuski::EventLoop &loop, const std::function<void()> &quit) {
    if (std::signal(SIGPIPE, SIG_IGN) == SIG_ERR) return false;
#ifdef __linux__
    if (::pipe2(pipeFds, O_NONBLOCK | O_CLOEXEC) < 0) return false;
#else
    if (::pipe(pipeFds) < 0) return false;
    for (int fd : pipeFds) {
      const int flags = ::fcntl(fd, F_GETFL);
      if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
          ::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0)
        return false;
    }
#endif
    owner = &loop;
    watch = loop.addFdWatch(pipeFds[0], true, [fd = pipeFds[0], quit] {
      char buffer[64];
      while (::read(fd, buffer, sizeof buffer) > 0) {}
      quit();
    });
    signalWriter = pipeFds[1];
    return std::signal(SIGINT, requestStop) != SIG_ERR && std::signal(SIGTERM, requestStop) != SIG_ERR;
  }

  ~StopSignals() {
    if (owner) {
      std::signal(SIGINT, SIG_IGN);
      std::signal(SIGTERM, SIG_IGN);
      signalWriter = -1;
      owner->removeFdWatch(watch);
    }
    for (int fd : pipeFds)
      if (fd >= 0) ::close(fd);
  }
};
#endif

void openGui() {
  const auto path = Paths::guiExecutable();
  nuski::core::Process::spawnDetached(std::u8string(path.begin(), path.end()));
}

} // namespace

int main(int argc, char **argv) {
  bool headless = false;
  for (int i = 1; i < argc; ++i) {
    if (std::string_view(argv[i]) == "--headless") headless = true;
  }
  nuski::EventLoop loop;
  AgentService service(loop);
  const auto quit = [&] {
    service.shutdown();
    loop.quit();
  };
  StopSignals signals;
  if (!signals.install(loop, quit)) {
    std::cerr << "CyberSnapper agent could not install shutdown handlers\n";
    return 1;
  }
  RpcServer rpc(loop);
  std::string error;
  if (!rpc.listen(
          Paths::agentServerName(),
          [&service](const std::string &method, const JsonObj &params) {
            return service.handle(method, params);
          },
          &error)) {
    std::cerr << "CyberSnapper agent is already running or cannot start: " << error << '\n';
    return 2;
  }

  std::unique_ptr<PlatformTray> tray;
  auto events = service.eventPublished.connect([&](const std::string &event, const JsonObj &data) {
    rpc.broadcast(event, data);
    if (tray && event == "queue.changed") {
      tray->setQueueStatus(jsonInt(data, "active"), jsonInt(data, "queued"));
    }
  });
  auto notifications =
      service.notificationRequested.connect([&tray](const std::string &title, const std::string &message) {
        if (tray) tray->showNotification(title, message);
      });
  auto quitting = service.quitRequested.connect(quit);
  if (!service.start(&error)) {
    std::cerr << "CyberSnapper agent could not initialize: " << error << '\n';
    return 1;
  }

  if (!headless) {
    tray = std::make_unique<PlatformTray>(loop);
    if (tray->start({openGui, [&service] { service.handle("agent.stop", {{"force", true}}); }})) {
      const auto status = service.handle("agent.status", {});
      tray->setQueueStatus(jsonInt(status, "activeJobs"), jsonInt(status, "queuedJobs"));
    } else {
      tray.reset();
    }
  }
  loop.run();
  service.shutdown();
  rpc.close();
  if (tray) tray->stop();
  return 0;
}
