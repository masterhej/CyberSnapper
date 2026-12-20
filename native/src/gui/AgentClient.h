#pragma once

#include "core/JsonUtil.h"
#include "core/Rpc.h"

#include <nuski/core/event_loop.h>
#include <nuski/core/signal.h>
#include <nuski/core/weak_ref.h>

#include <functional>
#include <memory>
#include <string>

namespace CyberSnapper::Gui {

using RpcSuccess = std::function<void(const JsonObj &)>;
using RpcError = std::function<void(const std::string &)>;
using RpcInvoker = std::function<void(const std::string &method, const JsonObj &params,
                                      RpcSuccess onSuccess, RpcError onError)>;

// Ensures a current-version cybersnapper-agent is running before opening the UI.
// Safe to call before starting the GUI event loop.
void ensureCurrentAgent();

// Wraps RpcClient with lifetime-safe callback tracking, in-flight request count,
// and an optional mock handler for headless GUI tests.
class AgentClient final : public nuski::WeakAnchor {
public:
  explicit AgentClient(nuski::EventLoop &loop);
  ~AgentClient();

  AgentClient(const AgentClient &) = delete;
  AgentClient &operator=(const AgentClient &) = delete;

  void setMockHandler(RpcInvoker handler);
  bool hasMockHandler() const noexcept;

  void connectToAgent(const std::string &serverName = {});
  void disconnectFromAgent();
  bool isConnected() const;
  int inFlightCount() const noexcept { return m_inFlight; }

  void call(const std::string &method, const JsonObj &params = {},
            RpcSuccess onSuccess = {}, RpcError onError = {});
  RpcInvoker makeInvoker();

  // Injects a synthetic agent push event (used by tests and mock workflows).
  void injectEvent(const std::string &eventName, const JsonObj &data);

  nuski::Signal<> connected;
  nuski::Signal<> disconnected;
  nuski::Signal<std::string> connectionError;
  nuski::Signal<std::string, JsonObj> eventReceived;

private:
  nuski::EventLoop &m_loop;
  RpcClient m_rpc;
  RpcInvoker m_mockHandler;
  bool m_mockConnected = false;
  int m_inFlight = 0;
  std::vector<nuski::ScopedConnection> m_connections;
};

} // namespace CyberSnapper::Gui
