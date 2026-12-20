#pragma once

#include "core/JsonUtil.h"
#include "core/Models.h"
#include "core/TimeUtil.h"

#include <nuski/core/event_loop.h>
#include <nuski/core/signal.h>
#include <nuski/core/weak_ref.h>

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace CyberSnapper {

class JobManager;
class ProjectStore;

class Scheduler final : public nuski::WeakAnchor {
public:
  using StoreProvider = std::function<std::vector<ProjectStore *>()>;
  using Submitter = std::function<std::string(ProjectStore *, JobRequest, std::string *)>;

  Scheduler(nuski::EventLoop &loop, JobManager *jobs, StoreProvider stores, Submitter submitter);
  ~Scheduler();

  Scheduler(const Scheduler &) = delete;
  Scheduler &operator=(const Scheduler &) = delete;

  void start();
  void stop();
  void checkNow();

  static std::optional<SysTime> nextOccurrence(const JsonObj &recurrence, SysTime afterUtc,
                                               std::string *error = nullptr);

  nuski::Signal<std::string, JsonObj> scheduleEvent;

private:
  nuski::EventLoop &m_loop;
  JobManager *m_jobs;
  StoreProvider m_stores;
  Submitter m_submitter;
  nuski::EventLoop::TimerId m_timer = 0;
  nuski::ScopedConnection m_jobConnection;
  std::unordered_set<std::string> m_inFlightSchedules;
  std::unordered_map<std::string, std::string> m_jobToSchedule;

  void handleJobEvent(const std::string &projectId, const JsonObj &event);
};

} // namespace CyberSnapper
