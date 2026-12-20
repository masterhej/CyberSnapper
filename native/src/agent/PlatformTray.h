#pragma once

#include <nuski/core/event_loop.h>

#include <functional>
#include <memory>
#include <string>

namespace CyberSnapper {

// Optional OS system tray integration for cybersnapper-agent.
// Skipped when --headless is passed. On platforms without an active tray
// host, start() returns false gracefully and the agent continues headless.
class PlatformTray final {
public:
  struct Callbacks {
    std::function<void()> openGui;
    std::function<void()> quitAgent;
  };

  explicit PlatformTray(nuski::EventLoop &loop);
  ~PlatformTray();

  PlatformTray(const PlatformTray &) = delete;
  PlatformTray &operator=(const PlatformTray &) = delete;

  bool start(Callbacks callbacks);
  void stop();
  void setQueueStatus(int activeJobs, int queuedJobs);
  void showNotification(const std::string &title, const std::string &message);

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

} // namespace CyberSnapper
