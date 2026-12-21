#pragma once

#include "core/JsonUtil.h"

#include <nuski/core/event_loop.h>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace CyberSnapper {

// Deadlock-free marshalling gate from worker threads (e.g. cpp-httplib) onto
// the single-owner agent EventLoop thread. Calling close() on shutdown wakes
// all blocked caller threads immediately with HTTP 503 before joining threads.
class LoopCallGate final {
public:
  LoopCallGate(nuski::EventLoop &loop, std::thread::id ownerThread)
      : m_loop(loop), m_ownerThread(ownerThread) {}

  JsonObj call(std::function<JsonObj()> fn,
               std::chrono::milliseconds timeout = std::chrono::milliseconds(15000)) {
    if (std::this_thread::get_id() == m_ownerThread) {
      return fn ? fn() : JsonObj{};
    }

    auto pending = std::make_shared<Pending>();
    {
      std::lock_guard<std::mutex> lk(m_mutex);
      if (!m_accepting) {
        return makeError("agent_stopping", "Background service is stopping", 503);
      }
      pruneLocked();
      m_inFlight.push_back(pending);
    }

    const bool posted = m_loop.post([pending, fn = std::move(fn)]() mutable {
      {
        std::lock_guard<std::mutex> plk(pending->mutex);
        if (pending->done) return;
      }
      JsonObj result;
      try {
        result = fn ? fn() : JsonObj{};
      } catch (const std::exception &ex) {
        result = makeError("internal_error", ex.what(), 500);
      } catch (...) {
        result = makeError("internal_error", "Unhandled exception", 500);
      }
      {
        std::lock_guard<std::mutex> plk(pending->mutex);
        if (pending->done) return;
        pending->result = std::move(result);
        pending->done = true;
      }
      pending->cv.notify_all();
    });

    if (!posted) {
      std::lock_guard<std::mutex> plk(pending->mutex);
      pending->done = true;
      return makeError("agent_stopping", "Background service event loop is unavailable", 503);
    }

    std::unique_lock<std::mutex> plk(pending->mutex);
    if (!pending->cv.wait_for(plk, timeout, [&] { return pending->done; })) {
      pending->done = true;
      return makeError("agent_busy", "Background service timed out handling request", 504);
    }
    return std::move(pending->result);
  }

  void reopen() {
    std::lock_guard<std::mutex> lk(m_mutex);
    m_accepting = true;
  }

  void close() {
    std::vector<std::shared_ptr<Pending>> active;
    {
      std::lock_guard<std::mutex> lk(m_mutex);
      m_accepting = false;
      for (const auto &weak : m_inFlight) {
        if (auto p = weak.lock()) {
          active.push_back(std::move(p));
        }
      }
      m_inFlight.clear();
    }
    for (const auto &pending : active) {
      {
        std::lock_guard<std::mutex> plk(pending->mutex);
        if (pending->done) continue;
        pending->result = makeError("agent_stopping", "Background service is stopping", 503);
        pending->done = true;
      }
      pending->cv.notify_all();
    }
  }

private:
  struct Pending {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    JsonObj result;
  };

  static JsonObj makeError(const std::string &code, const std::string &message, int status) {
    JsonObj err;
    err["code"] = code;
    err["message"] = message;
    err["status"] = status;
    JsonObj wrapper;
    wrapper["_error"] = std::move(err);
    return wrapper;
  }

  void pruneLocked() {
    std::vector<std::weak_ptr<Pending>> live;
    live.reserve(m_inFlight.size());
    for (const auto &w : m_inFlight) {
      if (!w.expired()) live.push_back(w);
    }
    m_inFlight = std::move(live);
  }

  nuski::EventLoop &m_loop;
  std::thread::id m_ownerThread;
  std::mutex m_mutex;
  bool m_accepting = true;
  std::vector<std::weak_ptr<Pending>> m_inFlight;
};

} // namespace CyberSnapper
