#include "gui/AgentClient.h"

#include "core/Paths.h"
#include "core/PlatformUtil.h"

#include <nuski/core/process.h>

#include <chrono>
#include <thread>
#include <utility>

namespace CyberSnapper::Gui {

void ensureCurrentAgent() {
  if (Platform::hasEnv("CYBERSNAPPER_NO_AUTOSTART")) return;
  const auto server = Paths::agentServerName();
  const auto ping = blockingRpcCall(server, "agent.ping", {}, 300);
  if (!ping.empty()) {
    const auto version = jsonStr(ping, "version");
    if (version.empty() || version.front() < '0' || version.front() > '9' ||
        Platform::compareVersions(CYBERSNAPPER_VERSION, version) <= 0) return;

    const auto status = blockingRpcCall(server, "agent.status", {}, 1000);
    if (jsonInt(status, "activeJobs", -1) != 0 || jsonInt(status, "queuedJobs", -1) != 0 ||
        jsonBool(status, "browserOperations") || jsonInt(status, "queuedBrowserOperations")) return;
    if (!jsonBool(blockingRpcCall(server, "agent.stop", {{"force", false}}, 1000), "stopping")) return;
    for (int attempt = 0; attempt < 30; ++attempt) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      if (blockingRpcCall(server, "agent.ping", {}, 100).empty()) break;
      if (attempt == 29) return;
    }
  }
  const auto path = Paths::agentExecutable();
  nuski::core::Process::spawnDetached(std::u8string(path.begin(), path.end()));
}

AgentClient::AgentClient(nuski::EventLoop &loop) : m_loop(loop), m_rpc(loop) {
  const auto weak = nuski::WeakRef(*this);
  m_connections.push_back(m_rpc.connected.connect(weak, [](AgentClient &client) { client.connected.emit(); }));
  m_connections.push_back(m_rpc.disconnected.connect(weak, [](AgentClient &client) { client.disconnected.emit(); }));
  m_connections.push_back(m_rpc.connectionError.connect(weak,
      [](AgentClient &client, const std::string &message) { client.connectionError.emit(message); }));
  m_connections.push_back(m_rpc.eventReceived.connect(weak, &AgentClient::injectEvent));
}

AgentClient::~AgentClient() { detachLifetime(); }

void AgentClient::setMockHandler(RpcInvoker handler) {
  if (isConnected()) disconnectFromAgent();
  m_mockHandler = std::move(handler);
}

bool AgentClient::hasMockHandler() const noexcept { return static_cast<bool>(m_mockHandler); }

void AgentClient::connectToAgent(const std::string &serverName) {
  if (isConnected()) return;
  if (m_mockHandler) {
    m_mockConnected = true;
    connected.emit();
  } else {
    m_rpc.connectToAgent(serverName.empty() ? Paths::agentServerName() : serverName);
  }
}

void AgentClient::disconnectFromAgent() {
  if (m_mockConnected) {
    m_mockConnected = false;
    disconnected.emit();
  } else {
    m_rpc.disconnectFromAgent();
  }
}

bool AgentClient::isConnected() const { return m_mockConnected || m_rpc.isConnected(); }

void AgentClient::call(const std::string &method, const JsonObj &params,
                       RpcSuccess onSuccess, RpcError onError) {
  ++m_inFlight;
  const auto weak = nuski::WeakRef(*this);
  auto done = std::make_shared<bool>(false);
  auto success = [weak, done, fn = std::move(onSuccess)](const JsonObj &result) {
    weak.invoke([&](AgentClient &client) {
      if (std::exchange(*done, true)) return;
      --client.m_inFlight;
      if (fn) fn(result);
    });
  };
  auto failure = [weak, done, fn = std::move(onError)](const std::string &message) {
    weak.invoke([&](AgentClient &client) {
      if (std::exchange(*done, true)) return;
      --client.m_inFlight;
      if (fn) fn(message);
      else client.connectionError.emit(message);
    });
  };
  if (m_mockHandler) {
    m_mockHandler(method, params, success, failure);
    return;
  }
  m_rpc.call(method, params, [weak, success, failure](const JsonObj &result, const JsonObj &error) {
    if (!weak.alive()) return;
    if (error.empty()) success(result);
    else failure(jsonStr(error, "message", "Agent request failed"));
  });
}

RpcInvoker AgentClient::makeInvoker() {
  return [weak = nuski::WeakRef(*this)](const std::string &method, const JsonObj &params,
                                       RpcSuccess success, RpcError failure) {
    weak.invoke([&](AgentClient &client) {
      client.call(method, params, std::move(success), std::move(failure));
    });
  };
}

void AgentClient::injectEvent(const std::string &eventName, const JsonObj &data) {
  eventReceived.emit(eventName, data);
}

} // namespace CyberSnapper::Gui
