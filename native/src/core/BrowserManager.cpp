#include "core/BrowserManager.h"

#include "core/Models.h"
#include "core/Paths.h"
#include "core/PlatformUtil.h"
#include "core/TimeUtil.h"

#include <nuski/core/process.h>

#include <algorithm>
#include <utility>

namespace CyberSnapper {

namespace {
constexpr std::size_t kMaximumLogLines = 200;
constexpr std::size_t kMaximumRecentTasks = 50;
constexpr auto kCancelCommand = "{\"command\":\"cancel\"}\n";

std::filesystem::path nodePath() {
  const auto text = Paths::nodeExecutable();
  return std::u8string(text.begin(), text.end());
}

std::string displayEngine(const std::string &engine) {
  if (engine == "webkit") return "WebKit";
  return engine == "chromium" ? "Chromium" : "Firefox";
}

JsonObj workerFailure(const std::string &code, const std::string &message) {
  return {{"state", "failed"}, {"ok", false}, {"message", message},
          {"diagnostics", JsonObj{{"code", code}, {"message", message}}}};
}
} // namespace

BrowserManager::BrowserManager(nuski::EventLoop &loop) : m_loop(loop) {}

BrowserManager::~BrowserManager() { shutdown(); }

bool BrowserManager::validEngine(const std::string &engine) {
  return engine == "chromium" || engine == "firefox" || engine == "webkit";
}

JsonObj BrowserManager::failure(const std::string &code, const std::string &message, int status) {
  return {{"_error", JsonObj{{"code", code}, {"message", message}, {"status", status}}}};
}

JsonObj BrowserManager::status() {
  const auto worker = Paths::workerEntry();
  if (worker.empty()) return failure("worker_missing", "Capture worker is not built", 503);
  const auto cache = Paths::browserCacheDir();
  nuski::core::ProcessSpec spec;
  spec.executable = nodePath();
  spec.arguments = {worker, "--browsers"};
  spec.environment = {{"CYBERSNAPPER_BROWSER_CACHE", cache}, {"PLAYWRIGHT_BROWSERS_PATH", cache}};
  spec.timeoutMs = 10000;
  std::string error;
  const auto output = nuski::core::Process::exec(spec, &error);
  if (!output) return failure("browser_status_failed", error, 503);
  if (output->timedOut) return failure("browser_status_failed", "Browser status worker timed out", 503);
  auto result = jsonParseObj(output->stdoutData);
  if (output->exitCode != 0 || !result || result->empty()) {
    auto message = Platform::trim(output->stderrData);
    if (message.empty()) message = "Browser status worker returned no result";
    return failure("browser_status_failed", message, 503);
  }

  auto browsers = jsonObj(*result, "browsers");
  for (const auto *engine : {"chromium", "firefox", "webkit"}) {
    auto state = jsonObj(browsers, engine);
    const bool downloaded = jsonBool(state, "downloaded", jsonBool(state, "installed"));
    state["downloaded"] = downloaded;
    state["installed"] = downloaded;
    if (auto latest = m_engineResults.find(engine); latest != m_engineResults.end()) {
      for (const auto *key : {"ready", "state", "message", "diagnostics", "installId", "operation", "logs"}) {
        if (const auto *value = jsonFind(latest->second, key)) state[key] = *value;
      }
    } else {
      state.try_emplace("state", downloaded ? "downloaded" : "not_downloaded");
    }
    browsers[engine] = std::move(state);
  }

  JsonArr installations;
  if (m_active) installations.emplace_back(m_tasks.at(m_active->id));
  for (const auto &queued : m_queue) installations.emplace_back(m_tasks.at(queued.id));
  (*result)["browsers"] = std::move(browsers);
  (*result)["installations"] = std::move(installations);
  (*result)["active"] = m_active.has_value();
  (*result)["queued"] = queuedCount();
  return std::move(*result);
}

JsonObj BrowserManager::install(const std::string &engine, bool force) {
  return enqueue(Platform::toLowerAscii(Platform::trim(engine)), "install", force);
}

JsonObj BrowserManager::verify(const std::string &engine) {
  return enqueue(Platform::toLowerAscii(Platform::trim(engine)), "verify", false);
}

JsonObj BrowserManager::enqueue(const std::string &engine, const std::string &operation, bool force) {
  if (!validEngine(engine)) return failure("invalid_browser", "Browser must be chromium, firefox, or webkit");
  if (m_shuttingDown) return failure("agent_stopping", "The browser service is shutting down", 409);
  const auto duplicate = [&](const Task &task) -> JsonObj {
    return {{"accepted", true}, {"duplicate", true}, {"installId", task.id}, {"engine", engine},
            {"state", jsonStr(m_tasks.at(task.id), "state")}};
  };
  if (m_active && m_active->engine == engine) return duplicate(*m_active);
  for (const auto &queued : m_queue) {
    if (queued.engine == engine) return duplicate(queued);
  }

  const auto id = newId();
  const auto action = operation == "verify" ? "Waiting to check " : "Waiting to install ";
  m_tasks[id] = {{"installId", id}, {"engine", engine}, {"operation", operation},
                 {"state", "queued"}, {"phase", "queued"}, {"message", action + displayEngine(engine) + "…"}};
  m_taskOrder.push_back(id);
  m_queue.push_back({id, engine, operation, force});
  // Repeated cancellations may leave an older operation running while history rotates.
  if (m_taskOrder.size() > kMaximumRecentTasks) {
    auto oldest = std::ranges::find_if(m_taskOrder, [&](const auto &candidate) {
      return (!m_active || m_active->id != candidate) &&
             std::ranges::find(m_queue, candidate, &Task::id) == m_queue.end();
    });
    if (oldest != m_taskOrder.end()) {
      m_tasks.erase(*oldest);
      m_taskOrder.erase(oldest);
    }
  }
  m_loop.post(nuski::WeakRef(*this), &BrowserManager::startNext);
  updateQueuePositions();
  return {{"accepted", true}, {"installId", id}, {"engine", engine}, {"state", "queued"}};
}

void BrowserManager::updateQueuePositions() {
  const auto weak = nuski::WeakRef(*this);
  for (int index = 0; index < queuedCount(); ++index) {
    auto &snapshot = m_tasks.at(m_queue[index].id);
    snapshot["queuePosition"] = index + 1;
    progressPublished.emit(snapshot);
    if (!weak.alive()) return;
  }
}

void BrowserManager::startNext() {
  if (m_shuttingDown || m_active || m_queue.empty()) return;
  const auto weak = nuski::WeakRef(*this);
  m_active = std::move(m_queue.front());
  m_queue.pop_front();
  m_logs.clear();
  m_workerResult.clear();
  m_stdoutBuffer.clear();
  m_stderrBuffer.clear();
  m_startedSteadyMs = steadyNowMs();

  const auto worker = Paths::workerEntry();
  if (worker.empty()) {
    finishActive(workerFailure("worker_missing", "Capture worker is not built"));
    if (weak.alive()) updateQueuePositions();
    return;
  }

  m_process = std::make_unique<AsyncProcess>(m_loop);
  m_processConnections.push_back(m_process->stdoutChunk.connect(weak,
      [](BrowserManager &self, std::string_view bytes) { self.consumeOutput(self.m_stdoutBuffer, bytes, true); }));
  m_processConnections.push_back(m_process->stderrChunk.connect(weak,
      [](BrowserManager &self, std::string_view bytes) { self.consumeOutput(self.m_stderrBuffer, bytes, false); }));
  m_processConnections.push_back(m_process->finished.connect(weak, [](BrowserManager &self, int code, bool crashed) {
    // Both channels have drained. A final record may lack the newline delimiter.
    const auto lifetime = nuski::WeakRef(self);
    self.consumeOutput(self.m_stdoutBuffer, "\n", true);
    if (!lifetime.alive()) return;
    self.consumeOutput(self.m_stderrBuffer, "\n", false);
    if (!lifetime.alive()) return;
    auto result = std::move(self.m_workerResult);
    if (result.empty()) {
      const auto message = self.m_logs.empty() ? "Browser worker exited without a result" : self.m_logs.back();
      result = workerFailure(crashed ? "worker_crashed" : "worker_failed", message);
    }
    self.finishActive(std::move(result), code);
  }));

  const bool verify = m_active->operation == "verify";
  const auto cache = Paths::browserCacheDir();
  AsyncProcessSpec spec;
  spec.program = nodePath();
  spec.arguments = {worker, verify ? "--verify" : "--install", m_active->engine};
  if (m_active->force) spec.arguments.push_back("--force");
  spec.environmentOverlay = {{"CYBERSNAPPER_BROWSER_CACHE", cache}, {"PLAYWRIGHT_BROWSERS_PATH", cache}};
  std::string error;
  const bool started = m_process->start(spec, &error);
  if (!weak.alive()) return;
  if (!started) {
    finishActive(workerFailure("process_start_failed", error));
    if (weak.alive()) updateQueuePositions();
    return;
  }

  m_progressTimer = m_loop.addTimer(1000, true, [weak] {
    weak.invoke([](BrowserManager &self) {
      if (!self.m_active) return;
      auto &snapshot = self.m_tasks.at(self.m_active->id);
      snapshot["elapsedMs"] = steadyNowMs() - self.m_startedSteadyMs;
      self.progressPublished.emit(snapshot);
    });
  });
  auto &snapshot = m_tasks.at(m_active->id);
  snapshot.erase("queuePosition");
  snapshot["state"] = verify ? "verifying" : "preparing";
  snapshot["phase"] = snapshot.at("state");
  const auto engine = displayEngine(m_active->engine);
  snapshot["message"] = verify ? "Checking whether " + engine + " can launch…"
                               : "Preparing " + engine + " installation…";
  progressPublished.emit(snapshot);
  if (weak.alive()) updateQueuePositions();
}

void BrowserManager::consumeOutput(std::string &buffer, std::string_view chunk, bool structured) {
  const auto weak = nuski::WeakRef(*this);
  while (!chunk.empty()) {
    const auto end = chunk.find('\n');
    buffer.append(chunk.substr(0, end));
    if (end == chunk.npos) return;
    chunk.remove_prefix(end + 1);
    auto line = std::exchange(buffer, {});
    processLine(line, structured);
    if (!weak.alive()) return;
  }
}

void BrowserManager::processLine(std::string_view line, bool structured) {
  const auto text = Platform::trim(line);
  if (text.empty() || !m_active) return;
  auto message = jsonParseObj(text);
  const auto type = message ? jsonStr(*message, "type") : std::string{};
  // Packaged runtimes may send protocol records on either channel.
  if (type == "browser_install_result") {
    m_workerResult = std::move(*message);
    return;
  }
  auto &snapshot = m_tasks.at(m_active->id);
  if (type == "browser_install_progress") {
    if (jsonStr(snapshot, "state") == "cancelling") return;
    for (auto &[key, value] : *message) {
      if (key != "type" && key != "protocolVersion") snapshot[key] = std::move(value);
    }
    snapshot["state"] = jsonStr(snapshot, "phase") == "verifying" ? "verifying" : "installing";
    appendLog(jsonStr(snapshot, "message"));
  } else {
    appendLog(text);
    if (structured) return;
    snapshot["message"] = text;
  }
  snapshot["logs"] = stringListToJson(m_logs);
  progressPublished.emit(snapshot);
}

void BrowserManager::appendLog(const std::string &line) {
  auto clean = Platform::trim(line);
  if (clean.empty()) return;
  m_logs.push_back(std::move(clean));
  if (m_logs.size() > kMaximumLogLines) m_logs.erase(m_logs.begin());
}

void BrowserManager::finishActive(JsonObj result, int exitCode) {
  if (!m_active) return;
  auto task = std::move(*m_active);
  m_active.reset();
  if (m_progressTimer) m_loop.cancelTimer(std::exchange(m_progressTimer, 0));
  if (m_cancelKillTimer) m_loop.cancelTimer(std::exchange(m_cancelKillTimer, 0));
  m_processConnections.clear();
  m_process.reset();

  result.erase("type");
  result.erase("protocolVersion");
  result["installId"] = task.id;
  result["engine"] = task.engine;
  result["operation"] = task.operation;
  if (exitCode >= 0) result["exitCode"] = exitCode;
  if (auto logs = jsonArr(result, "logs"); logs.size() > kMaximumLogLines) {
    logs.erase(logs.begin(), logs.end() - kMaximumLogLines);
    result["logs"] = std::move(logs);
  } else if (!m_logs.empty() && !result.contains("logs")) {
    result["logs"] = stringListToJson(m_logs);
  }
  m_tasks[task.id] = result;
  m_engineResults[task.engine] = result;
  if (!m_shuttingDown) m_loop.post(nuski::WeakRef(*this), &BrowserManager::startNext);
  finishedPublished.emit(std::move(result));
}

void BrowserManager::finishQueued(const Task &task, const std::string &state, const std::string &message) {
  JsonObj result{{"installId", task.id}, {"engine", task.engine}, {"operation", task.operation},
                 {"state", state}, {"ok", false}, {"message", message}};
  m_tasks[task.id] = result;
  finishedPublished.emit(std::move(result));
}

JsonObj BrowserManager::cancel(const std::string &id) {
  if (id.empty()) return failure("invalid_install", "An installation ID is required");
  const auto weak = nuski::WeakRef(*this);
  if (m_active && m_active->id == id) {
    JsonObj response{{"cancelling", true}, {"installId", id}};
    if (m_process && jsonStr(m_tasks.at(id), "state") != "cancelling") {
      m_process->writeStdin(kCancelCommand);
      if (!weak.alive()) return response;
      m_cancelKillTimer = m_loop.addTimer(5000, false, [weak, id] {
        weak.invoke([&](BrowserManager &self) {
          if (!self.m_active || self.m_active->id != id) return;
          self.m_cancelKillTimer = 0;
          self.m_process->kill();
        });
      });
      auto &snapshot = m_tasks.at(id);
      snapshot["state"] = "cancelling";
      snapshot["phase"] = "cancelling";
      snapshot["message"] = "Cancelling browser installation…";
      progressPublished.emit(snapshot);
    }
    return response;
  }
  if (auto found = std::ranges::find(m_queue, id, &Task::id); found != m_queue.end()) {
    auto task = std::move(*found);
    m_queue.erase(found);
    finishQueued(task, "cancelled", "Queued browser installation was cancelled.");
    if (weak.alive()) updateQueuePositions();
    return {{"cancelled", true}, {"installId", task.id}};
  }
  if (auto found = m_tasks.find(id); found != m_tasks.end()) {
    return {{"cancelled", false}, {"installId", id}, {"state", jsonStr(found->second, "state")}};
  }
  return failure("not_found", "Browser installation not found", 404);
}

JsonObj BrowserManager::cancelAll() {
  const auto weak = nuski::WeakRef(*this);
  JsonArr ids;
  if (m_active) ids.emplace_back(m_active->id);
  while (weak.alive() && !m_queue.empty()) {
    auto task = std::move(m_queue.front());
    m_queue.pop_front();
    ids.emplace_back(task.id);
    finishQueued(task, "cancelled", "Queued browser installation was cancelled.");
  }
  if (weak.alive() && m_active) cancel(m_active->id);
  return {{"cancelling", !ids.empty()}, {"installIds", std::move(ids)}};
}

JsonObj BrowserManager::task(const std::string &id) const {
  const auto found = m_tasks.find(id);
  if (found == m_tasks.end()) return failure("not_found", "Browser installation not found", 404);
  return {{"install", found->second}};
}

bool BrowserManager::hasPendingOperations() const { return m_active.has_value() || !m_queue.empty(); }

int BrowserManager::queuedCount() const { return static_cast<int>(m_queue.size()); }

void BrowserManager::shutdown() {
  if (m_shuttingDown) return;
  m_shuttingDown = true;
  // A cooperative exit can emit finished synchronously during the first wait.
  // Shutdown owns the final cancellation result in both exit paths.
  m_processConnections.clear();
  const auto weak = nuski::WeakRef(*this);
  while (!m_queue.empty()) {
    auto task = std::move(m_queue.front());
    m_queue.pop_front();
    finishQueued(task, "cancelled", "Browser installation stopped with the agent.");
    if (!weak.alive()) return;
  }
  if (m_process) {
    m_process->writeStdin(kCancelCommand);
    if (!weak.alive()) return;
    const bool finished = m_process->waitForFinished(2000);
    if (!weak.alive()) return;
    if (!finished) {
      m_process->kill();
      m_process->waitForFinished(1000);
      if (!weak.alive()) return;
    }
    if (m_active) finishActive({{"state", "cancelled"}, {"ok", false},
                                {"message", "Browser installation stopped with the agent."}});
    if (!weak.alive()) return;
  }
  detachLifetime();
}

} // namespace CyberSnapper
