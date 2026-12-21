#pragma once

#include "core/AppSettings.h"
#include "core/BrowserManager.h"
#include "core/JobManager.h"
#include "core/JsonUtil.h"
#include "core/LoopCallGate.h"
#include "core/RestServer.h"
#include "core/Scheduler.h"
#include "core/SubscriptionRefresher.h"

#include <nuski/core/event_loop.h>
#include <nuski/core/signal.h>
#include <nuski/core/weak_ref.h>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace CyberSnapper {

class ProjectStore;

class AgentService final : public nuski::WeakAnchor {
public:
  explicit AgentService(nuski::EventLoop &loop);
  ~AgentService();

  AgentService(const AgentService &) = delete;
  AgentService &operator=(const AgentService &) = delete;

  bool start(std::string *error = nullptr);
  void shutdown();
  JsonObj handle(const std::string &method, const JsonObj &params);
  JsonObj invokeThreadSafe(const std::string &method, const JsonObj &params);

  nuski::Signal<std::string, JsonObj> eventPublished;
  nuski::Signal<std::string, std::string> notificationRequested;
  nuski::Signal<> quitRequested;

private:
  nuski::EventLoop &m_loop;
  LoopCallGate m_callGate;
  AppSettings m_settings;
  std::unordered_map<std::string, std::shared_ptr<ProjectStore>> m_projects;
  std::vector<std::string> m_projectOrder;
  std::string m_activeProjectId;
  BrowserManager m_browsers;
  JobManager m_jobs;
  Scheduler m_scheduler;
  SubscriptionRefresher m_subscriptions;
  RestServer m_rest;
  std::vector<nuski::ScopedConnection> m_connections;
  bool m_started = false;

  std::vector<ProjectStore *> stores() const;
  ProjectStore *project(const std::string &projectId = {}) const;
  ProjectStore *projectForJob(const std::string &jobId) const;
  ProjectStore *projectForArtifact(const std::string &artifactId) const;
  ProjectStore *openProject(const std::string &root, const std::string &name, bool createProject,
                            std::string *error);
  std::string submitJob(ProjectStore *store, JobRequest request, std::string *error,
                        bool recovering = false);
  void recoverQueuedJobs();
  void rememberProject(const std::string &root);
  bool configureApi(bool enabled, std::string *plainToken, std::string *error);
  static std::string tokenHash(const std::string &token);
  static std::string generateToken();
  static JsonObj failure(const std::string &code, const std::string &message, int status = 400);
};

} // namespace CyberSnapper
