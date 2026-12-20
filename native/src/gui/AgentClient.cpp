#include "gui/AgentClient.h"

namespace CyberSnapper::Gui {

void ensureCurrentAgent() {}

AgentClient::AgentClient(nuski::EventLoop &loop) : m_loop(loop), m_rpc(loop) {}
AgentClient::~AgentClient() = default;
void AgentClient::setMockHandler(RpcInvoker handler) { m_mockHandler = std::move(handler); }
bool AgentClient::hasMockHandler() const noexcept { return static_cast<bool>(m_mockHandler); }
void AgentClient::connectToAgent(const std::string &) {}
void AgentClient::disconnectFromAgent() {}
bool AgentClient::isConnected() const { return m_mockConnected || m_rpc.isConnected(); }
void AgentClient::call(const std::string &, const JsonObj &, RpcSuccess, RpcError) {}
RpcInvoker AgentClient::makeInvoker() { return {}; }
void AgentClient::injectEvent(const std::string &eventName, const JsonObj &data) {
  eventReceived.emit(eventName, data);
}

} // namespace CyberSnapper::Gui
