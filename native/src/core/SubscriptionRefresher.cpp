#include "core/SubscriptionRefresher.h"

#include "core/ContentRulesets.h"
#include "core/HttpsClient.h"
#include "core/TimeUtil.h"

#include <nuski/core/crypto.h>
#include <nuski/core/fs.h>

#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string_view>

namespace CyberSnapper {

namespace {

constexpr std::size_t kMaximumListBytes = 10 * 1024 * 1024;
constexpr std::chrono::hours kRefreshInterval(5 * 24);

bool validSubscriptionId(const std::string &subscriptionId) {
  if (subscriptionId.empty()) return false;
  for (const unsigned char ch : subscriptionId) {
    if ((ch < 'a' || ch > 'z') && (ch < '0' || ch > '9') && ch != '-') return false;
  }
  return true;
}

std::filesystem::path metaPath(const std::string &subscriptionId) {
  if (!validSubscriptionId(subscriptionId)) return {};
  return std::filesystem::path(ContentRulesets::cacheDirectory()) / (subscriptionId + ".json");
}

std::filesystem::path listPath(const std::string &subscriptionId) {
  if (!validSubscriptionId(subscriptionId)) return {};
  const std::string cached = ContentRulesets::cachedListPath(subscriptionId);
  if (!cached.empty()) return cached;
  return std::filesystem::path(ContentRulesets::cacheDirectory()) / (subscriptionId + ".txt");
}

std::string trimAsciiWhitespace(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
    text.remove_suffix(1);
  }
  return std::string(text);
}

std::optional<std::string> readFile(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return std::nullopt;
  return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

std::int64_t countRules(std::string_view bytes) {
  std::int64_t rules = 0;
  while (!bytes.empty()) {
    const std::size_t newline = bytes.find('\n');
    const std::string_view line = bytes.substr(0, newline);
    const std::string trimmed = trimAsciiWhitespace(line);
    if (!trimmed.empty() && trimmed.front() != '!' && trimmed.front() != '[') ++rules;
    if (newline == std::string_view::npos) break;
    bytes.remove_prefix(newline + 1);
  }
  return rules;
}

SubscriptionRefresher::CacheMeta readMeta(const std::string &subscriptionId) {
  SubscriptionRefresher::CacheMeta meta;
  const std::optional<std::string> text = readFile(metaPath(subscriptionId));
  if (!text) return meta;
  const std::optional<JsonObj> object = jsonParseObj(*text);
  if (!object) return meta;
  meta.digest = jsonStr(*object, "digest");
  meta.etag = jsonStr(*object, "etag");
  meta.lastModified = jsonStr(*object, "lastModified");
  meta.ruleCount = jsonInt64(*object, "ruleCount");
  meta.fetchedAt = jsonStr(*object, "fetchedAt");
  meta.expiresAt = jsonStr(*object, "expiresAt");
  return meta;
}

bool writeMeta(const std::string &subscriptionId, const SubscriptionRefresher::CacheMeta &meta,
               std::string *error = nullptr) {
  std::error_code directoryError;
  std::filesystem::create_directories(metaPath(subscriptionId).parent_path(), directoryError);
  if (directoryError) {
    if (error) *error = directoryError.message();
    return false;
  }
  JsonObj object;
  object["digest"] = meta.digest;
  object["etag"] = meta.etag;
  object["lastModified"] = meta.lastModified;
  object["ruleCount"] = meta.ruleCount;
  object["fetchedAt"] = meta.fetchedAt;
  object["expiresAt"] = meta.expiresAt;
  return nuski::core::AtomicFile::write(metaPath(subscriptionId), jsonCompact(object), error, true);
}

const SubscriptionInfo *findSubscription(const std::string &subscriptionId) {
  for (const auto &info : subscriptionCatalog()) {
    if (info.id == subscriptionId) return &info;
  }
  return nullptr;
}

bool isWhitespaceOnly(const std::string &text) {
  for (const unsigned char ch : text) {
    if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') return false;
  }
  return true;
}

struct RefreshOutcome {
  std::string subscriptionId;
  std::string subscriptionName;
  bool success = false;
  std::string reason;
  std::string warning;
};

RefreshOutcome failureOutcome(std::string subscriptionId, std::string name, std::string reason,
                              std::string warning) {
  RefreshOutcome outcome;
  outcome.subscriptionId = std::move(subscriptionId);
  outcome.subscriptionName = std::move(name);
  outcome.reason = std::move(reason);
  outcome.warning = std::move(warning);
  return outcome;
}

RefreshOutcome refreshSubscriptionOffThread(std::string subscriptionId, std::string name,
                                            std::string sourceUrl,
                                            const std::shared_ptr<std::atomic_bool> &cancelFlag) {
  try {
    HttpsRequest request;
    request.url = std::move(sourceUrl);
    request.userAgent = std::string("CyberSnapper/") + CYBERSNAPPER_VERSION;
    request.maxBytes = kMaximumListBytes;
    request.maxRedirects = 5;
    const SubscriptionRefresher::CacheMeta conditional = readMeta(subscriptionId);
    request.ifNoneMatch = conditional.etag;
    request.ifModifiedSince = conditional.lastModified;

    const HttpsResponse response = fetchPinnedHttps(request, cancelFlag.get());
    if (!response.ok) {
      if (response.error == "Response exceeds the maximum size") {
        return failureOutcome(subscriptionId, name, "List exceeds 10 MiB",
                              name + " exceeded the 10 MiB limit and was not updated");
      }
      const std::string reason = response.error.empty() ? "Refresh failed" : response.error;
      return failureOutcome(subscriptionId, name, reason, "Could not refresh " + name + ": " + reason);
    }

    if (response.notModified) {
      SubscriptionRefresher::CacheMeta meta = readMeta(subscriptionId);
      const auto expires = std::chrono::system_clock::now() + kRefreshInterval;
      meta.expiresAt = formatIsoUtc(expires);
      std::string error;
      if (!writeMeta(subscriptionId, meta, &error)) {
        return failureOutcome(subscriptionId, name, error, "Could not refresh " + name + ": " + error);
      }
      RefreshOutcome outcome;
      outcome.subscriptionId = subscriptionId;
      outcome.subscriptionName = name;
      outcome.success = true;
      outcome.reason = "unchanged";
      return outcome;
    }

    if (response.statusCode != 200) {
      const std::string reason = "HTTP status " + std::to_string(response.statusCode);
      return failureOutcome(subscriptionId, name, reason, "Could not refresh " + name + ": " + reason);
    }
    if (response.body.size() > kMaximumListBytes) {
      return failureOutcome(subscriptionId, name, "List exceeds 10 MiB",
                            name + " exceeded the 10 MiB limit and was not updated");
    }
    if (isWhitespaceOnly(response.body)) {
      return failureOutcome(subscriptionId, name, "Empty list body",
                            name + " returned an empty list; keeping previous version");
    }

    std::error_code directoryError;
    std::filesystem::create_directories(ContentRulesets::cacheDirectory(), directoryError);
    if (directoryError) {
      const std::string reason = directoryError.message();
      return failureOutcome(subscriptionId, name, reason, "Could not refresh " + name + ": " + reason);
    }

    std::string error;
    if (!nuski::core::AtomicFile::write(listPath(subscriptionId), response.body, &error, true)) {
      return failureOutcome(subscriptionId, name, error, "Could not refresh " + name + ": " + error);
    }

    SubscriptionRefresher::CacheMeta meta;
    meta.digest = nuski::core::sha256(response.body);
    meta.ruleCount = countRules(response.body);
    meta.etag = response.etag;
    meta.lastModified = response.lastModified;
    const auto now = std::chrono::system_clock::now();
    meta.fetchedAt = formatIsoUtc(now);
    meta.expiresAt = formatIsoUtc(now + kRefreshInterval);
    if (!writeMeta(subscriptionId, meta, &error)) {
      return failureOutcome(subscriptionId, name, error, "Could not refresh " + name + ": " + error);
    }

    RefreshOutcome outcome;
    outcome.subscriptionId = subscriptionId;
    outcome.subscriptionName = name;
    outcome.success = true;
    outcome.reason = std::to_string(meta.ruleCount) + " rule(s)";
    return outcome;
  } catch (const std::exception &error) {
    const std::string reason = error.what() && *error.what() ? std::string(error.what()) : "Refresh failed";
    return failureOutcome(subscriptionId, name, reason, "Could not refresh " + name + ": " + reason);
  } catch (...) {
    return failureOutcome(subscriptionId, name, "Unexpected refresh error",
                          "Could not refresh " + name + ": Unexpected refresh error");
  }
}

bool subscriptionIsDue(const std::string &subscriptionId, SysTime now) {
  const SubscriptionRefresher::CacheMeta meta = readMeta(subscriptionId);
  const std::optional<SysTime> expires = parseIsoUtc(meta.expiresAt);
  return !expires.has_value() || *expires <= now;
}

} // namespace

SubscriptionRefresher::SubscriptionRefresher(nuski::EventLoop &loop) : m_loop(loop) {}

SubscriptionRefresher::~SubscriptionRefresher() {
  stop();
  detachLifetime();
}

void SubscriptionRefresher::start() {
  if (!m_lane) m_lane = std::make_unique<nuski::SerialLane>();
  scheduleNextCheck();
  if (m_initialTimer) m_loop.cancelTimer(m_initialTimer);
  const nuski::WeakRef<SubscriptionRefresher> self(*this);
  m_initialTimer = m_loop.addTimer(3000, false, [self] {
    self.invoke([](SubscriptionRefresher &target) { target.refreshNow({}); });
  });
}

void SubscriptionRefresher::stop() {
  if (m_initialTimer) {
    m_loop.cancelTimer(m_initialTimer);
    m_initialTimer = 0;
  }
  if (m_hourlyTimer) {
    m_loop.cancelTimer(m_hourlyTimer);
    m_hourlyTimer = 0;
  }
  if (m_cancelFlag) m_cancelFlag->store(true, std::memory_order_relaxed);
  m_queue.clear();
  m_pendingSet.clear();
}

bool SubscriptionRefresher::busy() const { return m_inFlight || !m_queue.empty(); }

void SubscriptionRefresher::scheduleNextCheck() {
  if (m_hourlyTimer) m_loop.cancelTimer(m_hourlyTimer);
  const nuski::WeakRef<SubscriptionRefresher> self(*this);
  m_hourlyTimer = m_loop.addTimer(60 * 60 * 1000, true, [self] {
    self.invoke([](SubscriptionRefresher &target) { target.refreshNow({}); });
  });
}

void SubscriptionRefresher::refreshNow(const std::string &subscriptionId) {
  if (!subscriptionId.empty()) {
    if (!findSubscription(subscriptionId)) {
      warning.emit("Unknown subscription '" + subscriptionId + "'");
      return;
    }
    enqueueSubscription(subscriptionId);
    pumpNext();
    return;
  }

  const auto now = std::chrono::system_clock::now();
  for (const auto &info : subscriptionCatalog()) {
    if (subscriptionIsDue(info.id, now)) enqueueSubscription(info.id);
  }
  pumpNext();
}

void SubscriptionRefresher::enqueueSubscription(const std::string &subscriptionId) {
  if (subscriptionId.empty() || !m_pendingSet.insert(subscriptionId).second) return;
  m_queue.push_back(subscriptionId);
}

void SubscriptionRefresher::pumpNext() {
  if (m_inFlight || m_queue.empty()) return;
  if (!m_lane) m_lane = std::make_unique<nuski::SerialLane>();

  const std::string subscriptionId = m_queue.front();
  m_queue.pop_front();
  const SubscriptionInfo *info = findSubscription(subscriptionId);
  if (!info) {
    m_pendingSet.erase(subscriptionId);
    pumpNext();
    return;
  }

  m_inFlight = true;
  auto cancelFlag = std::make_shared<std::atomic_bool>(false);
  m_cancelFlag = cancelFlag;

  auto work = [subscriptionId, name = info->name, sourceUrl = info->sourceUrl, cancelFlag]() mutable {
    return refreshSubscriptionOffThread(subscriptionId, name, sourceUrl, cancelFlag);
  };
  auto done = [cancelFlag](SubscriptionRefresher &target, RefreshOutcome outcome) {
    target.m_inFlight = false;
    if (!cancelFlag->load(std::memory_order_relaxed)) {
      target.m_pendingSet.erase(outcome.subscriptionId);
      target.refreshed.emit(outcome.subscriptionId, outcome.success, outcome.reason);
      if (!outcome.warning.empty()) target.warning.emit(outcome.warning);
    }
    if (target.m_cancelFlag == cancelFlag) target.m_cancelFlag.reset();
    target.pumpNext();
  };

  try {
    const nuski::WeakRef<SubscriptionRefresher> self(*this);
    (void)m_lane->submitTo(m_loop, self, std::move(work), std::move(done));
  } catch (const std::exception &error) {
    m_inFlight = false;
    m_pendingSet.erase(subscriptionId);
    if (m_cancelFlag == cancelFlag) m_cancelFlag.reset();
    refreshed.emit(subscriptionId, false, error.what());
    warning.emit("Could not refresh " + info->name + ": " + error.what());
    pumpNext();
  } catch (...) {
    m_inFlight = false;
    m_pendingSet.erase(subscriptionId);
    if (m_cancelFlag == cancelFlag) m_cancelFlag.reset();
    refreshed.emit(subscriptionId, false, "Unexpected refresh error");
    warning.emit("Could not refresh " + info->name + ": Unexpected refresh error");
    pumpNext();
  }
}

JsonObj subscriptionCacheMeta(const std::string &subscriptionId) {
  const SubscriptionRefresher::CacheMeta meta = readMeta(subscriptionId);
  const std::filesystem::path cached = listPath(subscriptionId);
  std::error_code error;
  const bool downloaded = std::filesystem::exists(cached, error);
  std::int64_t cachedBytes = 0;
  if (downloaded) {
    const auto size = std::filesystem::file_size(cached, error);
    if (!error && size <= static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max())) cachedBytes = static_cast<std::int64_t>(size);
  }

  JsonObj object;
  object["downloaded"] = downloaded;
  object["cachedBytes"] = cachedBytes;
  object["digest"] = meta.digest;
  object["ruleCount"] = meta.ruleCount;
  object["fetchedAt"] = meta.fetchedAt;
  object["expiresAt"] = meta.expiresAt;
  return object;
}

} // namespace CyberSnapper
