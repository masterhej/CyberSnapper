#include "core/ProjectStore.h"

#include "core/Paths.h"
#include "core/PlatformUtil.h"

#include <curl/curl.h>
#include <nuski/core/fs.h>

#include <algorithm>
#include <filesystem>
#include <regex>
#include <unordered_set>
#include <utility>

namespace CyberSnapper {

namespace {

namespace fs = std::filesystem;
using Step = SqliteStmt::StepResult;

fs::path utf8Path(std::string_view text) {
  return fs::path(std::u8string(text.begin(), text.end()));
}

bool bindValue(SqliteStmt &stmt, int index, const std::string &value) {
  return stmt.bindText(index, value);
}

bool bindValue(SqliteStmt &stmt, int index, int value) {
  return stmt.bindInt(index, value);
}

bool bindValue(SqliteStmt &stmt, int index, std::int64_t value) {
  return stmt.bindInt64(index, value);
}

bool bindValue(SqliteStmt &stmt, int index, double value) {
  return stmt.bindDouble(index, value);
}

bool bindValue(SqliteStmt &stmt, int index, const std::optional<std::string> &value) {
  return stmt.bindOptionalText(index, value);
}

std::optional<std::string> nullableText(const JsonObj &obj, std::string_view key) {
  const auto *value = jsonFind(obj, key);
  if (!value || value->type() != Json::Type::String) return std::nullopt;
  return jsonValStr(*value);
}

// Always finish binding before stepping, including on reusable statements.
template<class... Args>
bool bindAll(SqliteStmt &stmt, std::string *error, const Args &...args) {
  int index = 1;
  if ((bindValue(stmt, index++, args) && ...)) return true;
  if (error) *error = stmt.lastError();
  return false;
}

template<class... Args>
bool run(const SqliteDb &db, std::string *error, std::string_view sql, const Args &...args) {
  auto stmt = db.prepare(sql, error);
  return stmt && bindAll(stmt, error, args...) && stmt.exec(error);
}

bool removeRow(const SqliteDb &db, std::string_view sql, const std::string &id,
               const char *missing, std::string *error) {
  if (!run(db, error, sql, id)) return false;
  if (db.changes() > 0) return true;
  if (error) *error = missing;
  return false;
}

JsonObj objectColumn(const SqliteStmt &stmt, int col) {
  return jsonParseObj(stmt.columnText(col)).value_or(JsonObj{});
}

JsonArr arrayColumn(const SqliteStmt &stmt, int col) {
  return jsonParseArr(stmt.columnText(col)).value_or(JsonArr{});
}

// ALTER TABLE appends columns, so upgraded databases can have different physical layouts.
const std::string kJobs =
    "SELECT id,project_id,status,source,created_at,started_at,finished_at,error,"
    "completed_artifacts,failed_artifacts,request_json FROM jobs ";

JsonObj queryJob(const SqliteStmt &stmt) {
  return {{"id", stmt.columnText(0)}, {"projectId", stmt.columnText(1)},
          {"status", stmt.columnText(2)}, {"source", stmt.columnText(3)},
          {"createdAt", stmt.columnText(4)}, {"startedAt", stmt.columnText(5)},
          {"finishedAt", stmt.columnText(6)}, {"error", stmt.columnText(7)},
          {"completedArtifacts", stmt.columnInt(8)}, {"failedArtifacts", stmt.columnInt(9)},
          {"request", objectColumn(stmt, 10)}};
}

const std::string kComparisons =
    "SELECT c.id,c.job_id,c.comparison_key,c.baseline_artifact_id,c.current_artifact_id,"
    "c.status,c.mismatch_ratio,c.diff_relative_path,c.created_at,c.target_url,c.target_id,"
    "c.target_name,c.target_set_id,c.target_set_name,c.engine,c.viewport_id,c.viewport_name,"
    "c.capture_mode,c.format,c.analysis_width,c.analysis_height,c.analysis_scale,"
    "c.baseline_relative_path,c.metadata_json,r.status AS review_status,r.note AS review_note,"
    "r.reviewed_at,r.updated_at AS review_updated_at,r.revision AS review_revision,r.promoted_artifact_id "
    "FROM comparisons c LEFT JOIN comparison_reviews r ON r.comparison_id=c.id ";

JsonObj queryComparison(const SqliteStmt &stmt) {
  JsonObj out = objectColumn(stmt, 23);
  out["id"] = stmt.columnText(0);
  out["jobId"] = stmt.columnText(1);
  out["comparisonKey"] = stmt.columnText(2);
  out["baselineArtifactId"] = stmt.columnText(3);
  out["currentArtifactId"] = stmt.columnText(4);
  out["status"] = stmt.columnText(5);
  out["mismatchRatio"] = stmt.columnDouble(6);
  out["diffRelativePath"] = stmt.columnText(7);
  out["createdAt"] = stmt.columnText(8);
  out["url"] = stmt.columnText(9);
  out["targetId"] = stmt.columnText(10);
  out["targetName"] = stmt.columnText(11);
  out["targetSetId"] = stmt.columnText(12);
  out["targetSetName"] = stmt.columnText(13);
  out["engine"] = stmt.columnText(14);
  out["viewportId"] = stmt.columnText(15);
  out["viewportName"] = stmt.columnText(16);
  out["captureMode"] = stmt.columnText(17);
  out["format"] = stmt.columnText(18);
  out["analysisWidth"] = stmt.columnInt(19);
  out["analysisHeight"] = stmt.columnInt(20);
  out["analysisScale"] = stmt.columnDouble(21);
  out["baselineRelativePath"] = stmt.columnText(22);
  if (jsonStr(out, "status") == "matched") {
    out["review"] = nullptr;
  } else {
    out["review"] = JsonObj{
        {"status", stmt.isNull(24) ? "unreviewed" : stmt.columnText(24)},
        {"note", stmt.columnOptionalText(25).value_or("")},
        {"reviewedAt", stmt.columnOptionalText(26).value_or("")},
        {"updatedAt", stmt.columnOptionalText(27).value_or("")},
        {"revision", stmt.isNull(28) ? 0 : stmt.columnInt64(28)},
        {"promotedArtifactId", stmt.columnOptionalText(29).value_or("")}};
  }
  return out;
}

bool recoverJobs(ProjectStore &store, const SqliteDb &db, std::string *error) {
  SqliteTx tx(db, error);
  if (!tx.active()) return false;
  auto pending = db.prepare(
      "SELECT id,(SELECT COALESCE(MAX(sequence),0)+1 FROM events WHERE job_id=jobs.id) "
      "FROM jobs WHERE status IN ('preparing','running','cancelling')", error);
  if (!pending) return false;
  std::vector<std::pair<std::string, std::int64_t>> interrupted;
  for (;;) {
    const auto result = pending.step(error);
    if (result == Step::Error) return false;
    if (result == Step::Done) break;
    interrupted.emplace_back(pending.columnText(0), pending.columnInt64(1));
  }
  for (const auto &[id, sequence] : interrupted) {
    const std::string message = "Agent stopped before the job completed";
    const JsonObj event{{"protocolVersion", 2}, {"sequence", sequence}, {"timestamp", utcNow()},
                        {"type", "job_interrupted"}, {"jobId", id}, {"message", message}};
    if (!store.updateJob(id, "interrupted", message) || !store.appendEvent(id, event)) {
      if (error) *error = db.lastError();
      return false;
    }
  }
  return tx.commit(error);
}

} // namespace

ProjectStore::ProjectStore() = default;

ProjectStore::~ProjectStore() {
  // Release the database before giving up ownership of the project directory.
  m_db.close();
}

bool ProjectStore::open(const std::string &root, std::string *error) {
  return openInternal(root, {}, false, error);
}

bool ProjectStore::create(const std::string &root, const std::string &requestedName, std::string *error) {
  return openInternal(root, requestedName, true, error);
}

bool ProjectStore::openInternal(const std::string &root, const std::string &requestedName,
                                bool createProject, std::string *error) {
  if (isOpen()) {
    if (error) *error = "Project store is already open";
    return false;
  }
  if (Platform::trim(root).empty() || root.find('\0') != std::string::npos) {
    if (error) *error = "Invalid project folder";
    return false;
  }
  std::error_code ec;
  auto directory = fs::absolute(utf8Path(root), ec).lexically_normal();
  if (ec) {
    if (error) *error = "Invalid project folder";
    return false;
  }
  if (!directory.has_filename() && directory != directory.root_path()) directory = directory.parent_path();
  // Publish project state only after all initialization and recovery steps succeed.
  ProjectStore pending;
  pending.m_root = Platform::toGenericUtf8(directory);
  const auto database = directory / ".cybersnapper/project.sqlite";
  JsonObj manifest;
  if (createProject) {
    const bool exists = fs::exists(directory, ec);
    if (ec || (exists && (!fs::is_directory(directory, ec) || !fs::is_empty(directory, ec)))) {
      if (error) *error = "A new project folder must be empty: " + pending.m_root;
      return false;
    }
  } else {
    const auto bytes = Platform::readFileBytes(directory / "project.cybersnapper.json");
    if (!bytes) {
      if (error) *error = "This folder is not a CyberSnapper 2 project (project.cybersnapper.json is missing)";
      return false;
    }
    std::string parseError;
    auto parsed = jsonParseObj(*bytes, &parseError);
    if (!parsed || jsonStr(*parsed, "projectId").empty() || jsonDouble(*parsed, "schemaVersion") != 1) {
      if (error) *error = parseError.empty() ? "This project manifest is invalid or unsupported"
                                             : "Could not parse the project manifest: " + parseError;
      return false;
    }
    manifest = std::move(*parsed);
    const auto relative = jsonStr(manifest, "database");
    const auto declaredDatabase = directory / utf8Path(relative);
    if (relative.empty() || relative.find('\0') != std::string::npos ||
        !fs::is_regular_file(database, ec) || !Platform::isPathInsideRoot(directory, database) ||
        !Platform::isPathInsideRoot(directory, declaredDatabase) ||
        !fs::equivalent(declaredDatabase, database, ec)) {
      if (error) *error = "The project database is missing or outside the project folder";
      return false;
    }
  }

  if (!Paths::ensureDirectory(pending.m_root, error)) return false;
  for (const auto *subdir : {".cybersnapper", ".cybersnapper/previews", ".cybersnapper/diffs",
                             ".cybersnapper/logs", ".cybersnapper/tmp", ".cybersnapper/rulesets",
                             "captures", "baselines"}) {
    if (!Paths::ensureDirectory(Platform::toGenericUtf8(directory / subdir), error)) return false;
  }

  pending.m_lock = std::make_unique<nuski::core::FileLock>(directory / ".cybersnapper/project.lock");
  if (!pending.m_lock->lock(100)) {
    if (error) *error = "Project is already open in another CyberSnapper agent: " + pending.m_root;
    return false;
  }
  pending.m_projectId = createProject ? newId() : jsonStr(manifest, "projectId");
  pending.m_projectName = createProject ? Platform::trim(requestedName) : jsonStr(manifest, "name");
  if (pending.m_projectName.empty()) pending.m_projectName = Platform::toGenericUtf8(directory.filename());
  if (pending.m_projectName.empty()) pending.m_projectName = "CyberSnapper Project";
  pending.m_allowLocalhost = jsonBool(manifest, "allowLocalhost");

  if (!pending.m_db.open(database, error) || !pending.migrate(error) || !pending.writeManifest(error) ||
      !recoverJobs(pending, pending.m_db, error) ||
      (pending.profile().id.empty() && !pending.saveProfile(defaultProfile(), error))) {
    return false;
  }
  m_root = std::move(pending.m_root);
  m_projectId = std::move(pending.m_projectId);
  m_projectName = std::move(pending.m_projectName);
  m_allowLocalhost = pending.m_allowLocalhost;
  m_db = std::move(pending.m_db);
  m_lock = std::move(pending.m_lock);
  return true;
}

bool ProjectStore::isOpen() const { return m_db.isOpen(); }
std::string ProjectStore::root() const { return m_root; }
std::string ProjectStore::projectId() const { return m_projectId; }
std::string ProjectStore::projectName() const { return m_projectName; }
bool ProjectStore::allowLocalhost() const { return m_allowLocalhost; }

bool ProjectStore::setAllowLocalhost(bool allowed, std::string *error) {
  if (m_allowLocalhost == allowed) return true;
  m_allowLocalhost = allowed;
  if (writeManifest(error)) return true;
  m_allowLocalhost = !allowed;
  return false;
}

bool ProjectStore::execute(const std::string &sql, std::string *error) const {
  if (m_db.exec(sql, error)) return true;
  if (error) *error += " — " + sql;
  return false;
}

bool ProjectStore::migrate(std::string *error) {
  static const std::string statements[] = {
      "CREATE TABLE IF NOT EXISTS metadata (key TEXT PRIMARY KEY, value TEXT NOT NULL)",
      "CREATE TABLE IF NOT EXISTS profiles (id TEXT PRIMARY KEY, name TEXT NOT NULL, json TEXT NOT NULL, updated_at TEXT NOT NULL)",
      "CREATE TABLE IF NOT EXISTS jobs (id TEXT PRIMARY KEY, project_id TEXT NOT NULL, status TEXT NOT NULL, source TEXT NOT NULL, created_at TEXT NOT NULL, started_at TEXT DEFAULT '', finished_at TEXT DEFAULT '', error TEXT DEFAULT '', completed_artifacts INTEGER DEFAULT 0, failed_artifacts INTEGER DEFAULT 0, request_json TEXT NOT NULL)",
      "CREATE INDEX IF NOT EXISTS jobs_created_idx ON jobs(created_at DESC)",
      "CREATE TABLE IF NOT EXISTS events (job_id TEXT NOT NULL, sequence INTEGER NOT NULL, type TEXT NOT NULL, created_at TEXT NOT NULL, event_json TEXT NOT NULL, PRIMARY KEY(job_id, sequence), FOREIGN KEY(job_id) REFERENCES jobs(id) ON DELETE CASCADE)",
      "CREATE TABLE IF NOT EXISTS artifacts (id TEXT PRIMARY KEY, job_id TEXT NOT NULL, target_url TEXT NOT NULL, target_id TEXT DEFAULT '', target_name TEXT DEFAULT '', target_set_id TEXT DEFAULT '', target_set_name TEXT DEFAULT '', engine TEXT NOT NULL, viewport_id TEXT NOT NULL, viewport_name TEXT NOT NULL, capture_mode TEXT NOT NULL, format TEXT NOT NULL, relative_path TEXT NOT NULL, width INTEGER DEFAULT 0, height INTEGER DEFAULT 0, sha256 TEXT DEFAULT '', status TEXT NOT NULL, error TEXT DEFAULT '', created_at TEXT NOT NULL, metadata_json TEXT NOT NULL, FOREIGN KEY(job_id) REFERENCES jobs(id) ON DELETE CASCADE)",
      "CREATE INDEX IF NOT EXISTS artifacts_job_idx ON artifacts(job_id)",
      "CREATE TABLE IF NOT EXISTS baselines (comparison_key TEXT PRIMARY KEY, artifact_id TEXT NOT NULL, relative_path TEXT DEFAULT '', updated_at TEXT NOT NULL)",
      "CREATE TABLE IF NOT EXISTS comparisons (id TEXT PRIMARY KEY, job_id TEXT NOT NULL, comparison_key TEXT NOT NULL, baseline_artifact_id TEXT, current_artifact_id TEXT, status TEXT NOT NULL, mismatch_ratio REAL DEFAULT 0, diff_relative_path TEXT DEFAULT '', created_at TEXT NOT NULL, target_url TEXT DEFAULT '', target_id TEXT DEFAULT '', target_name TEXT DEFAULT '', target_set_id TEXT DEFAULT '', target_set_name TEXT DEFAULT '', engine TEXT DEFAULT '', viewport_id TEXT DEFAULT '', viewport_name TEXT DEFAULT '', capture_mode TEXT DEFAULT '', format TEXT DEFAULT '', analysis_width INTEGER DEFAULT 0, analysis_height INTEGER DEFAULT 0, analysis_scale REAL DEFAULT 1, baseline_relative_path TEXT DEFAULT '', metadata_json TEXT NOT NULL)",
      "CREATE INDEX IF NOT EXISTS comparisons_job_idx ON comparisons(job_id)",
      "CREATE TABLE IF NOT EXISTS schedules (id TEXT PRIMARY KEY, name TEXT NOT NULL, enabled INTEGER NOT NULL, profile_id TEXT NOT NULL, target_set_id TEXT DEFAULT '', urls_json TEXT NOT NULL, recurrence_json TEXT NOT NULL, last_run TEXT DEFAULT '', next_run TEXT NOT NULL, last_status TEXT DEFAULT '', updated_at TEXT NOT NULL)",
      "CREATE TABLE IF NOT EXISTS target_sets (id TEXT PRIMARY KEY, name TEXT NOT NULL COLLATE NOCASE UNIQUE, description TEXT NOT NULL DEFAULT '', revision INTEGER NOT NULL DEFAULT 1, created_at TEXT NOT NULL, updated_at TEXT NOT NULL)",
      "CREATE TABLE IF NOT EXISTS targets (id TEXT PRIMARY KEY, target_set_id TEXT NOT NULL, position INTEGER NOT NULL, label TEXT NOT NULL DEFAULT '', url TEXT NOT NULL, enabled INTEGER NOT NULL DEFAULT 1, FOREIGN KEY(target_set_id) REFERENCES target_sets(id) ON DELETE CASCADE, UNIQUE(target_set_id, position))",
      "CREATE INDEX IF NOT EXISTS targets_set_position_idx ON targets(target_set_id,position)",
      "CREATE TABLE IF NOT EXISTS comparison_reviews (comparison_id TEXT PRIMARY KEY, status TEXT NOT NULL CHECK(status IN ('unreviewed','accepted','ignored')), note TEXT NOT NULL DEFAULT '', reviewed_at TEXT DEFAULT '', updated_at TEXT NOT NULL, revision INTEGER NOT NULL DEFAULT 1, promoted_artifact_id TEXT DEFAULT '', FOREIGN KEY(comparison_id) REFERENCES comparisons(id) ON DELETE CASCADE)",
      "CREATE TABLE IF NOT EXISTS content_rulesets (id TEXT PRIMARY KEY, name TEXT NOT NULL, kind TEXT NOT NULL DEFAULT 'custom' CHECK(kind IN ('custom','subscription')), source_url TEXT NOT NULL DEFAULT '', rules_text TEXT NOT NULL DEFAULT '', actions_json TEXT NOT NULL DEFAULT '[]', auto_update INTEGER NOT NULL DEFAULT 0, etag TEXT NOT NULL DEFAULT '', last_modified TEXT NOT NULL DEFAULT '', digest TEXT NOT NULL DEFAULT '', updated_at TEXT NOT NULL)",
  };
  SqliteTx tx(m_db, error);
  if (!tx.active() || !execute(statements[0], error)) return false;
  std::int64_t schemaVersion = 0;
  {
    auto version = m_db.prepare("SELECT value FROM metadata WHERE key='schemaVersion'", error);
    if (!version) return false;
    const auto result = version.step(error);
    if (result == Step::Error) return false;
    if (result == Step::Row) schemaVersion = version.columnInt64(0);
  }
  if (schemaVersion > 5) {
    if (error) *error = "This project uses newer database schema " + std::to_string(schemaVersion);
    return false;
  }
  for (std::size_t i = 1; i < std::size(statements); ++i) {
    if (!execute(statements[i], error)) return false;
  }

  static const std::pair<std::string, std::string> additions[] = {
      {"baselines", "relative_path TEXT DEFAULT ''"},
      {"artifacts", "target_id TEXT DEFAULT ''"}, {"artifacts", "target_name TEXT DEFAULT ''"},
      {"artifacts", "target_set_id TEXT DEFAULT ''"}, {"artifacts", "target_set_name TEXT DEFAULT ''"},
      {"comparisons", "target_url TEXT DEFAULT ''"}, {"comparisons", "target_id TEXT DEFAULT ''"},
      {"comparisons", "target_name TEXT DEFAULT ''"}, {"comparisons", "target_set_id TEXT DEFAULT ''"},
      {"comparisons", "target_set_name TEXT DEFAULT ''"}, {"comparisons", "engine TEXT DEFAULT ''"},
      {"comparisons", "viewport_id TEXT DEFAULT ''"}, {"comparisons", "viewport_name TEXT DEFAULT ''"},
      {"comparisons", "capture_mode TEXT DEFAULT ''"}, {"comparisons", "format TEXT DEFAULT ''"},
      {"comparisons", "analysis_width INTEGER DEFAULT 0"}, {"comparisons", "analysis_height INTEGER DEFAULT 0"},
      {"comparisons", "analysis_scale REAL DEFAULT 1"}, {"comparisons", "baseline_relative_path TEXT DEFAULT ''"},
      {"schedules", "target_set_id TEXT DEFAULT ''"},
  };
  for (const auto &[table, definition] : additions) {
    auto column = m_db.prepare("SELECT 1 FROM pragma_table_info(?) WHERE name=?", error);
    if (!column || !bindAll(column, error, table, definition.substr(0, definition.find(' ')))) return false;
    const auto result = column.step(error);
    if (result == Step::Error) return false;
    if (result == Step::Done && !execute("ALTER TABLE " + table + " ADD COLUMN " + definition, error))
      return false;
  }
  static const std::string indexes[] = {
      "CREATE INDEX IF NOT EXISTS comparisons_status_created_idx ON comparisons(status,created_at DESC,id DESC)",
      "CREATE INDEX IF NOT EXISTS comparisons_target_created_idx ON comparisons(target_set_id,created_at DESC,id DESC)",
      "CREATE INDEX IF NOT EXISTS comparison_reviews_status_idx ON comparison_reviews(status,updated_at DESC)",
      "CREATE INDEX IF NOT EXISTS jobs_status_created_idx ON jobs(status,created_at DESC)",
      "CREATE INDEX IF NOT EXISTS schedules_target_set_idx ON schedules(target_set_id)"};
  for (const auto &statement : indexes) {
    if (!execute(statement, error)) return false;
  }
  if (schemaVersion < 4) {
    if (!execute("UPDATE artifacts SET target_id=COALESCE(json_extract(metadata_json,'$.targetId'),''),target_name=COALESCE(json_extract(metadata_json,'$.targetName'),''),target_set_id=COALESCE(json_extract(metadata_json,'$.targetSetId'),''),target_set_name=COALESCE(json_extract(metadata_json,'$.targetSetName'),'')", error) ||
        !execute("UPDATE comparisons SET target_url=COALESCE((SELECT target_url FROM artifacts WHERE artifacts.id=comparisons.current_artifact_id),''),target_id=COALESCE((SELECT target_id FROM artifacts WHERE artifacts.id=comparisons.current_artifact_id),''),target_name=COALESCE((SELECT target_name FROM artifacts WHERE artifacts.id=comparisons.current_artifact_id),''),target_set_id=COALESCE((SELECT target_set_id FROM artifacts WHERE artifacts.id=comparisons.current_artifact_id),''),target_set_name=COALESCE((SELECT target_set_name FROM artifacts WHERE artifacts.id=comparisons.current_artifact_id),''),engine=COALESCE((SELECT engine FROM artifacts WHERE artifacts.id=comparisons.current_artifact_id),''),viewport_id=COALESCE((SELECT viewport_id FROM artifacts WHERE artifacts.id=comparisons.current_artifact_id),''),viewport_name=COALESCE((SELECT viewport_name FROM artifacts WHERE artifacts.id=comparisons.current_artifact_id),''),capture_mode=COALESCE((SELECT capture_mode FROM artifacts WHERE artifacts.id=comparisons.current_artifact_id),''),format=COALESCE((SELECT format FROM artifacts WHERE artifacts.id=comparisons.current_artifact_id),'')", error)) {
      return false;
    }
  }
  return execute("INSERT INTO metadata(key,value) VALUES('schemaVersion','5') "
                 "ON CONFLICT(key) DO UPDATE SET value=excluded.value", error) && tx.commit(error);
}

bool ProjectStore::writeManifest(std::string *error) {
  const auto path = utf8Path(m_root) / "project.cybersnapper.json";
  std::string createdAt;
  if (auto existing = Platform::readFileBytes(path))
    createdAt = jsonStr(parseObject(*existing), "createdAt");
  if (createdAt.empty()) createdAt = utcNow();
  const JsonObj manifest{{"schemaVersion", 1}, {"projectId", m_projectId}, {"name", m_projectName},
                         {"createdAt", createdAt}, {"database", ".cybersnapper/project.sqlite"},
                         {"captureRoot", "captures"}, {"allowLocalhost", m_allowLocalhost}};
  return nuski::core::AtomicFile::write(path, jsonIndented(manifest) + "\n", error);
}

CaptureProfile ProjectStore::profile(const std::string &id) const {
  auto stmt = m_db.prepare("SELECT json FROM profiles WHERE id=?");
  if (!stmt.bindText(1, id) || stmt.step() != Step::Row) return {};
  return profileFromJson(parseObject(stmt.columnText(0)));
}

JsonArr ProjectStore::profiles() const {
  JsonArr out;
  auto stmt = m_db.prepare("SELECT json FROM profiles ORDER BY name COLLATE NOCASE");
  while (stmt.step() == Step::Row)
    out.emplace_back(toJson(profileFromJson(parseObject(stmt.columnText(0)))));
  return out;
}

bool ProjectStore::saveProfile(const CaptureProfile &profileValue, std::string *error) {
  auto normalized = profileFromJson(toJson(profileValue));
  if (normalized.id.empty()) normalized.id = newId();
  return run(m_db, error,
             "INSERT INTO profiles(id,name,json,updated_at) VALUES(?,?,?,?) "
             "ON CONFLICT(id) DO UPDATE SET name=excluded.name,json=excluded.json,updated_at=excluded.updated_at",
             normalized.id, normalized.name, jsonCompact(toJson(normalized)), utcNow());
}

bool ProjectStore::removeProfile(const std::string &id, std::string *error) {
  if (id == "default") {
    if (error) *error = "The default profile cannot be removed";
    return false;
  }
  return removeRow(m_db, "DELETE FROM profiles WHERE id=?", id, "Profile not found", error);
}

namespace {

const std::string kRulesets =
    "SELECT id,name,kind,source_url,rules_text,actions_json,auto_update,etag,last_modified,digest,"
    "updated_at FROM content_rulesets ";

// Keep structured actions within the bounds enforced in worker/src/blocking.ts.
bool validStructuredAction(const JsonObj &action) {
  static const std::regex invalidDomainChar(R"([^a-z0-9*_.\-])");
  static const std::regex selectorPattern(R"(^[A-Za-z0-9_\-.>#\[\]=|^$:*~\s,"']+$)");
  const auto domains = jsonArr(action, "domains");
  if (domains.empty() || domains.size() > 8) return false;
  for (const auto &domain : domains) {
    const auto text = jsonValStr(domain);
    if (text.empty() || std::regex_search(text, invalidDomainChar)) return false;
  }
  const auto selector = jsonStr(action, "selector");
  if (selector.empty() || selector.size() > 200 || selector.find("..") != std::string::npos ||
      !std::regex_match(selector, selectorPattern)) return false;
  const auto kind = jsonStr(action, "action");
  if (kind != "click" && kind != "hide") return false;
  const auto delayMs = jsonInt64(action, "delayMs", -1);
  return delayMs >= 0 && delayMs <= 5000;
}

} // namespace

JsonObj ProjectStore::contentRulesetsRow(SqliteStmt &stmt) const {
  return {{"id", stmt.columnText(0)}, {"name", stmt.columnText(1)}, {"kind", stmt.columnText(2)},
          {"sourceUrl", stmt.columnText(3)}, {"rulesText", stmt.columnText(4)},
          {"actions", arrayColumn(stmt, 5)}, {"autoUpdate", stmt.columnInt(6) != 0},
          {"etag", stmt.columnText(7)}, {"lastModified", stmt.columnText(8)},
          {"digest", stmt.columnText(9)}, {"updatedAt", stmt.columnText(10)}};
}

JsonArr ProjectStore::contentRulesets() const {
  JsonArr out;
  auto stmt = m_db.prepare(kRulesets + "ORDER BY name COLLATE NOCASE");
  while (stmt.step() == Step::Row) out.emplace_back(contentRulesetsRow(stmt));
  return out;
}

JsonObj ProjectStore::contentRuleset(const std::string &id) const {
  auto stmt = m_db.prepare(kRulesets + "WHERE id=?");
  if (!stmt.bindText(1, id) || stmt.step() != Step::Row) return {};
  return contentRulesetsRow(stmt);
}

JsonObj ProjectStore::saveContentRuleset(const JsonObj &value, std::string *error) {
  auto id = Platform::trim(jsonStr(value, "id"));
  const auto name = Platform::truncateUtf16Units(Platform::trim(jsonStr(value, "name")), 200);
  if (name.empty()) {
    if (error) *error = "A ruleset name is required";
    return {};
  }
  const auto kind = jsonStr(value, "kind", "custom");
  if (kind != "custom" && kind != "subscription") {
    if (error) *error = "Ruleset kind must be custom or subscription";
    return {};
  }
  const auto rulesText = jsonStr(value, "rulesText");
  constexpr std::size_t kMaxRules = 10 * 1024 * 1024;
  if (rulesText.size() > kMaxRules) {
    if (error) *error = "A ruleset may not exceed 10 MiB of filter text";
    return {};
  }
  const auto actions = jsonArr(value, "actions");
  if (actions.size() > 200) {
    if (error) *error = "A ruleset may not define more than 200 actions";
    return {};
  }
  for (const auto &action : actions) {
    if (!validStructuredAction(jsonValObj(action))) {
      if (error) *error = "A structured action is malformed or unsafe";
      return {};
    }
  }
  if (kind == "custom" && actions.empty() && Platform::trim(rulesText).empty()) {
    if (error) *error = "A custom ruleset needs at least one rule or action";
    return {};
  }
  if (id.empty()) id = newId();
  if (!run(m_db, error,
           "INSERT INTO content_rulesets(id,name,kind,source_url,rules_text,actions_json,"
           "auto_update,etag,last_modified,digest,updated_at) "
           "VALUES(?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET "
           "name=excluded.name,kind=excluded.kind,source_url=excluded.source_url,"
           "rules_text=excluded.rules_text,actions_json=excluded.actions_json,"
           "auto_update=excluded.auto_update,etag=excluded.etag,last_modified=excluded.last_modified,"
           "digest=excluded.digest,updated_at=excluded.updated_at",
           id, name, kind, jsonStr(value, "sourceUrl"), rulesText, jsonCompact(actions),
           jsonBool(value, "autoUpdate") ? 1 : 0, jsonStr(value, "etag"), jsonStr(value, "lastModified"),
           jsonStr(value, "digest"), utcNow())) return {};
  JsonObj normalized = value;
  normalized["id"] = id;
  return normalized;
}

bool ProjectStore::removeContentRuleset(const std::string &id, std::string *error) {
  return removeRow(m_db, "DELETE FROM content_rulesets WHERE id=?", id, "Ruleset not found", error);
}

namespace {

JsonObj targetSetRow(const SqliteStmt &stmt) {
  return {{"id", stmt.columnText(0)}, {"name", stmt.columnText(1)},
          {"description", stmt.columnText(2)}, {"revision", stmt.columnInt(3)},
          {"createdAt", stmt.columnText(4)}, {"updatedAt", stmt.columnText(5)}};
}

std::string urlPart(CURLU *url, CURLUPart part) {
  char *raw = nullptr;
  if (curl_url_get(url, part, &raw, 0) != CURLUE_OK) return {};
  std::unique_ptr<char, decltype(&curl_free)> text(raw, curl_free);
  return text.get();
}

// Parse locally. The URL API removes dot segments without resolving or fetching the host.
std::string normalizeTargetUrl(std::string input) {
  input = Platform::trim(input);
  if (input.empty() || input.find('\0') != std::string::npos) return {};
  if (input.find("://") == std::string::npos) input.insert(0, "https://");
  const auto authority = input.find("://") + 3;
  const auto end = input.find_first_of("/?#", authority);
  if (end == authority) return {};
  const bool hasPath = end != std::string::npos && input[end] == '/';
  std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
  if (!url || curl_url_set(url.get(), CURLUPART_URL, input.c_str(), CURLU_DISALLOW_USER) != CURLUE_OK)
    return {};
  const auto scheme = Platform::toLowerAscii(urlPart(url.get(), CURLUPART_SCHEME));
  const auto host = Platform::toLowerAscii(urlPart(url.get(), CURLUPART_HOST));
  if ((scheme != "http" && scheme != "https") || host.empty()) return {};
  if (curl_url_set(url.get(), CURLUPART_HOST, host.c_str(), 0) != CURLUE_OK ||
      curl_url_set(url.get(), CURLUPART_FRAGMENT, nullptr, 0) != CURLUE_OK) return {};
  auto normalized = urlPart(url.get(), CURLUPART_URL);
  // A bare origin is stored without libcurl's implicit trailing slash.
  if (!hasPath) {
    const auto delimiter = normalized.find_first_of("/?", scheme.size() + 3);
    if (delimiter != std::string::npos && normalized[delimiter] == '/') normalized.erase(delimiter, 1);
  }
  return normalized;
}

} // namespace

JsonArr ProjectStore::targetSets() const {
  JsonArr out;
  auto stmt = m_db.prepare(
      "SELECT s.id,s.name,s.description,s.revision,s.created_at,s.updated_at,COUNT(t.id),"
      "SUM(CASE WHEN t.enabled=1 THEN 1 ELSE 0 END) FROM target_sets s "
      "LEFT JOIN targets t ON t.target_set_id=s.id GROUP BY s.id ORDER BY s.name COLLATE NOCASE");
  while (stmt.step() == Step::Row) {
    auto row = targetSetRow(stmt);
    row["targetCount"] = stmt.columnInt(6);
    row["enabledCount"] = stmt.columnInt(7);
    out.emplace_back(std::move(row));
  }
  return out;
}

JsonObj ProjectStore::targetSet(const std::string &id) const {
  auto stmt = m_db.prepare("SELECT id,name,description,revision,created_at,updated_at FROM target_sets WHERE id=?");
  if (!stmt.bindText(1, id) || stmt.step() != Step::Row) return {};
  auto out = targetSetRow(stmt);
  auto targets = m_db.prepare("SELECT id,label,url,enabled,position FROM targets WHERE target_set_id=? ORDER BY position,id");
  if (!targets.bindText(1, id)) return {};
  JsonArr entries;
  while (targets.step() == Step::Row) {
    entries.emplace_back(JsonObj{{"id", targets.columnText(0)}, {"label", targets.columnText(1)},
                                 {"url", targets.columnText(2)}, {"enabled", targets.columnInt(3) != 0},
                                 {"position", targets.columnInt(4)}});
  }
  out["targets"] = std::move(entries);
  return out;
}

JsonObj ProjectStore::saveTargetSet(const JsonObj &value, std::string *error) {
  auto id = jsonStr(value, "id");
  if (id.empty()) id = newId();
  const auto name = Platform::truncateUtf16Units(Platform::trim(jsonStr(value, "name")), 256);
  if (name.empty()) {
    if (error) *error = "A target set name is required";
    return {};
  }
  const auto targets = jsonArr(value, "targets");
  if (targets.size() > 1000) {
    if (error) *error = "A target set may contain at most 1,000 targets";
    return {};
  }
  struct TargetRow {
    std::string id;
    std::string label;
    std::string url;
    bool enabled;
  };
  std::vector<TargetRow> rows;
  rows.reserve(targets.size());
  std::unordered_set<std::string> seen;
  for (const auto &entry : targets) {
    const auto target = jsonValObj(entry);
    auto url = normalizeTargetUrl(jsonStr(target, "url"));
    if (url.empty()) {
      if (error) *error = "Targets require valid HTTP or HTTPS URLs without credentials";
      return {};
    }
    if (!seen.insert(url).second) {
      if (error) *error = "A target set cannot contain duplicate URLs";
      return {};
    }
    auto targetId = jsonStr(target, "id");
    if (targetId.empty()) targetId = newId();
    rows.push_back({std::move(targetId), Platform::trim(jsonStr(target, "label")),
                    std::move(url), jsonBool(target, "enabled", true)});
  }

  const auto description = Platform::trim(jsonStr(value, "description"));
  SqliteTx tx(m_db, error);
  if (!tx.active()) return {};
  const auto now = utcNow();
  if (!run(m_db, error,
           "INSERT INTO target_sets(id,name,description,revision,created_at,updated_at) VALUES(?,?,?,1,?,?) "
           "ON CONFLICT(id) DO UPDATE SET name=excluded.name,description=excluded.description,"
           "revision=target_sets.revision+1,updated_at=excluded.updated_at",
           id, name, description, now, now) ||
      !run(m_db, error, "DELETE FROM targets WHERE target_set_id=?", id)) return {};

  auto insert = m_db.prepare(
      "INSERT INTO targets(id,target_set_id,position,label,url,enabled) VALUES(?,?,?,?,?,?)", error);
  if (!insert) return {};
  int position = 0;
  for (const auto &row : rows) {
    if (!bindAll(insert, error, row.id, id, position++, row.label, row.url, row.enabled ? 1 : 0) ||
        !insert.exec(error)) return {};
    insert.reset();
  }
  if (!tx.commit(error)) return {};
  return targetSet(id);
}

bool ProjectStore::removeTargetSet(const std::string &id, std::string *error) {
  SqliteTx tx(m_db, error);
  if (!tx.active()) return false;
  auto deps = m_db.prepare("SELECT name FROM schedules WHERE target_set_id=? ORDER BY name", error);
  if (!deps || !bindAll(deps, error, id)) return false;
  std::vector<std::string> names;
  for (;;) {
    const auto result = deps.step(error);
    if (result == Step::Error) return false;
    if (result == Step::Done) break;
    names.push_back(deps.columnText(0));
  }
  if (!names.empty()) {
    if (error) *error = "Target set is used by: " + Platform::join(names, ", ");
    return false;
  }
  return removeRow(m_db, "DELETE FROM target_sets WHERE id=?", id, "Target set not found", error) &&
         tx.commit(error);
}

bool ProjectStore::insertJob(const JobRequest &request, std::string *error) {
  SqliteTx tx(m_db, error);
  if (!tx.active()) return false;
  const auto createdAt = utcNow();
  if (!run(m_db, error,
           "INSERT INTO jobs(id,project_id,status,source,created_at,request_json) VALUES(?,?,'queued',?,?,?)",
           request.id, m_projectId, request.source, createdAt, jsonCompact(toJson(request)))) return false;
  const JsonObj queued{{"protocolVersion", 2}, {"sequence", 1}, {"timestamp", createdAt},
                       {"type", "job_queued"}, {"jobId", request.id}, {"status", "queued"}};
  if (!appendEvent(request.id, queued)) {
    if (error) *error = m_db.lastError();
    return false;
  }
  return tx.commit(error);
}

bool ProjectStore::updateJob(const std::string &jobId, const std::string &status, const std::string &error,
                             int completedDelta, int failedDelta) {
  return run(m_db, nullptr,
             "UPDATE jobs SET status=?1, error=CASE WHEN ?2='' THEN error ELSE ?2 END, "
             "started_at=CASE WHEN ?1='running' AND started_at='' THEN ?3 ELSE started_at END, "
             "finished_at=CASE WHEN ?1 IN ('succeeded','partial','failed','cancelled','interrupted') "
             "THEN ?3 ELSE finished_at END, completed_artifacts=completed_artifacts+?4, "
             "failed_artifacts=failed_artifacts+?5 WHERE id=?6",
             normalizedJobStatus(status), error, utcNow(), completedDelta, failedDelta, jobId);
}

bool ProjectStore::applyWorkerEvent(const std::string &jobId, const JsonObj &event, std::string *error) {
  SqliteTx tx(m_db, error);
  if (!tx.active()) return false;
  const auto type = jsonStr(event, "type");
  bool ok = true;
  if (type == "job_queued") {
    ok = updateJob(jobId, "queued");
  } else if (type == "job_preparing") {
    ok = updateJob(jobId, "preparing");
  } else if (type == "job_started") {
    ok = updateJob(jobId, "running");
  } else if (type == "job_cancelling") {
    ok = updateJob(jobId, "cancelling");
  } else if (type == "artifact_completed" || type == "artifact_failed") {
    const bool completed = type == "artifact_completed";
    ok = insertArtifact(jobId, jsonObj(event, "artifact")) &&
         updateJob(jobId, "running", {}, completed ? 1 : 0, completed ? 0 : 1);
  } else if (type == "comparison_completed") {
    ok = insertComparison(jsonObj(event, "comparison"));
  } else if (type == "job_succeeded" || type == "job_partial" || type == "job_failed" ||
             type == "job_cancelled" || type == "job_interrupted") {
    ok = updateJob(jobId, type.substr(4), jsonStr(event, "message"));
  }
  if (!ok || !appendEvent(jobId, event)) {
    if (error) *error = m_db.lastError();
    return false;
  }
  return tx.commit(error);
}

JsonObj ProjectStore::job(const std::string &jobId) const {
  auto stmt = m_db.prepare(kJobs + "WHERE id=?");
  if (!stmt.bindText(1, jobId) || stmt.step() != Step::Row) return {};
  auto out = queryJob(stmt);
  out["artifacts"] = artifacts(jobId);
  return out;
}

JsonArr ProjectStore::jobs(int limit) const {
  JsonArr out;
  auto stmt = m_db.prepare(kJobs + "ORDER BY created_at DESC LIMIT ?");
  if (!stmt.bindInt(1, std::clamp(limit, 1, 5000))) return {};
  while (stmt.step() == Step::Row) out.emplace_back(queryJob(stmt));
  return out;
}

JsonArr ProjectStore::queuedJobs() const {
  JsonArr out;
  auto stmt = m_db.prepare(kJobs + "WHERE status='queued' ORDER BY created_at ASC, id ASC");
  while (stmt.step() == Step::Row) out.emplace_back(queryJob(stmt));
  return out;
}

bool ProjectStore::appendEvent(const std::string &jobId, const JsonObj &event) {
  const auto *type = jsonFind(event, "type");
  if (!type || type->type() != Json::Type::String) return false;
  return run(m_db, nullptr, "INSERT INTO events(job_id,sequence,type,created_at,event_json) VALUES(?,?,?,?,?)",
             jobId, jsonInt64(event, "sequence"), jsonValStr(*type),
             jsonStr(event, "timestamp", utcNow()), jsonCompact(event));
}

JsonArr ProjectStore::events(const std::string &jobId, std::int64_t afterSequence) const {
  JsonArr out;
  auto stmt = m_db.prepare("SELECT event_json FROM events WHERE job_id=? AND sequence>? ORDER BY sequence ASC");
  if (!bindAll(stmt, nullptr, jobId, afterSequence)) return {};
  while (stmt.step() == Step::Row) out.emplace_back(parseObject(stmt.columnText(0)));
  return out;
}

bool ProjectStore::insertArtifact(const std::string &jobId, const JsonObj &artifactValue) {
  auto artifact = artifactValue;
  const auto id = jsonStr(artifact, "id", newId());
  artifact["id"] = id;
  return run(m_db, nullptr,
             "INSERT OR REPLACE INTO artifacts(id,job_id,target_url,target_id,target_name,target_set_id,"
             "target_set_name,engine,viewport_id,viewport_name,capture_mode,format,relative_path,width,"
             "height,sha256,status,error,created_at,metadata_json) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
             id, jobId, jsonStr(artifact, "url"), jsonStr(artifact, "targetId"),
             jsonStr(artifact, "targetName"), jsonStr(artifact, "targetSetId"),
             jsonStr(artifact, "targetSetName"), jsonStr(artifact, "engine"),
             jsonStr(artifact, "viewportId"), jsonStr(artifact, "viewportName"),
             jsonStr(artifact, "captureMode"), jsonStr(artifact, "format"), jsonStr(artifact, "relativePath"),
             jsonInt(artifact, "width"), jsonInt(artifact, "height"), jsonStr(artifact, "sha256"),
             jsonStr(artifact, "status", "succeeded"), jsonStr(artifact, "error"),
             jsonStr(artifact, "createdAt", utcNow()), jsonCompact(artifact));
}

JsonArr ProjectStore::artifacts(const std::string &jobId) const {
  JsonArr out;
  auto stmt = m_db.prepare(jobId.empty()
      ? "SELECT metadata_json FROM artifacts ORDER BY created_at DESC LIMIT 2000"
      : "SELECT metadata_json FROM artifacts WHERE job_id=? ORDER BY created_at ASC");
  if (!jobId.empty() && !stmt.bindText(1, jobId)) return {};
  while (stmt.step() == Step::Row) out.emplace_back(parseObject(stmt.columnText(0)));
  return out;
}

JsonObj ProjectStore::artifact(const std::string &artifactId) const {
  auto stmt = m_db.prepare("SELECT metadata_json FROM artifacts WHERE id=?");
  if (!stmt.bindText(1, artifactId) || stmt.step() != Step::Row) return {};
  return parseObject(stmt.columnText(0));
}

bool ProjectStore::upsertSchedule(const JsonObj &schedule, std::string *error) {
  return run(m_db, error,
             "INSERT INTO schedules(id,name,enabled,profile_id,target_set_id,urls_json,recurrence_json,"
             "last_run,next_run,last_status,updated_at) VALUES(?,?,?,?,?,?,?,?,?,?,?) "
             "ON CONFLICT(id) DO UPDATE SET name=excluded.name,enabled=excluded.enabled,"
             "profile_id=excluded.profile_id,target_set_id=excluded.target_set_id,urls_json=excluded.urls_json,"
             "recurrence_json=excluded.recurrence_json,last_run=excluded.last_run,next_run=excluded.next_run,"
             "last_status=excluded.last_status,updated_at=excluded.updated_at",
             jsonStr(schedule, "id", newId()), jsonStr(schedule, "name", "Schedule"),
             jsonBool(schedule, "enabled", true) ? 1 : 0, jsonStr(schedule, "profileId", "default"),
             jsonStr(schedule, "targetSetId"), jsonCompact(jsonArr(schedule, "urls")),
             jsonCompact(jsonObj(schedule, "recurrence")), jsonStr(schedule, "lastRun"),
             jsonStr(schedule, "nextRun"), jsonStr(schedule, "lastStatus"), utcNow());
}

bool ProjectStore::removeSchedule(const std::string &scheduleId) {
  return run(m_db, nullptr, "DELETE FROM schedules WHERE id=?", scheduleId);
}

JsonArr ProjectStore::schedules(bool enabledOnly) const {
  JsonArr out;
  std::string sql = "SELECT id,name,enabled,profile_id,target_set_id,urls_json,recurrence_json,"
                    "last_run,next_run,last_status FROM schedules";
  if (enabledOnly) sql += " WHERE enabled=1";
  auto stmt = m_db.prepare(sql + " ORDER BY next_run ASC");
  while (stmt.step() == Step::Row) {
    out.emplace_back(JsonObj{{"id", stmt.columnText(0)}, {"name", stmt.columnText(1)},
                             {"enabled", stmt.columnInt(2) != 0}, {"profileId", stmt.columnText(3)},
                             {"targetSetId", stmt.columnText(4)}, {"urls", arrayColumn(stmt, 5)},
                             {"recurrence", parseObject(stmt.columnText(6))}, {"lastRun", stmt.columnText(7)},
                             {"nextRun", stmt.columnText(8)}, {"lastStatus", stmt.columnText(9)}});
  }
  return out;
}

bool ProjectStore::updateScheduleRun(const std::string &scheduleId, const std::string &lastRun,
                                     const std::string &nextRun, const std::string &lastStatus) {
  return run(m_db, nullptr,
             "UPDATE schedules SET last_run=?,next_run=?,last_status=?,updated_at=? WHERE id=?",
             lastRun, nextRun, lastStatus, utcNow(), scheduleId);
}

namespace {

const std::string kBaselines =
    "SELECT b.comparison_key,b.artifact_id,b.relative_path,b.updated_at,a.metadata_json "
    "FROM baselines b LEFT JOIN artifacts a ON a.id=b.artifact_id ";

JsonObj baselineRow(const SqliteStmt &stmt) {
  auto artifact = stmt.isNull(4) ? JsonObj{} : objectColumn(stmt, 4);
  const auto relativePath = stmt.columnText(2);
  if (!relativePath.empty()) artifact["relativePath"] = relativePath;
  return {{"comparisonKey", stmt.columnText(0)}, {"artifactId", stmt.columnText(1)},
          {"relativePath", relativePath}, {"updatedAt", stmt.columnText(3)},
          {"artifact", std::move(artifact)}};
}

} // namespace

bool ProjectStore::setBaseline(const std::string &key, const std::string &artifactId,
                               const std::string &relativePath) {
  return run(m_db, nullptr,
             "INSERT INTO baselines(comparison_key,artifact_id,relative_path,updated_at) VALUES(?,?,?,?) "
             "ON CONFLICT(comparison_key) DO UPDATE SET artifact_id=excluded.artifact_id,"
             "relative_path=excluded.relative_path,updated_at=excluded.updated_at",
             key, artifactId, relativePath, utcNow());
}

JsonObj ProjectStore::baseline(const std::string &key) const {
  auto stmt = m_db.prepare(kBaselines + "WHERE b.comparison_key=?");
  if (!stmt.bindText(1, key) || stmt.step() != Step::Row) return {};
  return baselineRow(stmt);
}

JsonArr ProjectStore::baselines() const {
  JsonArr out;
  auto stmt = m_db.prepare(kBaselines + "ORDER BY b.updated_at DESC");
  while (stmt.step() == Step::Row) out.emplace_back(baselineRow(stmt));
  return out;
}

bool ProjectStore::removeBaseline(const std::string &key, std::string *error) {
  return removeRow(m_db, "DELETE FROM baselines WHERE comparison_key=?", key, "Baseline not found", error);
}

bool ProjectStore::insertComparison(const JsonObj &comparison) {
  return run(m_db, nullptr,
             "INSERT OR REPLACE INTO comparisons(id,job_id,comparison_key,baseline_artifact_id,"
             "current_artifact_id,status,mismatch_ratio,diff_relative_path,created_at,target_url,"
             "target_id,target_name,target_set_id,target_set_name,engine,viewport_id,viewport_name,"
             "capture_mode,format,analysis_width,analysis_height,analysis_scale,baseline_relative_path,"
             "metadata_json) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
             jsonStr(comparison, "id", newId()), jsonStr(comparison, "jobId"),
             jsonStr(comparison, "comparisonKey"), nullableText(comparison, "baselineArtifactId"),
             nullableText(comparison, "currentArtifactId"), jsonStr(comparison, "status"),
             jsonDouble(comparison, "mismatchRatio"), jsonStr(comparison, "diffRelativePath"),
             jsonStr(comparison, "createdAt", utcNow()), jsonStr(comparison, "url"),
             jsonStr(comparison, "targetId"), jsonStr(comparison, "targetName"),
             jsonStr(comparison, "targetSetId"), jsonStr(comparison, "targetSetName"),
             jsonStr(comparison, "engine"), jsonStr(comparison, "viewportId"),
             jsonStr(comparison, "viewportName"), jsonStr(comparison, "captureMode"),
             jsonStr(comparison, "format"), jsonInt(comparison, "analysisWidth"),
             jsonInt(comparison, "analysisHeight"), jsonDouble(comparison, "analysisScale", 1.0),
             jsonStr(comparison, "baselineRelativePath"), jsonCompact(comparison));
}

JsonArr ProjectStore::comparisons(const std::string &jobId) const {
  JsonArr out;
  auto stmt = m_db.prepare(kComparisons + (jobId.empty()
      ? "ORDER BY c.created_at DESC,c.id DESC LIMIT 2000"
      : "WHERE c.job_id=? ORDER BY c.created_at ASC,c.id ASC"));
  if (!jobId.empty() && !stmt.bindText(1, jobId)) return {};
  while (stmt.step() == Step::Row) out.emplace_back(queryComparison(stmt));
  return out;
}

JsonObj ProjectStore::comparison(const std::string &id) const {
  auto stmt = m_db.prepare(kComparisons + "WHERE c.id=?");
  if (!stmt.bindText(1, id) || stmt.step() != Step::Row) return {};
  return queryComparison(stmt);
}

namespace {

// Hold the write transaction across both optimistic checks and all resulting writes.
JsonObj saveReview(ProjectStore &store, const SqliteDb &db, const std::string &comparisonId,
                   const std::string &status, const std::string &note, int expectedRevision,
                   const std::string *baselinePath, bool force, std::string *error) {
  SqliteTx tx(db, error);
  if (!tx.active()) return {};
  const auto selected = store.comparison(comparisonId);
  if (selected.empty()) {
    if (error) *error = "Comparison not found";
    return {};
  }
  const auto result = jsonStr(selected, "status");
  if (result == "matched" || (baselinePath && result == "error")) {
    if (error) *error = baselinePath ? "This comparison cannot be accepted as a baseline"
                                     : "Matched comparisons do not need review";
    return {};
  }
  const auto revision = jsonInt64(jsonObj(selected, "review"), "revision");
  if (expectedRevision >= 0 && revision != expectedRevision) {
    if (error) *error = "Review changed since it was loaded";
    return {};
  }

  std::optional<std::string> promoted;
  if (baselinePath) {
    const auto key = jsonStr(selected, "comparisonKey");
    if (!force && jsonStr(store.baseline(key), "artifactId") != jsonStr(selected, "baselineArtifactId")) {
      if (error) *error = "The baseline changed since this comparison was created";
      return {};
    }
    promoted = jsonStr(selected, "currentArtifactId");
    if (!store.setBaseline(key, *promoted, *baselinePath)) {
      if (error) *error = db.lastError();
      return {};
    }
  }

  const auto now = utcNow();
  std::optional<std::string> reviewedAt;
  if (status != "unreviewed") reviewedAt = now;
  if (!run(db, error,
           "INSERT INTO comparison_reviews(comparison_id,status,note,reviewed_at,updated_at,revision,"
           "promoted_artifact_id) VALUES(?,?,?,?,?,1,?) ON CONFLICT(comparison_id) DO UPDATE SET "
           "status=excluded.status,note=excluded.note,reviewed_at=excluded.reviewed_at,"
           "updated_at=excluded.updated_at,revision=comparison_reviews.revision+1,"
           "promoted_artifact_id=COALESCE(excluded.promoted_artifact_id,comparison_reviews.promoted_artifact_id)",
           comparisonId, status, Platform::truncateUtf16Units(note, 4096), reviewedAt, now, promoted))
    return {};
  auto updated = store.comparison(comparisonId);
  if (updated.empty() || !tx.commit(error)) return {};
  return updated;
}

} // namespace

JsonObj ProjectStore::setComparisonReview(const std::string &comparisonId, const std::string &status,
                                          const std::string &note, int expectedRevision,
                                          std::string *error) {
  if (status != "unreviewed" && status != "accepted" && status != "ignored") {
    if (error) *error = "Review status must be unreviewed, accepted, or ignored";
    return {};
  }
  return saveReview(*this, m_db, comparisonId, status, note, expectedRevision, nullptr, false, error);
}

JsonObj ProjectStore::acceptComparison(const std::string &comparisonId, const std::string &baselineRelativePath,
                                       const std::string &note, int expectedRevision, bool force,
                                       std::string *error) {
  return saveReview(*this, m_db, comparisonId, "accepted", note, expectedRevision,
                    &baselineRelativePath, force, error);
}

JsonObj ProjectStore::dashboard() const {
  auto scalar = [this](std::string_view sql) {
    auto stmt = m_db.prepare(sql);
    return stmt.step() == Step::Row ? stmt.columnInt(0) : 0;
  };
  JsonObj out{{"activeJobs", scalar("SELECT COUNT(*) FROM jobs WHERE status IN ('queued','preparing','running','cancelling')")},
                  {"failedRuns", scalar("SELECT COUNT(*) FROM jobs WHERE status IN ('failed','partial','interrupted') AND created_at>=datetime('now','-7 days')")},
                  {"needsReview", scalar("SELECT COUNT(*) FROM comparisons c LEFT JOIN comparison_reviews r ON r.comparison_id=c.id WHERE c.status IN ('changed','dimensions_changed','missing_baseline','error') AND COALESCE(r.status,'unreviewed')='unreviewed'")},
                  {"missingBaselines", scalar("SELECT COUNT(*) FROM comparisons c LEFT JOIN comparison_reviews r ON r.comparison_id=c.id WHERE c.status='missing_baseline' AND COALESCE(r.status,'unreviewed')='unreviewed'")}};
  auto next = m_db.prepare(
      "SELECT id,name,next_run FROM schedules WHERE enabled=1 AND next_run<>'' ORDER BY next_run LIMIT 1");
  if (next.step() == Step::Row) {
    out["nextSchedule"] = JsonObj{{"id", next.columnText(0)}, {"name", next.columnText(1)},
                                  {"nextRun", next.columnText(2)}};
  }
  out["recentJobs"] = jobs(5);
  JsonArr recentReviews;
  for (const auto &value : comparisons()) {
    const auto comparisonValue = jsonValObj(value);
    if (jsonStr(comparisonValue, "status") != "matched" &&
        jsonStr(jsonObj(comparisonValue, "review"), "status", "unreviewed") == "unreviewed") {
      recentReviews.push_back(value);
      if (recentReviews.size() == 5) break;
    }
  }
  out["recentReviews"] = std::move(recentReviews);
  out["targetSets"] = targetSets();
  return out;
}

JsonObj ProjectStore::parseObject(const std::string &text) {
  return jsonParseObj(text).value_or(JsonObj{});
}

} // namespace CyberSnapper
