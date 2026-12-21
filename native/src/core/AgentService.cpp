#include "core/AgentService.h"

#include "core/ContentRulesets.h"
#include "core/Models.h"
#include "core/Paths.h"
#include "core/PlatformUtil.h"
#include "core/ProjectStore.h"
#include "core/TimeUtil.h"

#include <nuski/core/crypto.h>
#include <nuski/core/fs.h>
#include <nuski/core/url.h>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unordered_set>
#include <utility>

namespace CyberSnapper {
namespace {

namespace fs = std::filesystem;

std::filesystem::path utf8Path(std::string_view text) {
  return std::u8string(text.begin(), text.end());
}

bool oneOf(std::string_view value, std::initializer_list<std::string_view> options) {
  return std::find(options.begin(), options.end(), value) != options.end();
}

bool hasObject(const JsonObj &object, std::string_view key) {
  const auto *value = jsonFind(object, key);
  return value && value->type() == Json::Type::Object;
}

std::vector<std::string> strings(const JsonArr &values) {
  std::vector<std::string> result;
  for (const auto &item : values) {
    auto text = Platform::truncateUtf16Units(Platform::trim(jsonValStr(item)), 4096);
    if (!text.empty()) result.push_back(std::move(text));
    if (result.size() >= 1000) break;
  }
  return result;
}

std::string normalizeCaptureUrl(const std::string &input) {
  auto value = Platform::trim(input);
  if (value.empty() || value.find("://") != std::string::npos) return value;
  return "https://" + value;
}

std::optional<nuski::core::Url> captureUrl(const std::string &text) {
  // Convert an IRI to a URI without escaping delimiters or existing percent escapes.
  constexpr char kHex[] = "0123456789ABCDEF";
  std::string encoded;
  encoded.reserve(text.size());
  for (unsigned char byte : text) {
    if (byte < 0x80) {
      encoded += static_cast<char>(byte);
    } else {
      encoded += '%';
      encoded += kHex[byte >> 4];
      encoded += kHex[byte & 15];
    }
  }
  auto url = nuski::core::Url::parse(encoded);
  if (!url || url->host.empty() || url->userinfo) return {};
  url->scheme = Platform::toLowerAscii(url->scheme);
  url->host = Platform::toLowerAscii(url->host);
  if (url->scheme != "http" && url->scheme != "https") return {};
  if (url->port && url->port->empty()) url->port.reset();
  if (url->port) {
    unsigned port = 0;
    const auto &digits = *url->port;
    const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), port);
    if (result.ec != std::errc{} || result.ptr != digits.data() + digits.size() || port > 65535) return {};
  }
  return url;
}

std::string decodeCursor(std::string_view text) {
  constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string result;
  unsigned buffer = 0;
  int bits = 0;
  for (char c : text) {
    if (c == '=') break;
    auto digit = alphabet.find(c);
    if (digit == std::string_view::npos) return {};
    buffer = (buffer << 6) | static_cast<unsigned>(digit);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      result.push_back(static_cast<char>((buffer >> bits) & 255));
    }
  }
  return result;
}

std::string comparisonKey(const JsonObj &artifact) {
  return jsonStr(artifact, "url") + "|" + jsonStr(artifact, "engine") + "|" +
         jsonStr(artifact, "viewportId") + "|" + jsonStr(artifact, "captureMode") + "|" +
         jsonStr(artifact, "format") + (jsonStr(artifact, "colorScheme") == "dark" ? "|dark" : std::string{});
}

std::string comparisonKey(const std::string &url, const std::string &engine, const Viewport &viewport,
                          const CaptureProfile &profile, const std::string &format,
                          const std::string &colorScheme) {
  return url + "|" + engine + "|" + viewport.id + "|" + profile.captureMode + "|" + format +
         (colorScheme == "dark" ? "|dark" : std::string{});
}

std::string absoluteRoot(const std::string &path) {
  if (path.empty() || path.find('\0') != std::string::npos) return {};
  std::error_code ec;
  auto absolute = fs::absolute(utf8Path(path), ec).lexically_normal();
  if (ec) return {};
  if (!absolute.has_filename() && absolute != absolute.root_path()) absolute = absolute.parent_path();
  return Platform::toGenericUtf8(absolute);
}

std::string resolveProjectPath(const std::string &root, const std::string &relative) {
  if (relative.empty() || relative.find('\0') != std::string::npos) return {};
  const auto path = utf8Path(relative);
  if (path.has_root_path() || std::find(path.begin(), path.end(), "..") != path.end()) return {};
  const auto base = utf8Path(root);
  const auto candidate = base / path;
  std::error_code ec;
  const auto resolved = fs::weakly_canonical(candidate, ec);
  if (ec || !Platform::isPathInsideRoot(base, candidate)) return {};
  const auto canonicalRoot = fs::canonical(base, ec);
  if (ec || resolved == canonicalRoot || fs::is_directory(resolved, ec)) return {};
  return Platform::toGenericUtf8(candidate);
}

// A failed review must only remove a snapshot staged by this operation.
struct StagedBaseline {
  std::string relative;
  fs::path created;

  void rollback() const {
    std::error_code ec;
    if (!created.empty()) fs::remove(created, ec);
  }
};

bool stageBaseline(const std::string &root, const JsonObj &artifact, const std::string &key,
                   const std::string &extension, StagedBaseline &snapshot, std::string &error) {
  const auto source = resolveProjectPath(root, jsonStr(artifact, "relativePath"));
  const auto id = Platform::truncateUtf16Units(jsonStr(artifact, "id"), 12);
  std::error_code ec;
  if (source.empty() || !fs::is_regular_file(utf8Path(source), ec) || id.empty() ||
      id.find_first_of("/\\:") != std::string::npos) {
    error = "The source artifact is missing or outside the project";
    return false;
  }
  snapshot.relative = "baselines/" + nuski::core::sha256(key).substr(0, 24) + "-" + id + "." + extension;
  const auto destination = resolveProjectPath(root, snapshot.relative);
  if (destination.empty()) {
    error = "Baseline path escapes the project";
    return false;
  }
  const auto path = utf8Path(destination);
  const auto status = fs::symlink_status(path, ec);
  if (fs::is_regular_file(status)) return true;
  if (status.type() != fs::file_type::not_found) {
    error = "Invalid baseline destination";
    return false;
  }
  std::ifstream input(utf8Path(source), std::ios::binary);
  nuski::core::AtomicFile output(path);
  if (!input || !output.isOpen()) {
    error = "Could not copy the baseline artifact";
    return false;
  }
  char buffer[65536];
  while (input.read(buffer, sizeof buffer) || input.gcount()) {
    if (!output.append({buffer, static_cast<std::size_t>(input.gcount())}, &error)) return false;
  }
  if (input.bad() || !input.eof()) {
    error = "Could not read the baseline artifact";
    return false;
  }
  if (!output.commit(false, &error)) return false;
  snapshot.created = path;
  return true;
}

} // namespace

AgentService::AgentService(nuski::EventLoop &loop)
    : m_loop(loop), m_callGate(loop, std::this_thread::get_id()),
      m_settings(AppSettings::defaultAgentSettingsPath(), true), m_browsers(loop), m_jobs(loop),
      m_scheduler(
          loop, &m_jobs, [this] { return stores(); },
          [this](ProjectStore *store, JobRequest request, std::string *error) {
            return submitJob(store, std::move(request), error);
          }),
      m_subscriptions(loop) {
  m_connections.push_back(m_jobs.eventPublished.connect([this](std::string projectId, JsonObj data) {
    data["projectId"] = std::move(projectId);
    m_rest.publishEvent(data);
    eventPublished.emit("job.event", data);
    const auto type = jsonStr(data, "type");
    if (oneOf(type, {"job_succeeded", "job_partial", "job_failed"})) {
      notificationRequested.emit("CyberSnapper", type.substr(4) + ": " +
                                                     Platform::truncateUtf16Units(jsonStr(data, "jobId"), 8));
    }
  }));
  m_connections.push_back(m_scheduler.scheduleEvent.connect([this](std::string projectId, JsonObj event) {
    event["projectId"] = std::move(projectId);
    eventPublished.emit("schedule.event", std::move(event));
  }));
  m_connections.push_back(m_jobs.queueChanged.connect([this](int queued, int active) {
    eventPublished.emit("queue.changed", {{"queued", queued}, {"active", active}});
  }));
  m_connections.push_back(m_rest.serverError.connect(
      [poster = loop.poster(), weak = nuski::WeakRef(*this)](const std::string &message) {
        poster.post(weak, [message](AgentService &service) {
          service.eventPublished.emit("api.error", {{"message", message}});
        });
      }));
  m_connections.push_back(m_subscriptions.warning.connect([this](const std::string &message) {
    eventPublished.emit("subscriptions.warning", {{"message", message}});
  }));
  m_connections.push_back(m_subscriptions.refreshed.connect(
      [this](const std::string &subscriptionId, bool ok, const std::string &message) {
        eventPublished.emit("subscriptions.changed",
                            {{"subscriptionId", subscriptionId}, {"ok", ok}, {"message", message}});
      }));
  m_connections.push_back(m_browsers.progressPublished.connect(
      [this](JsonObj data) { eventPublished.emit("browser.install.progress", std::move(data)); }));
  m_connections.push_back(m_browsers.finishedPublished.connect(
      [this](JsonObj data) { eventPublished.emit("browser.install.finished", std::move(data)); }));
}

AgentService::~AgentService() {
  detachLifetime();
  shutdown();
}

bool AgentService::start(std::string *error) {
  if (m_started) return true;
  m_callGate.reopen();
  const auto storedActive = m_settings.getString("projects/activeId");
  auto roots = m_settings.getStringList("projects/recentRoots");
  const auto defaultRoot = absoluteRoot(Paths::defaultProjectRoot());
  if (std::ranges::find(roots, defaultRoot) == roots.end()) roots.push_back(defaultRoot);
  std::string firstError;
  std::vector<std::string> validRoots;
  for (const auto &root : roots) {
    if (Platform::trim(root).empty()) continue;
    std::string openError;
    const bool isDefault = absoluteRoot(root) == defaultRoot;
    std::error_code ec;
    const bool hasManifest = fs::exists(utf8Path(root) / "project.cybersnapper.json", ec);
    auto *opened =
        openProject(root, isDefault ? "Quick Captures" : "", isDefault && !ec && !hasManifest, &openError);
    if (opened) {
      if (std::ranges::find(validRoots, opened->root()) == validRoots.end())
        validRoots.push_back(opened->root());
    } else if (firstError.empty()) {
      firstError = openError;
    }
  }
  if (m_projects.empty()) {
    if (error) *error = firstError.empty() ? "Could not open the default project" : firstError;
    return false;
  }
  if (m_projects.contains(storedActive)) m_activeProjectId = storedActive;
  m_settings.setStringList("projects/recentRoots", validRoots);
  m_settings.setString("projects/activeId", m_activeProjectId);
  m_settings.sync();
  m_jobs.setMaximumActiveJobs(m_settings.getInt("jobs/maximumActive", 1));
  recoverQueuedJobs();
  m_scheduler.start();
  // Filter-list refresh runs in the background only; captures always use the
  // snapshot that was current at submission time.
  m_subscriptions.start();
  if (m_settings.getBool("api/enabled")) {
    std::string apiError;
    if (!configureApi(true, nullptr, &apiError)) {
      eventPublished.emit("api.error", {{"message", apiError}});
    }
  }
  m_started = true;
  return true;
}

void AgentService::shutdown() {
  m_callGate.close();
  m_scheduler.stop();
  m_subscriptions.stop();
  m_rest.stop();
  m_browsers.shutdown();
  m_jobs.shutdown();
  m_projects.clear();
  m_projectOrder.clear();
  m_activeProjectId.clear();
  m_started = false;
}

std::vector<ProjectStore *> AgentService::stores() const {
  std::vector<ProjectStore *> result;
  result.reserve(m_projects.size());
  for (const auto &id : m_projectOrder)
    result.push_back(m_projects.at(id).get());
  return result;
}

ProjectStore *AgentService::project(const std::string &projectId) const {
  const std::string wanted = projectId.empty() ? m_activeProjectId : projectId;
  const auto iterator = m_projects.find(wanted);
  return iterator == m_projects.end() ? nullptr : iterator->second.get();
}

ProjectStore *AgentService::projectForJob(const std::string &jobId) const {
  for (ProjectStore *store : stores()) {
    if (!store->job(jobId).empty()) return store;
  }
  return nullptr;
}

ProjectStore *AgentService::projectForArtifact(const std::string &artifactId) const {
  for (ProjectStore *store : stores()) {
    if (!store->artifact(artifactId).empty()) return store;
  }
  return nullptr;
}

ProjectStore *AgentService::openProject(const std::string &root, const std::string &name, bool createProject,
                                        std::string *error) {
  const auto path = absoluteRoot(root);
  if (path.empty()) {
    if (error) *error = "Invalid project folder";
    return nullptr;
  }
  for (auto *existing : stores()) {
    if (existing->root() == path) {
      m_activeProjectId = existing->projectId();
      if (m_started) rememberProject(path);
      return existing;
    }
  }
  auto store = std::make_shared<ProjectStore>();
  if (!(createProject ? store->create(path, name, error) : store->open(path, error))) return nullptr;
  const auto id = store->projectId();
  if (!m_projects.emplace(id, store).second) {
    if (error) *error = "A project with this ID is already open";
    return nullptr;
  }
  m_projectOrder.push_back(id);
  m_activeProjectId = id;
  if (m_started) rememberProject(path);
  return store.get();
}

std::string AgentService::submitJob(ProjectStore *store, JobRequest request, std::string *error,
                                    bool recovering) {
  if (!store || !store->isOpen()) {
    if (error) *error = "A writable project must be open";
    return {};
  }
  if (request.id.empty()) request.id = newId();
  request.projectId = store->projectId();
  request.projectRoot = store->root();
  request.allowLocalhost = store->allowLocalhost();
  request.profile = profileFromJson(toJson(request.profile));
  if (!recovering && request.targets.empty() && !request.targetSetId.empty()) {
    const JsonObj set = store->targetSet(request.targetSetId);
    if (set.empty()) {
      if (error) *error = "Target set not found";
      return {};
    }
    for (const auto &value : jsonArr(set, "targets")) {
      const JsonObj item = jsonValObj(value);
      if (!jsonBool(item, "enabled", true)) continue;
      CaptureTarget target;
      target.id = jsonStr(item, "id");
      target.name = jsonStr(item, "label");
      target.url = jsonStr(item, "url");
      target.targetSetId = jsonStr(set, "id");
      target.targetSetName = jsonStr(set, "name");
      request.targets.push_back(target);
    }
    if (request.targets.empty()) {
      if (error) *error = "Target set has no enabled targets";
      return {};
    }
  }
  if (!request.targets.empty()) {
    request.urls.clear();
    for (const auto &target : request.targets)
      if (target.enabled) request.urls.push_back(target.url);
  }
  request.baselines = {};
  if (request.profile.contentBlocking.enabled && !recovering) {
    // Build the content-addressed rules snapshot before the job is queued so
    // recovered jobs can replay the same rules. Missing lists produce warnings
    // and captures fall back to built-in consent handling.
    std::string rulesetError;
    const RulesetReferenceInfo reference =
        ContentRulesets::buildSnapshot(store, request.profile, &rulesetError);
    if (reference.enabled) {
      request.rulesetDigest = reference.digest;
      request.rulesetRelativePath = reference.relativePath;
      request.rulesetSources = reference.sources;
      request.rulesetWarnings = reference.warnings;
    } else {
      request.rulesetDigest.clear();
      request.rulesetRelativePath.clear();
      request.rulesetSources = {};
      std::vector<std::string> warnings = reference.warnings;
      if (!rulesetError.empty()) warnings.push_back(rulesetError);
      request.rulesetWarnings = warnings;
    }
  }
  if (request.profile.comparisonEnabled) {
    for (const auto &url : request.urls) {
      for (const auto &engine : request.profile.engines) {
        for (const auto &viewport : request.profile.viewports) {
          if (!viewport.enabled) continue;
          for (const auto &format : request.profile.formats) {
            if (format == "pdf") continue;
            const std::vector<std::string> schemes =
                request.profile.colorScheme == "both" ? std::vector<std::string>{"light", "dark"}
                                                      : std::vector<std::string>{request.profile.colorScheme};
            for (const std::string &scheme : schemes) {
              const std::string key = comparisonKey(url, engine, viewport, request.profile, format, scheme);
              const JsonObj baseline = store->baseline(key);
              if (baseline.empty()) continue;
              auto relative = jsonStr(baseline, "relativePath");
              if (relative.empty()) relative = jsonStr(jsonObj(baseline, "artifact"), "relativePath");
              if (resolveProjectPath(store->root(), relative).empty()) {
                if (error) *error = "Baseline path escapes the project";
                return {};
              }
              request.baselines[key] = baseline;
            }
          }
        }
      }
    }
  }
  if (recovering) return m_jobs.recover(store, request, error) ? request.id : std::string{};
  return m_jobs.submit(store, request, error);
}

void AgentService::recoverQueuedJobs() {
  struct Queued {
    std::string createdAt;
    std::string id;
    ProjectStore *store = nullptr;
    JobRequest request;
  };
  std::vector<Queued> queued;
  for (ProjectStore *store : stores()) {
    for (const auto &value : store->queuedJobs()) {
      const JsonObj job = jsonValObj(value);
      JobRequest request = jobRequestFromJson(jsonObj(job, "request"));
      request.id = jsonStr(job, "id", request.id);
      queued.push_back({jsonStr(job, "createdAt"), request.id, store, request});
    }
  }
  std::sort(queued.begin(), queued.end(), [](const Queued &left, const Queued &right) {
    return left.createdAt == right.createdAt ? left.id < right.id : left.createdAt < right.createdAt;
  });
  for (auto &entry : queued) {
    std::string recoveryError;
    if (submitJob(entry.store, std::move(entry.request), &recoveryError, true).empty()) {
      const JsonArr prior = entry.store->events(entry.id);
      const std::int64_t sequence = prior.empty() ? 1 : jsonInt64(jsonValObj(prior.back()), "sequence") + 1;
      entry.store->applyWorkerEvent(entry.id,
                                    {{"type", "job_failed"},
                                     {"jobId", entry.id},
                                     {"sequence", sequence},
                                     {"timestamp", utcNow()},
                                     {"message", "Could not recover queued job: " + recoveryError}});
    }
  }
}

void AgentService::rememberProject(const std::string &root) {
  std::vector<std::string> roots = m_settings.getStringList("projects/recentRoots");
  std::erase(roots, root);
  roots.insert(roots.begin(), root);
  if (roots.size() > 12) roots.resize(12);
  m_settings.setStringList("projects/recentRoots", roots);
  m_settings.setString("projects/activeId", m_activeProjectId);
  m_settings.sync();
}

std::string AgentService::tokenHash(const std::string &token) { return nuski::core::sha256(token); }

std::string AgentService::generateToken() {
  const auto bytes = Platform::secureRandomBytes(32);
  if (bytes.size() != 32) return {};
  return Platform::base64UrlEncode(bytes.data(), bytes.size());
}

bool AgentService::configureApi(bool enabled, std::string *plainToken, std::string *error) {
  if (!enabled) {
    m_callGate.close();
    m_rest.stop();
    m_callGate.reopen();
    m_settings.setBool("api/enabled", false);
    return m_settings.sync(error);
  }
  auto hash = m_settings.getString("api/tokenHash");
  std::string token;
  if (hash.empty()) {
    token = generateToken();
    if (token.empty()) {
      if (error) *error = "Could not generate an API token";
      return false;
    }
    hash = tokenHash(token);
  }
  const auto port = static_cast<std::uint16_t>(std::clamp(m_settings.getInt("api/port", 39071), 1024, 65535));
  if (!m_rest.isRunning() && !m_rest.start(
                                 port, hash,
                                 [this](const std::string &method, const JsonObj &params) {
                                   return invokeThreadSafe(method, params);
                                 },
                                 error))
    return false;
  m_settings.setString("api/tokenHash", hash);
  m_settings.setBool("api/enabled", true);
  m_settings.setInt("api/port", m_rest.port());
  if (!m_settings.sync(error)) {
    m_callGate.close();
    m_rest.stop();
    m_callGate.reopen();
    m_settings.reload();
    return false;
  }
  if (plainToken) *plainToken = token;
  return true;
}

JsonObj AgentService::failure(const std::string &code, const std::string &message, int status) {
  return {{"_error", JsonObj{{"code", code}, {"message", message}, {"status", status}}}};
}

JsonObj AgentService::invokeThreadSafe(const std::string &method, const JsonObj &params) {
  return m_callGate.call([this, method, params] { return handle(method, params); });
}

JsonObj AgentService::handle(const std::string &method, const JsonObj &params) {
  if (method == "agent.ping") {
    return {{"ok", true}, {"version", CYBERSNAPPER_VERSION}, {"protocolVersion", 2}};
  }
  if (method == "agent.status") {
    return {{"version", CYBERSNAPPER_VERSION},
            {"activeProjectId", m_activeProjectId},
            {"queuedJobs", m_jobs.queuedCount()},
            {"activeJobs", m_jobs.activeCount()},
            {"browserOperations", m_browsers.hasPendingOperations()},
            {"queuedBrowserOperations", m_browsers.queuedCount()},
            {"api", JsonObj{{"enabled", m_rest.isRunning()}, {"port", int(m_rest.port())}}}};
  }
  if (method == "agent.stop") {
    if ((m_jobs.hasActiveJobs() || m_browsers.hasPendingOperations()) && !jsonBool(params, "force", false)) {
      return failure("operations_active",
                     "Capture jobs or browser installations are active. Pass force=true to stop the agent.",
                     409);
    }
    m_loop.post(nuski::WeakRef(*this), [](AgentService &service) { service.quitRequested.emit(); });
    return {{"stopping", true}};
  }
  if (method == "project.list") {
    JsonArr projects;
    for (ProjectStore *store : stores()) {
      projects.push_back(JsonObj{{"id", store->projectId()},
                                 {"name", store->projectName()},
                                 {"root", store->root()},
                                 {"allowLocalhost", store->allowLocalhost()},
                                 {"active", store->projectId() == m_activeProjectId}});
    }
    return {{"projects", projects}, {"activeProjectId", m_activeProjectId}};
  }
  if (method == "project.open" || method == "project.create") {
    const std::string root = Platform::trim(jsonStr(params, "root"));
    if (root.empty()) return failure("invalid_project", "A project folder is required");
    std::string error;
    const bool createProject = method == "project.create";
    ProjectStore *store = openProject(root, jsonStr(params, "name"), createProject, &error);
    if (!store) return failure("project_open_failed", error, 409);
    eventPublished.emit("project.changed", {{"projectId", store->projectId()}});
    return {{"project",
             JsonObj{{"id", store->projectId()}, {"name", store->projectName()}, {"root", store->root()}}}};
  }
  if (method == "project.setActive") {
    ProjectStore *store = project(jsonStr(params, "projectId"));
    if (!store) return failure("not_found", "Project not found", 404);
    m_activeProjectId = store->projectId();
    m_settings.setString("projects/activeId", m_activeProjectId);
    m_settings.sync();
    eventPublished.emit("project.changed", {{"projectId", m_activeProjectId}});
    return {{"activeProjectId", m_activeProjectId}};
  }
  if (method == "project.settings.get" || method == "project.settings.set") {
    ProjectStore *settingsStore = project(jsonStr(params, "projectId"));
    if (!settingsStore) return failure("not_found", "Project not found", 404);
    if (method == "project.settings.set") {
      std::string error;
      if (!settingsStore->setAllowLocalhost(jsonBool(params, "allowLocalhost", false), &error)) {
        return failure("project_settings_failed", error);
      }
      eventPublished.emit("project.settings.changed", {{"projectId", settingsStore->projectId()}});
    }
    return {{"projectId", settingsStore->projectId()}, {"allowLocalhost", settingsStore->allowLocalhost()}};
  }

  ProjectStore *store = project(jsonStr(params, "projectId"));
  if (method.starts_with("profile.") || method.starts_with("targetSet.") ||
      method.starts_with("contentRuleset.") || method == "dashboard.get" || method == "job.submit" ||
      method == "job.list" || method.starts_with("schedule.")) {
    if (!store) return failure("not_found", "Project not found", 404);
  }
  if (method == "contentBlocking.catalog") {
    JsonArr subscriptions;
    for (const auto &info : subscriptionCatalog()) {
      const JsonObj cache = subscriptionCacheMeta(info.id);
      subscriptions.push_back(JsonObj{{"id", info.id},
                                      {"name", info.name},
                                      {"sourceUrl", info.sourceUrl},
                                      {"license", info.license},
                                      {"defaultEnabled", info.defaultEnabled},
                                      {"downloaded", jsonBool(cache, "downloaded")},
                                      {"cachedBytes", jsonInt64(cache, "cachedBytes")},
                                      {"ruleCount", jsonInt64(cache, "ruleCount")},
                                      {"fetchedAt", jsonStr(cache, "fetchedAt")},
                                      {"expiresAt", jsonStr(cache, "expiresAt")}});
    }
    return {{"subscriptions", subscriptions}};
  }
  if (method == "contentBlocking.status") {
    JsonArr subscriptions;
    for (const auto &info : subscriptionCatalog()) {
      const JsonObj cache = subscriptionCacheMeta(info.id);
      subscriptions.push_back(JsonObj{{"id", info.id},
                                      {"name", info.name},
                                      {"sourceUrl", info.sourceUrl},
                                      {"license", info.license},
                                      {"downloaded", jsonBool(cache, "downloaded")},
                                      {"digest", jsonStr(cache, "digest")},
                                      {"ruleCount", jsonInt64(cache, "ruleCount")},
                                      {"fetchedAt", jsonStr(cache, "fetchedAt")},
                                      {"expiresAt", jsonStr(cache, "expiresAt")}});
    }
    return {{"subscriptions", subscriptions}, {"refreshing", m_subscriptions.busy()}};
  }
  if (method == "contentBlocking.refresh") {
    const std::string subscriptionId = jsonStr(params, "subscriptionId");
    if (!subscriptionId.empty()) {
      bool known = false;
      for (const auto &info : subscriptionCatalog())
        known = known || info.id == subscriptionId;
      if (!known) return failure("not_found", "Subscription not found", 404);
    }
    m_subscriptions.refreshNow(subscriptionId);
    return {{"refreshing", true}};
  }
  if (method == "contentRuleset.list") return {{"contentRulesets", store->contentRulesets()}};
  if (method == "contentRuleset.save") {
    std::string error;
    const JsonObj saved = store->saveContentRuleset(jsonObj(params, "ruleset"), &error);
    if (saved.empty()) return failure("ruleset_rejected", error);
    eventPublished.emit("project.contentRulesets.changed", {{"projectId", store->projectId()}});
    return {{"ruleset", saved}};
  }
  if (method == "contentRuleset.remove") {
    std::string error;
    const std::string rulesetId = jsonStr(params, "id");
    if (!store->removeContentRuleset(rulesetId, &error)) {
      return failure("ruleset_remove_failed", error, 409);
    }
    eventPublished.emit("project.contentRulesets.changed", {{"projectId", store->projectId()}});
    return {{"removed", true}};
  }
  if (method == "profile.list") return {{"profiles", store->profiles()}};
  if (method == "profile.get") {
    const CaptureProfile profile = store->profile(jsonStr(params, "profileId", "default"));
    if (profile.id.empty()) return failure("not_found", "Profile not found", 404);
    return {{"profile", toJson(profile)}};
  }
  if (method == "profile.save") {
    CaptureProfile profile = profileFromJson(jsonObj(params, "profile"));
    if (profile.id.empty()) profile.id = newId();
    if (Platform::trim(profile.name).empty()) return failure("invalid_profile", "Profile name is required");
    bool enabledViewport = false;
    for (const auto &viewport : profile.viewports)
      enabledViewport = enabledViewport || viewport.enabled;
    if (!enabledViewport || profile.engines.empty() || profile.formats.empty()) {
      return failure("invalid_profile", "A profile needs an enabled viewport, browser, and format");
    }
    for (const std::string &engine : profile.engines)
      if (!oneOf(engine, {"chromium", "firefox", "webkit"})) {
        return failure("invalid_profile", "Unsupported browser engine: " + engine);
      }
    for (const std::string &format : profile.formats)
      if (!oneOf(format, {"png", "webp", "avif", "pdf"})) {
        return failure("invalid_profile", "Unsupported output format: " + format);
      }
    if (profile.captureMode == "element" && profile.elementSelector.empty()) {
      return failure("invalid_profile", "Element capture needs a CSS selector");
    }
    if (std::ranges::find(profile.formats, "pdf") != profile.formats.end() &&
        std::ranges::find(profile.engines, "chromium") == profile.engines.end()) {
      return failure("invalid_profile", "PDF output requires Chromium");
    }
    std::string error;
    if (!store->saveProfile(profile, &error)) return failure("profile_save_failed", error);
    return {{"profile", toJson(profile)}};
  }
  if (method == "profile.remove") {
    const std::string profileId = jsonStr(params, "profileId");
    for (const auto &value : store->schedules()) {
      if (jsonStr(jsonValObj(value), "profileId") == profileId) {
        return failure("profile_in_use", "This profile is used by a schedule", 409);
      }
    }
    std::string error;
    if (!store->removeProfile(profileId, &error)) return failure("profile_remove_failed", error, 409);
    return {{"removed", true}};
  }
  if (method == "dashboard.get") return {{"dashboard", store->dashboard()}};
  if (method == "targetSet.list") return {{"targetSets", store->targetSets()}};
  if (method == "targetSet.get") {
    const JsonObj targetSet = store->targetSet(jsonStr(params, "targetSetId"));
    if (targetSet.empty()) return failure("not_found", "Target set not found", 404);
    return {{"targetSet", targetSet}};
  }
  if (method == "targetSet.save") {
    JsonObj targetSet = jsonObj(params, "targetSet");
    const std::string name = Platform::trim(jsonStr(targetSet, "name"));
    if (name.empty()) return failure("invalid_target_set", "A target set name is required");
    const auto targets = jsonArr(targetSet, "targets");
    if (targets.size() > 1000) {
      return failure("invalid_target_set", "A target set may contain at most 1,000 targets");
    }
    std::unordered_set<std::string> seen;
    JsonArr normalized;
    for (const auto &value : targets) {
      JsonObj target = jsonValObj(value);
      auto parsed = captureUrl(normalizeCaptureUrl(jsonStr(target, "url")));
      if (!parsed) {
        return failure("invalid_target", "Targets require valid HTTP or HTTPS URLs without credentials");
      }
      parsed->fragment.reset();
      const auto canonical = nuski::core::Url{}.resolve(*parsed).toString();
      if (seen.contains(canonical))
        return failure("duplicate_target", "A target set cannot contain duplicate URLs");
      seen.insert(canonical);
      if (jsonStr(target, "id").empty()) target["id"] = newId();
      target["url"] = canonical;
      target["enabled"] = jsonBool(target, "enabled", true);
      normalized.push_back(target);
    }
    if (jsonStr(targetSet, "id").empty()) targetSet["id"] = newId();
    targetSet["name"] = Platform::truncateUtf16Units(name, 256);
    targetSet["targets"] = normalized;
    std::string error;
    const JsonObj saved = store->saveTargetSet(targetSet, &error);
    if (saved.empty()) return failure("target_set_save_failed", error, 409);
    eventPublished.emit("targetSet.changed",
                        {{"projectId", store->projectId()}, {"targetSetId", jsonStr(saved, "id")}});
    return {{"targetSet", saved}};
  }
  if (method == "targetSet.remove") {
    std::string error;
    const std::string id = jsonStr(params, "targetSetId");
    std::vector<std::string> dependencies;
    for (const auto &value : store->schedules()) {
      const auto schedule = jsonValObj(value);
      if (!id.empty() && jsonStr(schedule, "targetSetId") == id)
        dependencies.push_back(jsonStr(schedule, "name"));
    }
    if (!dependencies.empty()) {
      std::ranges::sort(dependencies);
      return failure("target_set_remove_failed",
                     "Target set is used by: " + Platform::join(dependencies, ", "), 409);
    }
    if (!store->removeTargetSet(id, &error)) return failure("target_set_remove_failed", error, 409);
    eventPublished.emit("targetSet.changed", {{"projectId", store->projectId()}, {"targetSetId", id}});
    return {{"removed", true}};
  }
  if (method == "job.submit") {
    JobRequest request;
    request.id = newId();
    request.source = jsonStr(params, "source", "api");
    request.profileId = jsonStr(params, "profileId", "default");
    request.urls = strings(jsonArr(params, "urls"));
    request.targetSetId = jsonStr(params, "targetSetId");
    request.profile = hasObject(params, "profile") ? profileFromJson(jsonObj(params, "profile"))
                                                   : store->profile(request.profileId);
    std::string error;
    const std::string jobId = submitJob(store, std::move(request), &error);
    if (jobId.empty()) return failure("job_rejected", error);
    return {{"jobId", jobId}, {"status", "queued"}, {"projectId", store->projectId()}};
  }
  if (method == "job.list") return {{"jobs", store->jobs(jsonInt(params, "limit", 200))}};
  if (method == "job.get" || method == "job.events" || method == "job.cancel" || method == "job.retry") {
    const std::string jobId = jsonStr(params, "jobId");
    store = projectForJob(jobId);
    if (!store) return failure("not_found", "Job not found", 404);
    if (method == "job.get") return {{"job", store->job(jobId)}, {"comparisons", store->comparisons(jobId)}};
    if (method == "job.events") {
      return {{"events", store->events(jobId, jsonInt64(params, "afterSequence"))}};
    }
    std::string error;
    if (method == "job.cancel") {
      if (!m_jobs.cancel(jobId, &error)) return failure("cancel_failed", error, 409);
      return {{"jobId", jobId}, {"status", "cancelling"}};
    }
    JobRequest retry = jobRequestFromJson(jsonObj(store->job(jobId), "request"));
    retry.id = newId();
    retry.source = "retry";
    const std::string retryId = submitJob(store, std::move(retry), &error);
    if (retryId.empty()) return failure("retry_failed", error);
    return {{"jobId", retryId}, {"status", "queued"}};
  }
  if (method == "artifact.list") {
    const std::string jobId = jsonStr(params, "jobId");
    store = jobId.empty() ? store : projectForJob(jobId);
    if (!store) return failure("not_found", "Project or job not found", 404);
    return {{"artifacts", store->artifacts(jobId)}};
  }
  if (method == "artifact.resolve") {
    const std::string artifactId = jsonStr(params, "artifactId");
    store = projectForArtifact(artifactId);
    if (!store) return failure("not_found", "Artifact not found", 404);
    const JsonObj artifact = store->artifact(artifactId);
    const auto absolute = resolveProjectPath(store->root(), jsonStr(artifact, "relativePath"));
    if (absolute.empty()) {
      return failure("invalid_artifact", "Artifact path escapes the project", 400);
    }
    return {{"artifact", artifact}, {"absolutePath", absolute}};
  }
  if (method == "baseline.set") {
    const std::string artifactId = jsonStr(params, "artifactId");
    store = projectForArtifact(artifactId);
    if (!store) return failure("not_found", "Artifact not found", 404);
    const JsonObj artifact = store->artifact(artifactId);
    if (jsonStr(artifact, "status") != "succeeded") {
      return failure("invalid_baseline", "Only successfully created artifacts can be used as baselines", 409);
    }
    if (Platform::toLowerAscii(jsonStr(artifact, "format")) == "pdf") {
      return failure("invalid_baseline", "PDF artifacts cannot be used as visual comparison baselines", 409);
    }
    if (jsonStr(artifact, "variant", "original") != "original") {
      return failure("invalid_baseline",
                     "Portfolio-styled files cannot be used as visual comparison baselines", 409);
    }
    const std::string key = jsonStr(params, "comparisonKey", comparisonKey(artifact));
    const auto extension = Platform::toLowerAscii(jsonStr(artifact, "format", "png"));
    if (!oneOf(extension, {"png", "webp", "avif"})) {
      return failure("invalid_baseline", "Unsupported visual comparison baseline format", 409);
    }
    StagedBaseline snapshot;
    std::string error;
    if (!stageBaseline(store->root(), artifact, key, extension, snapshot, error))
      return failure("baseline_failed", error);
    if (!store->setBaseline(key, artifactId, snapshot.relative)) {
      snapshot.rollback();
      return failure("baseline_failed", "Could not save baseline");
    }
    return {{"baseline", store->baseline(key)}};
  }
  if (method == "baseline.get") {
    if (!store) return failure("not_found", "Project not found", 404);
    return {{"baseline", store->baseline(jsonStr(params, "comparisonKey"))}};
  }
  if (method == "baseline.list") {
    if (!store) return failure("not_found", "Project not found", 404);
    return {{"baselines", store->baselines()}};
  }
  if (method == "baseline.remove") {
    if (!store) return failure("not_found", "Project not found", 404);
    const std::string key = jsonStr(params, "comparisonKey");
    std::string error;
    if (!store->removeBaseline(key, &error)) return failure("baseline_remove_failed", error, 409);
    // Baseline files are immutable capture snapshots. Removing the active pointer must
    // not invalidate historical comparisons that still reference the same file.
    return {{"removed", true}};
  }
  if (method == "comparison.list") {
    const std::string jobId = jsonStr(params, "jobId");
    if (!jobId.empty()) store = projectForJob(jobId);
    if (!store) return failure("not_found", "Project or job not found", 404);
    const JsonArr stored = store->comparisons(jobId);
    if (!jobId.empty() && params.size() <= 1) return {{"comparisons", stored}};
    const std::size_t limit = std::clamp(jsonInt(params, "limit", 100), 1, 500);
    std::string cursorDate;
    std::string cursorId;
    const auto cursorBytes = decodeCursor(jsonStr(params, "cursor"));
    const auto separator = cursorBytes.find('|');
    if (separator != std::string::npos) {
      cursorDate = cursorBytes.substr(0, separator);
      cursorId = cursorBytes.substr(separator + 1);
    }
    JsonArr filtered;
    for (const auto &value : stored) {
      const JsonObj comparison = jsonValObj(value);
      const std::string createdAt = jsonStr(comparison, "createdAt");
      const std::string id = jsonStr(comparison, "id");
      if (!cursorDate.empty() && (createdAt > cursorDate || (createdAt == cursorDate && id >= cursorId)))
        continue;
      if (!jsonStr(params, "status").empty() && jsonStr(comparison, "status") != jsonStr(params, "status"))
        continue;
      const std::string review = jsonIsNull(comparison, "review")
                                     ? std::string{}
                                     : jsonStr(jsonObj(comparison, "review"), "status", "unreviewed");
      if (!jsonStr(params, "reviewStatus").empty() && review != jsonStr(params, "reviewStatus")) continue;
      if (!jsonStr(params, "targetSetId").empty() &&
          jsonStr(comparison, "targetSetId") != jsonStr(params, "targetSetId"))
        continue;
      if (!jsonStr(params, "engine").empty() && jsonStr(comparison, "engine") != jsonStr(params, "engine"))
        continue;
      if (!jsonStr(params, "viewportId").empty() &&
          jsonStr(comparison, "viewportId") != jsonStr(params, "viewportId"))
        continue;
      const std::string search = jsonStr(params, "search");
      if (!search.empty()) {
        const std::string haystack = jsonStr(comparison, "targetName") + " " + jsonStr(comparison, "url") +
                                     " " + jsonStr(comparison, "targetSetName");
        if (!Platform::containsInsensitive(haystack, search)) continue;
      }
      filtered.push_back(comparison);
      if (filtered.size() > limit) break;
    }
    std::string nextCursor;
    if (filtered.size() > limit) {
      filtered.pop_back();
      const JsonObj last = jsonValObj(filtered.back());
      const auto bytes = jsonStr(last, "createdAt") + "|" + jsonStr(last, "id");
      nextCursor =
          Platform::base64UrlEncode(reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size());
    }
    return {{"comparisons", filtered}, {"nextCursor", nextCursor}};
  }
  if (method == "comparison.resolve") {
    if (!store) return failure("not_found", "Project not found", 404);
    const JsonObj comparison = store->comparison(jsonStr(params, "comparisonId"));
    if (comparison.empty()) return failure("not_found", "Comparison not found", 404);
    const JsonObj current = store->artifact(jsonStr(comparison, "currentArtifactId"));
    const std::string baselineArtifactId = jsonStr(comparison, "baselineArtifactId");
    const JsonObj baselineArtifact = store->artifact(baselineArtifactId);
    const JsonObj currentBaseline = store->baseline(jsonStr(comparison, "comparisonKey"));
    const auto resolveInside = [store](const std::string &relative) {
      return resolveProjectPath(store->root(), relative);
    };
    const std::string currentPath = resolveInside(jsonStr(current, "relativePath"));
    std::string baselinePath = resolveInside(jsonStr(comparison, "baselineRelativePath"));
    if (baselinePath.empty()) baselinePath = resolveInside(jsonStr(baselineArtifact, "relativePath"));
    if (baselinePath.empty() && jsonStr(currentBaseline, "artifactId") == baselineArtifactId) {
      baselinePath = resolveInside(jsonStr(currentBaseline, "relativePath"));
    }
    const std::string diffPath = resolveInside(jsonStr(comparison, "diffRelativePath"));
    if (currentPath.empty()) {
      return failure("invalid_comparison", "A comparison path escapes the project", 400);
    }
    return {{"comparison", comparison},
            {"currentPath", currentPath},
            {"baselinePath", baselinePath},
            {"diffPath", diffPath}};
  }
  if (method == "comparison.review.set" || method == "comparison.review.batch") {
    if (!store) return failure("not_found", "Project not found", 404);
    JsonArr items;
    if (method == "comparison.review.batch")
      items = jsonArr(params, "items");
    else
      items.push_back(params);
    if (items.empty() || items.size() > 500)
      return failure("invalid_review", "Review one to 500 comparisons at a time");
    JsonArr succeeded;
    JsonArr failed;
    for (const auto &value : items) {
      const JsonObj item = jsonValObj(value);
      const std::string comparisonId = jsonStr(item, "comparisonId");
      const std::string status = jsonStr(item, "status");
      const std::string note = jsonStr(item, "note");
      const int expectedRevision = item.contains("expectedRevision") ? jsonInt(item, "expectedRevision") : -1;
      std::string reviewError;
      JsonObj updated;
      if (status == "accepted") {
        const auto selected = store->comparison(comparisonId);
        const auto artifact = store->artifact(jsonStr(selected, "currentArtifactId"));
        const auto extension = Platform::toLowerAscii(jsonStr(artifact, "format"));
        StagedBaseline snapshot;
        if (selected.empty() || artifact.empty() || !oneOf(extension, {"png", "webp", "avif"}) ||
            jsonStr(artifact, "variant", "original") != "original" ||
            jsonStr(artifact, "status") != "succeeded") {
          reviewError = "The current image is missing or cannot be used as a baseline";
        } else if (stageBaseline(store->root(), artifact, jsonStr(selected, "comparisonKey"), extension,
                                 snapshot, reviewError)) {
          updated = store->acceptComparison(comparisonId, snapshot.relative, note, expectedRevision,
                                            jsonBool(item, "forceBaseline"), &reviewError);
          if (updated.empty()) snapshot.rollback();
        }
      } else {
        updated = store->setComparisonReview(comparisonId, status, note, expectedRevision, &reviewError);
      }
      if (updated.empty())
        failed.push_back(JsonObj{{"comparisonId", comparisonId}, {"message", reviewError}});
      else {
        succeeded.push_back(updated);
        eventPublished.emit("comparison.review.changed",
                            {{"projectId", store->projectId()}, {"comparisonId", comparisonId}});
        if (status == "accepted")
          eventPublished.emit("baseline.changed", {{"projectId", store->projectId()},
                                                   {"comparisonKey", jsonStr(updated, "comparisonKey")}});
      }
    }
    return {{"comparisons", succeeded}, {"failures", failed}};
  }
  if (method == "schedule.list") return {{"schedules", store->schedules()}};
  if (method == "schedule.upsert") {
    JsonObj schedule = hasObject(params, "schedule") ? jsonObj(params, "schedule") : params;
    schedule["id"] = jsonStr(schedule, "id", newId());
    const std::string targetSetId = jsonStr(schedule, "targetSetId");
    const std::vector<std::string> urls = strings(jsonArr(schedule, "urls"));
    if (urls.empty() && targetSetId.empty())
      return failure("invalid_schedule", "A schedule needs URLs or a target set");
    if (!targetSetId.empty()) {
      const JsonObj targetSet = store->targetSet(targetSetId);
      bool enabled = false;
      for (const auto &value : jsonArr(targetSet, "targets"))
        enabled = enabled || jsonBool(jsonValObj(value), "enabled", true);
      if (targetSet.empty() || !enabled)
        return failure("invalid_schedule", "The selected target set has no enabled targets", 409);
    }
    std::vector<std::string> normalizedUrls;
    for (const std::string &urlText : urls) {
      const std::string normalized = normalizeCaptureUrl(urlText);
      if (!captureUrl(normalized)) {
        return failure("invalid_schedule", "Schedules require valid HTTP or HTTPS URLs without credentials");
      }
      normalizedUrls.push_back(normalized);
    }
    schedule["urls"] = stringListToJson(normalizedUrls);
    schedule["targetSetId"] = targetSetId;
    const std::string profileId = jsonStr(schedule, "profileId", "default");
    if (store->profile(profileId).id.empty())
      return failure("invalid_schedule", "The selected profile no longer exists", 409);
    schedule["profileId"] = profileId;
    std::string recurrenceError;
    const auto next = Scheduler::nextOccurrence(jsonObj(schedule, "recurrence"),
                                                std::chrono::system_clock::now() - std::chrono::seconds(1),
                                                &recurrenceError);
    if (!next && jsonBool(schedule, "enabled", true)) {
      return failure("invalid_recurrence", recurrenceError);
    }
    schedule["nextRun"] = next ? formatIsoUtc(*next, true) : std::string{};
    std::string error;
    if (!store->upsertSchedule(schedule, &error)) return failure("schedule_save_failed", error);
    eventPublished.emit("schedule.changed",
                        {{"projectId", store->projectId()}, {"scheduleId", jsonStr(schedule, "id")}});
    return {{"schedule", schedule}};
  }
  if (method == "schedule.remove") {
    if (!store->removeSchedule(jsonStr(params, "scheduleId"))) {
      return failure("schedule_remove_failed", "Could not remove schedule");
    }
    return {{"removed", true}};
  }
  if (method == "schedule.runNow") {
    const std::string id = jsonStr(params, "scheduleId");
    JsonObj selected;
    for (const auto &value : store->schedules())
      if (jsonStr(jsonValObj(value), "id") == id) selected = jsonValObj(value);
    if (selected.empty()) return failure("not_found", "Schedule not found", 404);
    return handle("job.submit", {{"projectId", store->projectId()},
                                 {"profileId", jsonStr(selected, "profileId")},
                                 {"urls", jsonArr(selected, "urls")},
                                 {"targetSetId", jsonStr(selected, "targetSetId")},
                                 {"source", "schedule-manual:" + id}});
  }
  if (method == "api.status") {
    return {{"enabled", m_rest.isRunning()},
            {"port", int(m_rest.port())},
            {"hasToken", !m_settings.getString("api/tokenHash").empty()}};
  }
  if (method == "api.setEnabled") {
    std::string token;
    std::string error;
    if (!configureApi(jsonBool(params, "enabled"), &token, &error))
      return failure("api_start_failed", error, 409);
    JsonObj result{{"enabled", m_rest.isRunning()}, {"port", int(m_rest.port())}};
    if (!token.empty()) result["token"] = token;
    return result;
  }
  if (method == "api.regenerateToken") {
    const std::string token = generateToken();
    if (token.empty()) return failure("api_start_failed", "Could not generate an API token", 409);
    const bool wasRunning = m_rest.isRunning();
    std::string error;
    m_settings.setString("api/tokenHash", tokenHash(token));
    if (!m_settings.sync(&error)) {
      m_settings.reload();
      return failure("api_start_failed", error, 409);
    }
    m_callGate.close();
    m_rest.stop();
    m_callGate.reopen();
    if (wasRunning && !configureApi(true, nullptr, &error)) return failure("api_start_failed", error, 409);
    return {{"token", token}, {"enabled", m_rest.isRunning()}, {"port", int(m_rest.port())}};
  }
  if (method == "settings.get") {
    return {{"maximumActiveJobs", m_settings.getInt("jobs/maximumActive", 1)},
            {"defaultProjectRoot", Paths::defaultProjectRoot()},
            {"workerEntry", Paths::workerEntry()},
            {"nodeExecutable", Paths::nodeExecutable()}};
  }
  if (method == "settings.set") {
    if (params.contains("maximumActiveJobs")) {
      const int maximum = std::clamp(jsonInt(params, "maximumActiveJobs"), 1, 2);
      m_settings.setInt("jobs/maximumActive", maximum);
      m_settings.sync();
      m_jobs.setMaximumActiveJobs(maximum);
    }
    return handle("settings.get", {});
  }
  if (method == "autostart.get") return {{"enabled", Platform::autostartEnabled()}};
  if (method == "autostart.set") {
    std::string error;
    const bool enabled = jsonBool(params, "enabled", false);
    if (!Platform::setAutostartEnabled(enabled, utf8Path(Paths::agentExecutable()), &error))
      return failure("autostart_failed", error, 409);
    return {{"enabled", Platform::autostartEnabled()}};
  }
  if (method == "browser.status") {
    return m_browsers.status();
  }
  if (method == "browser.install") {
    return m_browsers.install(jsonStr(params, "engine"), jsonBool(params, "force", false));
  }
  if (method == "browser.verify") return m_browsers.verify(jsonStr(params, "engine"));
  if (method == "browser.install.cancel") {
    return m_browsers.cancel(jsonStr(params, "installId"));
  }
  if (method == "browser.install.cancelAll") return m_browsers.cancelAll();
  if (method == "browser.install.get") {
    return m_browsers.task(jsonStr(params, "installId"));
  }
  return failure("method_not_found", "Unknown agent method: " + method, 404);
}

} // namespace CyberSnapper
