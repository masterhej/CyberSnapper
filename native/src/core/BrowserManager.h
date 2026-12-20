#pragma once

#include "core/AsyncProcess.h"
#include "core/JsonUtil.h"

#include <nuski/core/event_loop.h>
#include <nuski/core/signal.h>
#include <nuski/core/weak_ref.h>

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace CyberSnapper {

class BrowserManager final : public nuski::WeakAnchor {
public:
  explicit BrowserManager(nuski::EventLoop &loop);
  ~BrowserManager();

  BrowserManager(const BrowserManager &) = delete;
  BrowserManager &operator=(const BrowserManager &) = delete;

  JsonObj status();
  JsonObj install(const std::string &engine, bool force = false);
  JsonObj verify(const std::string &engine);
  JsonObj cancel(const std::string &installId);
  JsonObj cancelAll();
  JsonObj task(const std::string &installId) const;
  bool hasPendingOperations() const;
  int queuedCount() const;
  void shutdown();

  nuski::Signal<JsonObj> progressPublished;
  nuski::Signal<JsonObj> finishedPublished;

private:
  struct Task {
    std::string id;
    std::string engine;
    std::string operation;
    bool force = false;
  };

  nuski::EventLoop &m_loop;
  std::deque<Task> m_queue;
  std::optional<Task> m_active;
  std::unique_ptr<AsyncProcess> m_process;
  std::vector<nuski::ScopedConnection> m_processConnections;
  std::string m_stdoutBuffer;
  std::string m_stderrBuffer;
  std::vector<std::string> m_logs;
  JsonObj m_workerResult;
  std::unordered_map<std::string, JsonObj> m_tasks;
  std::unordered_map<std::string, JsonObj> m_engineResults;
  std::vector<std::string> m_taskOrder;
  bool m_shuttingDown = false;
  std::int64_t m_startedSteadyMs = 0;
  nuski::EventLoop::TimerId m_progressTimer = 0;
  nuski::EventLoop::TimerId m_cancelKillTimer = 0;

  static bool validEngine(const std::string &engine);
  static JsonObj failure(const std::string &code, const std::string &message, int status = 400);
  JsonObj enqueue(const std::string &engine, const std::string &operation, bool force);
  void updateQueuePositions();
  void startNext();
  void consumeOutput(std::string &buffer, std::string_view chunk, bool structured);
  void processLine(std::string_view line, bool structured);
  void appendLog(const std::string &line);
  void finishActive(JsonObj result, int exitCode = -1);
  void finishQueued(const Task &task, const std::string &state, const std::string &message);
};

} // namespace CyberSnapper
