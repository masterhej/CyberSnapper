#include "core/RestServer.h"

#include "core/PlatformUtil.h"

#include <nuski/core/crypto.h>

#include <httplib.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <system_error>

namespace CyberSnapper {

namespace {

constexpr std::size_t kMaximumBodyBytes = 1024 * 1024;
constexpr std::size_t kMaximumBufferedEvents = 10000;
constexpr std::size_t kMaximumTerminalStreams = 64;

std::optional<JsonObj> parseBody(const httplib::Request &request, std::string *error) {
  if (request.body.size() > kMaximumBodyBytes) {
    if (error) *error = "Request body exceeds 1 MiB";
    return std::nullopt;
  }
  std::string parseError;
  std::optional<JsonObj> object = jsonParseObj(request.body, &parseError);
  if (!object) {
    if (error) *error = "Invalid JSON: " + parseError;
    return std::nullopt;
  }
  return object;
}

void sendJson(httplib::Response &response, int status, const Json &value) {
  response.status = status;
  response.set_header("Cache-Control", "no-store");
  response.set_content(jsonCompact(value), "application/json; charset=utf-8");
}

void sendError(httplib::Response &response, int status, const std::string &code,
               const std::string &message) {
  JsonObj error;
  error["code"] = code;
  error["message"] = message;
  JsonObj body;
  body["error"] = std::move(error);
  sendJson(response, status, Json(std::move(body)));
}

bool isTerminal(const std::string &type) {
  return type == "job_succeeded" || type == "job_partial" || type == "job_failed"
      || type == "job_cancelled" || type == "job_interrupted";
}

std::int64_t sequenceOf(const JsonObj &event) { return jsonInt64(event, "sequence", -1); }

bool insertSequenced(std::deque<JsonObj> &events, JsonObj event) {
  const std::int64_t sequence = sequenceOf(event);
  if (sequence < 0) return false;
  auto position = events.begin();
  while (position != events.end() && sequenceOf(*position) < sequence) ++position;
  if (position != events.end() && sequenceOf(*position) == sequence) return false;
  events.insert(position, std::move(event));
  return true;
}

void trimBufferedEvents(std::deque<JsonObj> &events) {
  if (events.size() > kMaximumBufferedEvents) {
    events.erase(events.begin(), events.begin() + static_cast<std::ptrdiff_t>(events.size() - kMaximumBufferedEvents));
  }
}

std::string matchText(const httplib::Request &request, std::size_t index) {
  return request.matches[index].str();
}

int parseStrictInt(std::string_view text) {
  const std::string trimmed = Platform::trim(text);
  if (trimmed.empty()) return 0;
  const char *begin = trimmed.data();
  const char *end = begin + trimmed.size();
  if (*begin == '+' && begin + 1 < end && std::isdigit(static_cast<unsigned char>(begin[1]))) {
    ++begin;
  }
  int value = 0;
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end) return 0;
  return value;
}

std::int64_t parseLastEventId(const std::string &text) {
  if (text.empty()) return -1;
  try {
    std::size_t consumed = 0;
    const long long value = std::stoll(text, &consumed);
    if (consumed != text.size() || value < 0) return -1;
    return static_cast<std::int64_t>(value);
  } catch (...) {
    return -1;
  }
}

} // namespace

RestServer::RestServer() { m_stopping.store(true, std::memory_order_relaxed); }

RestServer::~RestServer() {
  stop();
  detachLifetime();
}

bool RestServer::start(std::uint16_t portValue, const std::string &tokenHashHex, Handler handler,
                       std::string *error) {
  stop();
  m_handler = std::move(handler);
  m_tokenHashHex = tokenHashHex;
  m_server = std::make_unique<httplib::Server>();
  m_server->set_payload_max_length(kMaximumBodyBytes);
  m_server->set_read_timeout(10, 0);
  m_server->set_write_timeout(30, 0);
  m_server->set_keep_alive_timeout(5);
  configureRoutes();
  if (!m_server->bind_to_port("127.0.0.1", portValue)) {
    if (error) *error = "Could not bind REST API to 127.0.0.1:" + std::to_string(portValue);
    m_server.reset();
    return false;
  }
  m_port = portValue;
  m_stopping.store(false, std::memory_order_release);
  m_thread = std::thread([this] {
    if (!m_server->listen_after_bind() && !m_stopping.load(std::memory_order_acquire)) {
      serverError.emit("REST API server stopped unexpectedly");
    }
  });
  return true;
}

void RestServer::stop() {
  {
    std::lock_guard streamsLock(m_streamsMutex);
    m_stopping.store(true, std::memory_order_release);
    for (auto &[_, stream] : m_streams) {
      {
        std::lock_guard streamLock(stream->mutex);
        stream->closed = true;
        stream->terminal = true;
      }
      stream->changed.notify_all();
    }
  }
  if (m_server) m_server->stop();
  if (m_thread.joinable()) m_thread.join();
  m_server.reset();
  m_port = 0;
  std::lock_guard streamsLock(m_streamsMutex);
  m_streams.clear();
}

bool RestServer::isRunning() const { return m_server && m_port != 0; }

std::uint16_t RestServer::port() const { return m_port; }

std::shared_ptr<RestServer::EventStream> RestServer::streamFor(const std::string &jobId) {
  std::lock_guard lock(m_streamsMutex);
  const auto it = m_streams.find(jobId);
  if (it != m_streams.end()) return it->second;
  auto stream = std::make_shared<EventStream>();
  if (m_stopping.load(std::memory_order_acquire)) {
    stream->closed = true;
    stream->terminal = true;
    return stream;
  }
  m_streams.emplace(jobId, stream);
  return stream;
}

void RestServer::evictTerminalStreamsLocked() {
  std::size_t terminalCount = 0;
  for (const auto &[_, stream] : m_streams) {
    if (stream->terminalOrder != 0) ++terminalCount;
  }
  while (terminalCount > kMaximumTerminalStreams) {
    auto oldest = m_streams.end();
    for (auto it = m_streams.begin(); it != m_streams.end(); ++it) {
      if (it->second->terminalOrder == 0) continue;
      if (oldest == m_streams.end() || it->second->terminalOrder < oldest->second->terminalOrder) oldest = it;
    }
    if (oldest == m_streams.end()) break;
    m_streams.erase(oldest);
    --terminalCount;
  }
}

void RestServer::publishEvent(const JsonObj &event) {
  if (m_stopping.load(std::memory_order_acquire)) return;
  if (sequenceOf(event) < 0) return;
  const std::string jobId = jsonStr(event, "jobId");
  if (jobId.empty()) return;
  auto stream = streamFor(jobId);
  bool inserted = false;
  {
    std::lock_guard streamsLock(m_streamsMutex);
    if (m_stopping.load(std::memory_order_acquire)) return;
    std::lock_guard streamLock(stream->mutex);
    if (!stream->closed && insertSequenced(stream->events, event)) {
      inserted = true;
      trimBufferedEvents(stream->events);
      if (!stream->terminal && isTerminal(jsonStr(event, "type"))) {
        stream->terminal = true;
        stream->terminalOrder = ++m_terminalCounter;
        evictTerminalStreamsLocked();
      }
    }
  }
  if (inserted) stream->changed.notify_all();
}

void RestServer::configureRoutes() {
  auto authorized = [this](const httplib::Request &request) {
    const std::string header = request.get_header_value("Authorization");
    constexpr std::string_view prefix = "Bearer ";
    if (header.size() < prefix.size() || header.compare(0, prefix.size(), prefix) != 0) return false;
    const std::string supplied = header.substr(prefix.size());
    const std::string candidate = nuski::core::sha256(supplied);
    return Platform::constantTimeEqual(candidate, m_tokenHashHex);
  };
  auto invoke = [this](const std::string &method, const JsonObj &params) {
    if (m_handler) return m_handler(method, params);
    JsonObj error;
    error["code"] = "unavailable";
    error["message"] = "Agent unavailable";
    JsonObj result;
    result["_error"] = std::move(error);
    return result;
  };
  auto requireAuth = [authorized](const httplib::Request &request, httplib::Response &response) {
    if (authorized(request)) return true;
    sendError(response, 401, "unauthorized", "Use Authorization: Bearer <token>");
    return false;
  };
  auto resultResponse = [](httplib::Response &response, const JsonObj &result, int successStatus = 200) {
    if (jsonHas(result, "_error")) {
      const JsonObj error = jsonObj(result, "_error");
      sendError(response, jsonInt(error, "status", 400), jsonStr(error, "code", "request_failed"),
                jsonStr(error, "message", "Request failed"));
    } else {
      sendJson(response, successStatus, Json(result));
    }
  };

  m_server->Get("/api/v1/health", [](const httplib::Request &, httplib::Response &response) {
    JsonObj body;
    body["ok"] = true;
    body["version"] = CYBERSNAPPER_VERSION;
    body["apiVersion"] = 1;
    sendJson(response, 200, Json(std::move(body)));
  });
  m_server->Get("/api/v1/projects", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("project.list", {}));
  });
  m_server->Post("/api/v1/projects", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    std::string parseError;
    const auto body = parseBody(request, &parseError);
    if (!body) return sendError(response, 400, "invalid_json", parseError);
    resultResponse(response, invoke("project.create", *body), 201);
  });
  m_server->Post("/api/v1/projects/open", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    std::string parseError;
    const auto body = parseBody(request, &parseError);
    if (!body) return sendError(response, 400, "invalid_json", parseError);
    resultResponse(response, invoke("project.open", *body));
  });
  m_server->Get(R"(/api/v1/projects/([0-9A-Za-z-]+)/profiles)",
                [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("profile.list", {{"projectId", matchText(request, 1)}}));
  });
  m_server->Put(R"(/api/v1/projects/([0-9A-Za-z-]+)/profiles/([0-9A-Za-z-]+))",
                [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    std::string parseError;
    auto profile = parseBody(request, &parseError);
    if (!profile) return sendError(response, 400, "invalid_json", parseError);
    (*profile)["id"] = matchText(request, 2);
    resultResponse(response, invoke("profile.save", {{"projectId", matchText(request, 1)}, {"profile", *profile}}));
  });
  m_server->Delete(R"(/api/v1/projects/([0-9A-Za-z-]+)/profiles/([0-9A-Za-z-]+))",
                   [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("profile.remove", {{"projectId", matchText(request, 1)},
                                                          {"profileId", matchText(request, 2)}}));
  });
  m_server->Get("/api/v1/content-blocking/catalog",
                [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("contentBlocking.catalog", {}));
  });
  m_server->Get("/api/v1/content-blocking/subscriptions",
                [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("contentBlocking.status", {}));
  });
  m_server->Post(R"(/api/v1/content-blocking/subscriptions/([0-9a-z-]+)/refresh)",
                 [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("contentBlocking.refresh", {{"subscriptionId", matchText(request, 1)}}));
  });
  m_server->Get(R"(/api/v1/projects/([0-9A-Za-z-]+)/content-rulesets)",
                [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("contentRuleset.list", {{"projectId", matchText(request, 1)}}));
  });
  m_server->Put(R"(/api/v1/projects/([0-9A-Za-z-]+)/content-rulesets/([0-9A-Za-z-]+))",
                [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    std::string parseError;
    auto ruleset = parseBody(request, &parseError);
    if (!ruleset) return sendError(response, 400, "invalid_json", parseError);
    (*ruleset)["id"] = matchText(request, 2);
    resultResponse(response, invoke("contentRuleset.save", {{"projectId", matchText(request, 1)},
                                                               {"ruleset", *ruleset}}));
  });
  m_server->Delete(R"(/api/v1/projects/([0-9A-Za-z-]+)/content-rulesets/([0-9A-Za-z-]+))",
                   [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("contentRuleset.remove", {{"projectId", matchText(request, 1)},
                                                                 {"id", matchText(request, 2)}}));
  });
  m_server->Patch(R"(/api/v1/projects/([0-9A-Za-z-]+)/settings)",
                  [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    std::string parseError;
    auto body = parseBody(request, &parseError);
    if (!body) return sendError(response, 400, "invalid_json", parseError);
    (*body)["projectId"] = matchText(request, 1);
    resultResponse(response, invoke("project.settings.set", *body));
  });
  m_server->Get(R"(/api/v1/projects/([0-9A-Za-z-]+)/dashboard)",
                [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("dashboard.get", {{"projectId", matchText(request, 1)}}));
  });
  m_server->Get(R"(/api/v1/projects/([0-9A-Za-z-]+)/target-sets)",
                [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("targetSet.list", {{"projectId", matchText(request, 1)}}));
  });
  m_server->Get(R"(/api/v1/projects/([0-9A-Za-z-]+)/target-sets/([0-9A-Za-z-]+))",
                [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("targetSet.get", {{"projectId", matchText(request, 1)},
                                                        {"targetSetId", matchText(request, 2)}}));
  });
  m_server->Put(R"(/api/v1/projects/([0-9A-Za-z-]+)/target-sets/([0-9A-Za-z-]+))",
                [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    std::string parseError;
    auto targetSet = parseBody(request, &parseError);
    if (!targetSet) return sendError(response, 400, "invalid_json", parseError);
    (*targetSet)["id"] = matchText(request, 2);
    resultResponse(response, invoke("targetSet.save", {{"projectId", matchText(request, 1)},
                                                         {"targetSet", *targetSet}}));
  });
  m_server->Delete(R"(/api/v1/projects/([0-9A-Za-z-]+)/target-sets/([0-9A-Za-z-]+))",
                   [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("targetSet.remove", {{"projectId", matchText(request, 1)},
                                                           {"targetSetId", matchText(request, 2)}}));
  });
  m_server->Patch(R"(/api/v1/projects/([0-9A-Za-z-]+)/comparisons/([0-9A-Za-z-]+)/review)",
                  [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    std::string parseError;
    auto body = parseBody(request, &parseError);
    if (!body) return sendError(response, 400, "invalid_json", parseError);
    (*body)["projectId"] = matchText(request, 1);
    (*body)["comparisonId"] = matchText(request, 2);
    resultResponse(response, invoke("comparison.review.set", *body));
  });
  m_server->Post(R"(/api/v1/projects/([0-9A-Za-z-]+)/comparisons/review-batch)",
                 [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    std::string parseError;
    auto body = parseBody(request, &parseError);
    if (!body) return sendError(response, 400, "invalid_json", parseError);
    (*body)["projectId"] = matchText(request, 1);
    resultResponse(response, invoke("comparison.review.batch", *body));
  });
  m_server->Post("/api/v1/jobs", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    std::string parseError;
    const auto body = parseBody(request, &parseError);
    if (!body) return sendError(response, 400, "invalid_json", parseError);
    resultResponse(response, invoke("job.submit", *body), 202);
  });
  m_server->Get("/api/v1/jobs", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    JsonObj params;
    if (request.has_param("projectId")) params["projectId"] = request.get_param_value("projectId");
    resultResponse(response, invoke("job.list", params));
  });
  m_server->Get(R"(/api/v1/jobs/([0-9a-f-]+))", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("job.get", {{"jobId", matchText(request, 1)}}));
  });
  m_server->Post(R"(/api/v1/jobs/([0-9a-f-]+)/(cancel|retry))", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    const std::string action = matchText(request, 2);
    resultResponse(response, invoke(action == "cancel" ? "job.cancel" : "job.retry",
                                    {{"jobId", matchText(request, 1)}}));
  });
  m_server->Get(R"(/api/v1/jobs/([0-9a-f-]+)/artifacts)", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("artifact.list", {{"jobId", matchText(request, 1)}}));
  });
  m_server->Get(R"(/api/v1/jobs/([0-9a-f-]+)/comparisons)", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("comparison.list", {{"jobId", matchText(request, 1)}}));
  });
  m_server->Put(R"(/api/v1/artifacts/([0-9a-f-]+)/baseline)", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("baseline.set", {{"artifactId", matchText(request, 1)}}));
  });
  m_server->Get("/api/v1/baselines", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    JsonObj params;
    if (request.has_param("projectId")) params["projectId"] = request.get_param_value("projectId");
    resultResponse(response, invoke("baseline.list", params));
  });
  m_server->Delete("/api/v1/baselines", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    std::string parseError;
    const auto body = parseBody(request, &parseError);
    if (!body) return sendError(response, 400, "invalid_json", parseError);
    resultResponse(response, invoke("baseline.remove", *body));
  });
  m_server->Get("/api/v1/comparisons", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    JsonObj params;
    for (const std::string key : {"projectId", "status", "reviewStatus", "targetSetId", "engine", "viewportId", "search", "cursor"}) {
      if (request.has_param(key)) params[key] = request.get_param_value(key);
    }
    if (request.has_param("limit")) params["limit"] = parseStrictInt(request.get_param_value("limit"));
    resultResponse(response, invoke("comparison.list", params));
  });
  m_server->Get(R"(/api/v1/artifacts/([0-9a-f-]+)/content)", [requireAuth, invoke](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    const JsonObj result = invoke("artifact.resolve", {{"artifactId", matchText(request, 1)}});
    if (jsonHas(result, "_error")) return sendError(response, 404, "not_found", "Artifact not found");
    const std::string path = jsonStr(result, "absolutePath");
    std::error_code existsError;
    if (path.empty() || !std::filesystem::exists(path, existsError) || existsError) {
      return sendError(response, 404, "not_found", "Artifact file is missing");
    }
    response.set_header("Cache-Control", "private, no-store");
    response.set_file_content(path);
  });
  m_server->Get(R"(/api/v1/jobs/([0-9a-f-]+)/events)", [this, requireAuth, invoke](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    const std::string jobId = matchText(request, 1);
    auto stream = streamFor(jobId);
    const std::int64_t lastSequence = parseLastEventId(request.get_header_value("Last-Event-ID"));
    const JsonObj replay = invoke("job.events", {{"jobId", jobId}, {"afterSequence", lastSequence}});
    {
      std::lock_guard streamsLock(m_streamsMutex);
      std::lock_guard streamLock(stream->mutex);
      if (!stream->closed) {
        bool markedTerminal = false;
        for (const Json &value : jsonArr(replay, "events")) {
          JsonObj event = jsonValObj(value);
          if (event.empty()) continue;
          const bool terminalEvent = isTerminal(jsonStr(event, "type"));
          if (insertSequenced(stream->events, std::move(event))) {
            trimBufferedEvents(stream->events);
            if (!stream->terminal && terminalEvent) {
              stream->terminal = true;
              stream->terminalOrder = ++m_terminalCounter;
              markedTerminal = true;
            }
          }
        }
        if (markedTerminal) evictTerminalStreamsLocked();
      }
    }

    auto lastSentSequence = std::make_shared<std::int64_t>(lastSequence);
    response.set_header("Cache-Control", "no-cache");
    response.set_header("X-Accel-Buffering", "no");
    response.set_chunked_content_provider("text/event-stream", [stream, lastSentSequence](size_t, httplib::DataSink &sink) {
      JsonObj event;
      bool hasEvent = false;
      bool closeStream = false;
      {
        std::unique_lock lock(stream->mutex);
        stream->changed.wait_for(lock, std::chrono::seconds(15), [&] {
          const bool pending = std::any_of(stream->events.begin(), stream->events.end(), [&](const JsonObj &candidate) {
            return sequenceOf(candidate) > *lastSentSequence;
          });
          return pending || stream->terminal || stream->closed;
        });
        if (stream->closed) {
          closeStream = true;
        } else {
          const auto pending = std::find_if(stream->events.begin(), stream->events.end(), [&](const JsonObj &candidate) {
            return sequenceOf(candidate) > *lastSentSequence;
          });
          if (pending != stream->events.end()) {
            event = *pending;
            hasEvent = true;
          } else if (stream->terminal) {
            closeStream = true;
          }
        }
      }
      if (closeStream) {
        sink.done();
        return false;
      }
      if (!hasEvent) return sink.write(": keepalive\n\n", 13);
      const std::int64_t sequence = sequenceOf(event);
      const std::string line = "id: " + std::to_string(sequence) + "\ndata: " + jsonCompact(event) + "\n\n";
      if (!sink.write(line.data(), line.size())) return false;
      *lastSentSequence = sequence;
      return true;
    });
  });
  m_server->Get("/api/v1/schedules", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    JsonObj params;
    if (request.has_param("projectId")) params["projectId"] = request.get_param_value("projectId");
    resultResponse(response, invoke("schedule.list", params));
  });
  m_server->Post("/api/v1/schedules", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    std::string parseError;
    const auto body = parseBody(request, &parseError);
    if (!body) return sendError(response, 400, "invalid_json", parseError);
    resultResponse(response, invoke("schedule.upsert", *body), 201);
  });
  m_server->Delete(R"(/api/v1/schedules/([0-9a-f-]+))", [requireAuth, invoke, resultResponse](const httplib::Request &request, httplib::Response &response) {
    if (!requireAuth(request, response)) return;
    resultResponse(response, invoke("schedule.remove", {{"scheduleId", matchText(request, 1)}}));
  });
  m_server->set_error_handler([](const httplib::Request &, httplib::Response &response) {
    if (response.status == 404) sendError(response, 404, "not_found", "API route not found");
  });
}

} // namespace CyberSnapper
