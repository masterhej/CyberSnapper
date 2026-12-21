#pragma once

#include "core/JsonUtil.h"
#include "core/Models.h"
#include "core/SqliteDb.h"

#include <nuski/core/file_lock.h>

#include <cstdint>
#include <memory>
#include <string>

namespace CyberSnapper {

class ProjectStore final {
public:
  ProjectStore();
  ~ProjectStore();

  ProjectStore(const ProjectStore &) = delete;
  ProjectStore &operator=(const ProjectStore &) = delete;

  bool open(const std::string &root, std::string *error = nullptr);
  bool create(const std::string &root, const std::string &requestedName = {},
              std::string *error = nullptr);
  bool isOpen() const;
  std::string root() const;
  std::string projectId() const;
  std::string projectName() const;
  bool allowLocalhost() const;
  bool setAllowLocalhost(bool allowed, std::string *error = nullptr);

  CaptureProfile profile(const std::string &id = "default") const;
  JsonArr profiles() const;
  bool saveProfile(const CaptureProfile &profile, std::string *error = nullptr);
  bool removeProfile(const std::string &id, std::string *error = nullptr);

  JsonArr contentRulesets() const;
  JsonObj contentRuleset(const std::string &id) const;
  JsonObj saveContentRuleset(const JsonObj &ruleset, std::string *error = nullptr);
  bool removeContentRuleset(const std::string &id, std::string *error = nullptr);

  JsonArr targetSets() const;
  JsonObj targetSet(const std::string &id) const;
  JsonObj saveTargetSet(const JsonObj &targetSet, std::string *error = nullptr);
  bool removeTargetSet(const std::string &id, std::string *error = nullptr);

  bool insertJob(const JobRequest &request, std::string *error = nullptr);
  bool updateJob(const std::string &jobId, const std::string &status,
                 const std::string &error = {}, int completedDelta = 0, int failedDelta = 0);
  bool applyWorkerEvent(const std::string &jobId, const JsonObj &event,
                        std::string *error = nullptr);
  JsonObj job(const std::string &jobId) const;
  JsonArr jobs(int limit = 200) const;
  JsonArr queuedJobs() const;

  bool appendEvent(const std::string &jobId, const JsonObj &event);
  JsonArr events(const std::string &jobId, std::int64_t afterSequence = -1) const;
  bool insertArtifact(const std::string &jobId, const JsonObj &artifact);
  JsonArr artifacts(const std::string &jobId = {}) const;
  JsonObj artifact(const std::string &artifactId) const;

  bool upsertSchedule(const JsonObj &schedule, std::string *error = nullptr);
  bool removeSchedule(const std::string &scheduleId);
  JsonArr schedules(bool enabledOnly = false) const;
  bool updateScheduleRun(const std::string &scheduleId, const std::string &lastRun,
                         const std::string &nextRun, const std::string &lastStatus);

  bool setBaseline(const std::string &key, const std::string &artifactId,
                   const std::string &relativePath = {});
  JsonObj baseline(const std::string &key) const;
  JsonArr baselines() const;
  bool removeBaseline(const std::string &key, std::string *error = nullptr);
  bool insertComparison(const JsonObj &comparison);
  JsonObj comparison(const std::string &id) const;
  JsonArr comparisons(const std::string &jobId = {}) const;
  JsonObj setComparisonReview(const std::string &comparisonId, const std::string &status,
                              const std::string &note, int expectedRevision,
                              std::string *error = nullptr);
  JsonObj acceptComparison(const std::string &comparisonId,
                           const std::string &baselineRelativePath, const std::string &note,
                           int expectedRevision, bool force, std::string *error = nullptr);
  JsonObj dashboard() const;

private:
  bool openInternal(const std::string &root, const std::string &requestedName, bool createProject,
                    std::string *error);
  bool migrate(std::string *error);
  bool writeManifest(std::string *error);
  bool execute(const std::string &sql, std::string *error = nullptr) const;
  static JsonObj parseObject(const std::string &text);
  JsonObj contentRulesetsRow(SqliteStmt &stmt) const;

  std::string m_root;
  std::string m_projectId;
  std::string m_projectName;
  bool m_allowLocalhost = false;
  SqliteDb m_db;
  std::unique_ptr<nuski::core::FileLock> m_lock;
};

} // namespace CyberSnapper
