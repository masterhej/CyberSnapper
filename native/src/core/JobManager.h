#pragma once

#include "core/AsyncProcess.h"
#include "core/JsonUtil.h"
#include "core/Models.h"

#include <nuski/core/event_loop.h>
#include <nuski/core/signal.h>
#include <nuski/core/weak_ref.h>

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>

namespace CyberSnapper {

class ProjectStore;

class JobManager final : public nuski::WeakAnchor {
public:
  explicit JobManager(nuski::EventLoop &loop);
  ~JobManager();

  JobManager(const JobManager &) = delete;
  JobManager &operator=(const JobManager &) = delete;

  std::string submit(ProjectStore *store, JobRequest request, std::string *error = nullptr);
  bool recover(ProjectStore *store, JobRequest request, std::string *error = nullptr);
  bool cancel(const std::string &jobId, std::string *error = nullptr);
  bool hasActiveJobs() const;
  int queuedCount() const;
  int activeCount() const;
  void setMaximumActiveJobs(int count);
  void shutdown();

  nuski::Signal<std::string, JsonObj> eventPublished;
  nuski::Signal<int, int> queueChanged;

private:
  struct PendingJob {
    ProjectStore *store = nullptr;
    JobRequest request;
  };

  struct ActiveJob {
    ProjectStore *store = nullptr;
    JobRequest request;
    std::unique_ptr<AsyncProcess> process;
    std::string stdoutBuffer;
    std::int64_t fallbackSequence = 0;
    bool terminalSeen = false;
    bool startedSeen = false;
    std::int64_t lastEventMs = 0;
    nuski::EventLoop::TimerId livenessTimer = 0;
    nuski::EventLoop::TimerId cancelTermTimer = 0;
    nuski::EventLoop::TimerId cancelKillTimer = 0;
    std::vector<nuski::ScopedConnection> connections;
  };

  nuski::EventLoop &m_loop;
  std::deque<PendingJob> m_queue;
  std::unordered_map<std::string, std::unique_ptr<ActiveJob>> m_active;
  int m_maximumActive = 1;
  bool m_shuttingDown = false;

  void startNext();
  void startJob(const PendingJob &pending);
  void consumeStdout(ActiveJob *active, std::string_view chunk);
  void consumeStderr(ActiveJob *active, std::string_view chunk);
  void handleWorkerEvent(ActiveJob *active, JsonObj event);
  void finishProcess(const std::string &jobId, int exitCode, bool crashed);
  void checkLiveness(const std::string &jobId);
  void publish(ProjectStore *store, JsonObj event);
  void failBeforeStart(ProjectStore *store, const JobRequest &request, const std::string &message);
  void cancelTimers(ActiveJob &active);
  static std::string validate(const JobRequest &request);
};

} // namespace CyberSnapper
