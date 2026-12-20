#pragma once

#include "core/JsonUtil.h"

#include <nuski/core/event_loop.h>
#include <nuski/core/signal.h>
#include <nuski/core/thread_pool.h>
#include <nuski/core/weak_ref.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_set>

namespace CyberSnapper {

class SubscriptionRefresher final : public nuski::WeakAnchor {
public:
  struct CacheMeta {
    std::string digest;
    std::string etag;
    std::string lastModified;
    std::int64_t ruleCount = 0;
    std::string fetchedAt;
    std::string expiresAt;
  };

  explicit SubscriptionRefresher(nuski::EventLoop &loop);
  ~SubscriptionRefresher();

  SubscriptionRefresher(const SubscriptionRefresher &) = delete;
  SubscriptionRefresher &operator=(const SubscriptionRefresher &) = delete;

  void start();
  void stop();
  bool busy() const;
  void refreshNow(const std::string &subscriptionId = {});

  nuski::Signal<std::string, bool, std::string> refreshed;
  nuski::Signal<std::string> warning;

private:
  void enqueueSubscription(const std::string &subscriptionId);
  void pumpNext();
  void scheduleNextCheck();

  nuski::EventLoop &m_loop;
  std::unique_ptr<nuski::ThreadPool> m_pool;
  std::unique_ptr<nuski::SerialLane> m_lane;
  nuski::EventLoop::TimerId m_hourlyTimer = 0;
  nuski::EventLoop::TimerId m_initialTimer = 0;
  std::deque<std::string> m_queue;
  std::unordered_set<std::string> m_pendingSet;
  bool m_inFlight = false;
  std::shared_ptr<std::atomic_bool> m_cancelFlag;
};

JsonObj subscriptionCacheMeta(const std::string &subscriptionId);

} // namespace CyberSnapper
