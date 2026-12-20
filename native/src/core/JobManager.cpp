#include "core/JobManager.h"

#include "core/Paths.h"
#include "core/PlatformUtil.h"
#include "core/ProjectStore.h"
#include "core/TimeUtil.h"

#include <nuski/core/url.h>

#include <algorithm>
#include <charconv>
#include <utility>

namespace CyberSnapper {

namespace {
constexpr std::size_t kMaximumWorkerLine = 16 * 1024 * 1024;
constexpr std::size_t kMaximumLogBytes = 64 * 1024;

std::filesystem::path utf8Path(const std::string &text) {
  return std::u8string(text.begin(), text.end());
}

std::int64_t lastSequence(ProjectStore *store, const std::string &id) {
  const auto events = store->events(id);
  return events.empty() ? 0 : jsonInt64(jsonValObj(events.back()), "sequence");
}

bool jobIdAvailable(const std::string &id, const auto &active, const auto &queue, std::string *error) {
  if (!active.contains(id) && std::ranges::none_of(queue, [&](const auto &job) {
        return job.request.id == id;
      })) return true;
  if (error) *error = "Job ID is already queued or active";
  return false;
}

bool validPort(const std::optional<std::string> &port) {
  if (!port || port->empty()) return true;
  unsigned value = 0;
  const auto end = port->data() + port->size();
  const auto result = std::from_chars(port->data(), end, value);
  return result.ec == std::errc{} && result.ptr == end && value <= 65535;
}

// Consume one Unicode scalar, rejecting overlong encodings and surrogates.
std::optional<char32_t> nextScalar(std::string_view &text) {
  const auto lead = static_cast<unsigned char>(text.front());
  text.remove_prefix(1);
  if (lead < 0x80) return lead;
  if (lead < 0xc2 || lead > 0xf4) return std::nullopt;
  const unsigned extra = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
  if (text.size() < extra) return std::nullopt;
  char32_t scalar = lead & (0x7f >> (extra + 1));
  for (unsigned char byte : text.substr(0, extra)) {
    if ((byte & 0xc0) != 0x80) return std::nullopt;
    scalar = (scalar << 6) | (byte & 0x3f);
  }
  text.remove_prefix(extra);
  if ((extra == 2 && scalar < 0x800) || (extra == 3 && scalar < 0x10000) ||
      (scalar >= 0xd800 && scalar <= 0xdfff) || scalar > 0x10ffff) return std::nullopt;
  return scalar;
}

bool validHost(std::string_view host) {
  if (host.empty()) return false;
  if (host.starts_with('[')) return true; // IP literal already validated by Url::parse.
  const auto decoded = nuski::core::Url::percentDecode(host);
  if (!decoded) return false;
  std::string_view remaining = *decoded;
  std::size_t labelLength = 0;
  bool hyphen = false;
  while (!remaining.empty()) {
    const auto scalar = nextScalar(remaining);
    if (!scalar) return false;
    const auto c = *scalar;
    // Accept the IDN equivalents of a dot and a single trailing root dot.
    if (c == '.' || c == 0x3002 || c == 0xff0e || c == 0xff61) {
      if (!labelLength || hyphen) return false;
      labelLength = 0;
      continue;
    }
    if (c < 0x80) {
      if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') &&
          !(c >= '0' && c <= '9') && c != '-' && c != '_') return false;
    } else if (c <= 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200b) ||
               (c >= 0x2028 && c <= 0x202f) || c == 0x205f || c == 0x3000 || c == 0xfffd) {
      return false;
    }
    hyphen = c == '-';
    if ((!labelLength && hyphen) || ++labelLength > 63) return false;
  }
  return !hyphen;
}

std::optional<nuski::core::Url> parseIri(std::string_view text) {
  // Escape only non-ASCII bytes for validation. Preserve delimiters, existing
  // escapes and invalid ASCII verbatim so the URI parser can check them.
  std::string encoded;
  encoded.reserve(text.size());
  while (!text.empty()) {
    const auto before = text;
    const auto scalar = nextScalar(text);
    if (!scalar) return std::nullopt;
    if (*scalar < 0x80) encoded += before.front();
    else encoded += nuski::core::Url::percentEncode(before.substr(0, before.size() - text.size()));
  }
  return nuski::core::Url::parse(encoded);
}
} // namespace

JobManager::JobManager(nuski::EventLoop &loop) : m_loop(loop) {}

JobManager::~JobManager() { shutdown(); }

std::string JobManager::validate(const JobRequest &request) {
  if (Platform::truncateUtf16Units(request.id, 128) != request.id) return "Invalid job ID";
  if (request.urls.empty()) return "At least one URL is required";
  if (request.urls.size() > 1000) return "A job may contain at most 1,000 URLs";
  const auto &profile = request.profile;
  if (profile.viewports.empty()) return "At least one viewport is required";
  std::size_t enabledViewports = 0;
  for (const auto &viewport : profile.viewports) {
    if (!viewport.enabled) continue;
    ++enabledViewports;
    if (profile.captureMode == "viewport") {
      const long double pixels = static_cast<long double>(viewport.width) * viewport.height *
                                 viewport.deviceScaleFactor * viewport.deviceScaleFactor;
      if (pixels > 64000000.0L) return "A viewport capture may contain at most 64 million device pixels";
    }
  }
  if (!enabledViewports) return "At least one viewport must be enabled";
  if (profile.engines.empty()) return "At least one browser engine is required";
  if (profile.formats.empty()) return "At least one output format is required";
  if (profile.captureMode == "element" && Platform::trim(profile.elementSelector).empty()) {
    return "Element capture requires a CSS selector";
  }
  for (const auto &engine : profile.engines) {
    if (engine != "chromium" && engine != "firefox" && engine != "webkit")
      return "Unsupported browser engine: " + engine;
  }
  for (const auto &format : profile.formats) {
    if (format != "png" && format != "webp" && format != "avif" && format != "pdf")
      return "Unsupported output format: " + format;
  }
  for (const auto &text : request.urls) {
    const auto url = parseIri(Platform::trim(text));
    const auto scheme = url ? Platform::toLowerAscii(url->scheme) : std::string{};
    if (!url || (scheme != "http" && scheme != "https") || !url->hasAuthority ||
        !validHost(url->host) || !validPort(url->port)) {
      return "Only explicit public HTTP and HTTPS URLs are supported: " + text;
    }
    if (url->userinfo) return "URLs containing embedded credentials are not supported";
  }

  const auto pdf = std::ranges::count(profile.formats, "pdf");
  const auto chromium = std::ranges::count(profile.engines, "chromium");
  if (pdf && !chromium) return "PDF output requires Chromium";
  const auto images = profile.formats.size() - pdf;
  const auto formats = images * profile.engines.size() * (profile.presentation.enabled ? 2 : 1)
                       + pdf * chromium;
  const auto budget = 10000 / request.urls.size() / enabledViewports /
                      (profile.colorScheme == "both" ? 2 : 1);
  if (formats > budget) return "A job may create at most 10,000 artifacts";
  return {};
}

std::string JobManager::submit(ProjectStore *store, JobRequest request, std::string *error) {
  if (m_shuttingDown || !store || !store->isOpen()) {
    if (error) *error = m_shuttingDown ? "Agent is stopping" : "A writable project must be open";
    return {};
  }
  if (request.id.empty()) request.id = newId();
  if (!jobIdAvailable(request.id, m_active, m_queue, error)) return {};
  request.projectId = store->projectId();
  request.projectRoot = store->root();
  request.profile = profileFromJson(toJson(request.profile));
  if (auto message = validate(request); !message.empty()) {
    if (error) *error = message;
    return {};
  }
  if (!store->insertJob(request, error)) return {};
  const auto id = request.id;
  m_queue.push_back({store, std::move(request)});
  const auto events = store->events(id);
  const auto weak = nuski::WeakRef(*this);
  if (!events.empty()) eventPublished.emit(store->projectId(), jsonValObj(events.front()));
  if (!weak.alive()) return id;
  m_loop.post(weak, &JobManager::startNext);
  queueChanged.emit(queuedCount(), activeCount());
  return id;
}

bool JobManager::recover(ProjectStore *store, JobRequest request, std::string *error) {
  if (m_shuttingDown || !store || !store->isOpen() || request.id.empty()) {
    if (error) *error = m_shuttingDown ? "Agent is stopping" : "A persisted job needs an open project and job ID";
    return false;
  }
  if (!jobIdAvailable(request.id, m_active, m_queue, error)) return false;
  request.projectId = store->projectId();
  request.projectRoot = store->root();
  request.profile = profileFromJson(toJson(request.profile));
  if (auto message = validate(request); !message.empty()) {
    if (error) *error = message;
    return false;
  }
  m_queue.push_back({store, std::move(request)});
  m_loop.post(nuski::WeakRef(*this), &JobManager::startNext);
  queueChanged.emit(queuedCount(), activeCount());
  return true;
}

void JobManager::startNext() {
  const auto weak = nuski::WeakRef(*this);
  while (!m_shuttingDown && activeCount() < m_maximumActive && !m_queue.empty()) {
    auto pending = std::move(m_queue.front());
    m_queue.pop_front();
    startJob(pending);
    if (!weak.alive()) return;
  }
  queueChanged.emit(queuedCount(), activeCount());
}

void JobManager::startJob(const PendingJob &pending) {
  const auto worker = Paths::workerEntry();
  if (worker.empty()) {
    failBeforeStart(pending.store, pending.request,
                    "Capture worker is not built. Run: npm run build:worker");
    return;
  }
  const auto id = pending.request.id;
  auto job = std::make_unique<ActiveJob>();
  auto *active = job.get();
  active->store = pending.store;
  active->request = pending.request;
  active->process = std::make_unique<AsyncProcess>(m_loop);
  active->fallbackSequence = lastSequence(active->store, id);
  active->lastEventMs = steadyNowMs();
  if (!m_active.try_emplace(id, std::move(job)).second) {
    failBeforeStart(pending.store, pending.request, "Job ID is already active");
    return;
  }

  const auto weak = nuski::WeakRef(*this);
  auto &process = *active->process;
  auto &connections = active->connections;
  connections.push_back(process.stdoutChunk.connect(weak, [active](JobManager &self, std::string_view bytes) {
    self.consumeStdout(active, bytes);
  }));
  connections.push_back(process.stderrChunk.connect(weak, [active](JobManager &self, std::string_view bytes) {
    self.consumeStderr(active, bytes);
  }));
  connections.push_back(process.finished.connect(weak, [id](JobManager &self, int code, bool crashed) {
    self.finishProcess(id, code, crashed);
  }));

  const auto cache = Paths::browserCacheDir();
  AsyncProcessSpec spec;
  spec.program = utf8Path(Paths::nodeExecutable());
  spec.arguments = {worker, "--stdio"};
  spec.workingDirectory = utf8Path(active->request.projectRoot);
  spec.environmentOverlay = {{"CYBERSNAPPER_PROJECT_ROOT", active->request.projectRoot},
                             {"CYBERSNAPPER_BROWSER_CACHE", cache}, {"PLAYWRIGHT_BROWSERS_PATH", cache}};
  publish(active->store, {{"type", "job_preparing"}, {"jobId", id}, {"status", "preparing"}});
  if (!weak.alive()) return;
  std::string error;
  const bool started = !active->terminalSeen && process.start(spec, &error);
  if (!weak.alive()) return;
  if (!started) {
    if (!active->terminalSeen) {
      failBeforeStart(active->store, active->request, "Could not start capture worker: " + error);
      if (!weak.alive()) return;
    }
    finishProcess(id, -1, true);
    return;
  }
  active->livenessTimer = m_loop.addTimer(30000, false, [weak, id] {
    weak.invoke([&](JobManager &self) { self.checkLiveness(id); });
  });
  const JsonObj command{{"protocolVersion", 2}, {"command", "run"}, {"job", toJson(active->request)}};
  const bool written = process.writeStdin(jsonCompact(command) + '\n');
  if (!weak.alive()) return;
  if (!written) {
    process.kill();
    handleWorkerEvent(active, {{"type", "job_failed"}, {"message", "Could not write capture command"}});
  }
}

void JobManager::consumeStdout(ActiveJob *active, std::string_view chunk) {
  auto &buffer = active->stdoutBuffer;
  const auto weak = nuski::WeakRef(*this);
  while (!chunk.empty() && !active->terminalSeen) {
    const auto newline = chunk.find('\n');
    const auto part = chunk.substr(0, newline);
    if (part.size() > kMaximumWorkerLine - buffer.size()) {
      active->process->kill();
      handleWorkerEvent(active, {{"type", "job_failed"}, {"message", newline == chunk.npos
          ? "Capture worker protocol buffer exceeded 16 MiB"
          : "Capture worker produced an oversized protocol message"}});
      return;
    }
    buffer.append(part);
    if (newline == chunk.npos) return;
    chunk.remove_prefix(newline + 1);
    const auto line = Platform::trim(buffer);
    buffer.clear();
    if (line.empty()) continue;
    std::string error;
    auto event = jsonParseObj(line, &error);
    if (!event) {
      publish(active->store, {{"type", "worker_protocol_error"}, {"jobId", active->request.id},
                              {"message", error}});
    } else if (jsonDouble(*event, "protocolVersion") != 2) {
      active->process->kill();
      handleWorkerEvent(active, {{"type", "job_failed"},
                                 {"message", "Capture worker used an unsupported protocol version"}});
      return;
    } else {
      handleWorkerEvent(active, std::move(*event));
    }
    if (!weak.alive()) return;
  }
}

void JobManager::consumeStderr(ActiveJob *active, std::string_view chunk) {
  auto message = Platform::trim(chunk);
  if (message.size() > kMaximumLogBytes) {
    auto end = kMaximumLogBytes;
    while (end && (message[end] & 0xc0) == 0x80) --end;
    message.resize(end);
    message += "\n[worker log truncated]";
  }
  if (message.empty()) return;
  active->lastEventMs = steadyNowMs();
  publish(active->store, {{"type", "worker_log"}, {"jobId", active->request.id},
                          {"message", message}});
}

void JobManager::handleWorkerEvent(ActiveJob *active, JsonObj event) {
  active->lastEventMs = steadyNowMs();
  if (active->terminalSeen) return;
  const auto type = jsonStr(event, "type");
  if (type == "job_started") active->startedSeen = true;
  if (type == "worker_heartbeat") return;
  event["jobId"] = active->request.id;
  publish(active->store, std::move(event));
}

void JobManager::publish(ProjectStore *store, JsonObj event) {
  const auto id = jsonStr(event, "jobId");
  const auto it = m_active.find(id);
  auto *active = it != m_active.end() && it->second->store == store ? it->second.get() : nullptr;
  event["protocolVersion"] = 2;
  event.try_emplace("timestamp", utcNow());
  // Worker-local counters cannot overwrite preparatory or agent-generated events.
  event["sequence"] = active ? ++active->fallbackSequence : lastSequence(store, id) + 1;
  std::string error;
  if (!store->applyWorkerEvent(id, event, &error)) {
    if (active) {
      active->terminalSeen = true;
      active->process->kill();
    }
    eventPublished.emit(store->projectId(), {{"type", "storage_error"}, {"jobId", id}, {"message", error}});
    return;
  }
  const auto type = jsonStr(event, "type");
  if (active && (type == "job_succeeded" || type == "job_partial" || type == "job_failed" ||
                 type == "job_cancelled" || type == "job_interrupted")) {
    active->terminalSeen = true;
    // A final result ends the activity watchdog. Give the process a fixed
    // exit deadline even if it keeps logging, preserving any faster cancellation.
    if (active->livenessTimer) m_loop.cancelTimer(std::exchange(active->livenessTimer, 0));
    if (active->process->isRunning() && !active->cancelTermTimer && !active->cancelKillTimer) {
      active->livenessTimer = m_loop.addTimer(10000, false, [weak = nuski::WeakRef(*this), id] {
        weak.invoke([&](JobManager &self) { self.checkLiveness(id); });
      });
    }
  }
  eventPublished.emit(store->projectId(), std::move(event));
}

void JobManager::checkLiveness(const std::string &id) {
  const auto it = m_active.find(id);
  if (it == m_active.end()) return;
  auto *active = it->second.get();
  active->livenessTimer = 0;
  if (active->terminalSeen) {
    cancel(id);
    return;
  }
  const auto limit = active->startedSeen ? 45000 : 30000;
  const auto remaining = limit - (steadyNowMs() - active->lastEventMs);
  if (remaining <= 0) {
    active->process->kill();
    handleWorkerEvent(active, {{"type", "job_failed"}, {"message", active->startedSeen
        ? "Capture worker stopped responding for more than 45 seconds"
        : "Capture worker did not start within 30 seconds"}});
    return;
  }
  active->livenessTimer = m_loop.addTimer(static_cast<int>(remaining), false,
      [weak = nuski::WeakRef(*this), id] {
        weak.invoke([&](JobManager &self) { self.checkLiveness(id); });
      });
}

void JobManager::finishProcess(const std::string &id, int exitCode, bool crashed) {
  const auto it = m_active.find(id);
  if (it == m_active.end()) return;
  auto *active = it->second.get();
  cancelTimers(*active);
  const auto weak = nuski::WeakRef(*this);
  if (!active->terminalSeen && !active->stdoutBuffer.empty()) consumeStdout(active, "\n");
  if (!weak.alive()) return;
  if (!active->terminalSeen) {
    const std::string message = crashed ? "Capture worker crashed"
                                        : "Capture worker exited with code " + std::to_string(exitCode);
    handleWorkerEvent(active, {{"type", "job_failed"}, {"message", message}});
  }
  if (!weak.alive()) return;
  m_active.erase(id);
  m_loop.post(weak, &JobManager::startNext);
  queueChanged.emit(queuedCount(), activeCount());
}

void JobManager::failBeforeStart(ProjectStore *store, const JobRequest &request, const std::string &message) {
  publish(store, {{"type", "job_failed"}, {"jobId", request.id}, {"message", message}});
}

bool JobManager::cancel(const std::string &id, std::string *error) {
  const auto weak = nuski::WeakRef(*this);
  const auto queued = std::ranges::find_if(m_queue, [&](const auto &job) { return job.request.id == id; });
  if (queued != m_queue.end()) {
    auto *store = queued->store;
    m_queue.erase(queued);
    publish(store, {{"type", "job_cancelled"}, {"jobId", id}, {"message", "Cancelled before start"}});
    if (!weak.alive()) return true;
    queueChanged.emit(queuedCount(), activeCount());
    return true;
  }

  const auto it = m_active.find(id);
  if (it == m_active.end()) {
    if (error) *error = "Job is not queued or running";
    return false;
  }
  auto &active = *it->second;
  if (active.cancelTermTimer || active.cancelKillTimer) return true;
  const auto terminate = [weak, id] {
    weak.invoke([&](JobManager &self) {
      auto found = self.m_active.find(id);
      if (found == self.m_active.end()) return;
      auto &job = *found->second;
      job.cancelTermTimer = 0;
      job.process->terminate();
      job.cancelKillTimer = self.m_loop.addTimer(2000, false, [weak, id] {
        weak.invoke([&](JobManager &manager) {
          auto it = manager.m_active.find(id);
          if (it == manager.m_active.end()) return;
          it->second->cancelKillTimer = 0;
          it->second->process->kill();
        });
      });
    });
  };
  if (active.terminalSeen) {
    // Only the process remains to be stopped. Keep the committed result intact.
    if (active.livenessTimer) m_loop.cancelTimer(std::exchange(active.livenessTimer, 0));
    if (active.process->isRunning()) terminate();
    return true;
  }
  active.process->writeStdin(jsonCompact(JsonObj{{"protocolVersion", 2}, {"command", "cancel"},
                                                 {"jobId", id}}) + '\n');
  if (!weak.alive()) return true;
  active.cancelTermTimer = m_loop.addTimer(5000, false, terminate);
  publish(active.store, {{"type", "job_cancelling"}, {"jobId", id}});
  return true;
}

bool JobManager::hasActiveJobs() const { return !m_active.empty() || !m_queue.empty(); }
int JobManager::queuedCount() const { return static_cast<int>(m_queue.size()); }
int JobManager::activeCount() const { return static_cast<int>(m_active.size()); }

void JobManager::setMaximumActiveJobs(int count) {
  m_maximumActive = std::clamp(count, 1, 2);
  startNext();
}

void JobManager::cancelTimers(ActiveJob &job) {
  for (auto *timer : {&job.livenessTimer, &job.cancelTermTimer, &job.cancelKillTimer}) {
    if (*timer) m_loop.cancelTimer(std::exchange(*timer, 0));
  }
}

void JobManager::shutdown() {
  if (m_shuttingDown) return;
  m_shuttingDown = true;
  const auto weak = nuski::WeakRef(*this);
  auto jobs = std::exchange(m_active, {});
  auto queued = std::exchange(m_queue, {});
  for (auto &[id, active] : jobs) {
    cancelTimers(*active);
    active->connections.clear();
    active->process->terminate();
  }
  for (const auto &pending : queued) {
    publish(pending.store, {{"type", "job_interrupted"}, {"jobId", pending.request.id},
                            {"message", "Agent stopped before the job started"}});
    if (!weak.alive()) return;
  }
  for (auto &[id, active] : jobs) {
    if (!active->process->waitForFinished(2000)) active->process->kill();
    if (!active->terminalSeen) {
      publish(active->store, {{"type", "job_interrupted"}, {"jobId", id},
                              {"message", "Agent stopped before the job completed"}});
      if (!weak.alive()) return;
    }
  }
  detachLifetime();
  queueChanged.emit(0, 0);
}

} // namespace CyberSnapper
