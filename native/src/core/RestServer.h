#pragma once

#include "core/JsonUtil.h"

#include <nuski/core/signal.h>
#include <nuski/core/weak_ref.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace httplib {
class Server;
}

namespace CyberSnapper {

class RestServer final : public nuski::WeakAnchor {
public:
  using Handler = std::function<JsonObj(const std::string &, const JsonObj &)>;

  RestServer();
  ~RestServer();

  RestServer(const RestServer &) = delete;
  RestServer &operator=(const RestServer &) = delete;

  bool start(std::uint16_t port, const std::string &tokenHashHex, Handler handler,
             std::string *error = nullptr);
  void stop();
  bool isRunning() const;
  std::uint16_t port() const;
  void publishEvent(const JsonObj &event);

  nuski::Signal<std::string> serverError;

private:
  struct EventStream {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<JsonObj> events;
    bool terminal = false;
    bool closed = false;
    std::uint64_t terminalOrder = 0;
  };

  std::unique_ptr<httplib::Server> m_server;
  std::thread m_thread;
  Handler m_handler;
  std::string m_tokenHashHex;
  std::uint16_t m_port = 0;
  std::atomic_bool m_stopping{false};
  mutable std::mutex m_streamsMutex;
  std::unordered_map<std::string, std::shared_ptr<EventStream>> m_streams;
  std::uint64_t m_terminalCounter = 0;

  void configureRoutes();
  std::shared_ptr<EventStream> streamFor(const std::string &jobId);
  void evictTerminalStreamsLocked();
};

} // namespace CyberSnapper
