#pragma once

#include <nuski/core/event_loop.h>
#include <nuski/core/signal.h>
#include <nuski/core/weak_ref.h>

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace CyberSnapper {

struct AsyncProcessSpec {
  std::filesystem::path program;
  std::vector<std::string> arguments;
  std::filesystem::path workingDirectory;
  // Overlay merged over inherited environment variables.
  std::map<std::string, std::string> environmentOverlay;
};

// Interactive asynchronous child process bound to a nuski::EventLoop.
// Enforces a 3-bit drain-on-exit barrier so `finished` emits ONLY after
// stdout EOF, stderr EOF, and process reaping (with a post-reap grace timer
// that terminates orphaned grandchildren still holding inherited pipe handles).
class AsyncProcess final : public nuski::WeakAnchor {
public:
  explicit AsyncProcess(nuski::EventLoop &loop);
  ~AsyncProcess();

  AsyncProcess(const AsyncProcess &) = delete;
  AsyncProcess &operator=(const AsyncProcess &) = delete;

  bool start(const AsyncProcessSpec &spec, std::string *error = nullptr);
  bool writeStdin(std::string_view bytes);
  void closeStdin();
  void terminate();
  void kill();
  bool isRunning() const noexcept;
  bool waitForFinished(int timeoutMs);

  nuski::Signal<> started;
  nuski::Signal<std::string_view> stdoutChunk;
  nuski::Signal<std::string_view> stderrChunk;
  // exitCode, crashed (terminated by signal or forced kill)
  nuski::Signal<int, bool> finished;
  nuski::Signal<std::string> errorOccurred;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

} // namespace CyberSnapper
