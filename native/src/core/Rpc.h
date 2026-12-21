#pragma once

#include "core/JsonUtil.h"

#include <nuski/core/event_loop.h>
#include <nuski/core/signal.h>
#include <nuski/core/weak_ref.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace CyberSnapper {

// Encodes a protocol-v1 RPC frame: 4-byte unsigned big-endian length + compact UTF-8 JSON.
// Returns empty string if the serialized JSON exceeds the 16 MiB protocol limit.
std::string encodeRpcFrame(const JsonObj &message);

class RpcServer final : public nuski::WeakAnchor {
public:
  using Handler = std::function<JsonObj(const std::string &, const JsonObj &)>;

  explicit RpcServer(nuski::EventLoop &loop);
  ~RpcServer();

  RpcServer(const RpcServer &) = delete;
  RpcServer &operator=(const RpcServer &) = delete;

  bool listen(const std::string &name, Handler handler, std::string *error = nullptr);
  void close();
  void broadcast(const std::string &event, const JsonObj &data);
  int connectionCount() const;

  nuski::Signal<int> clientCountChanged;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

class RpcClient final : public nuski::WeakAnchor {
public:
  using Callback = std::function<void(const JsonObj &, const JsonObj &)>;

  explicit RpcClient(nuski::EventLoop &loop);
  ~RpcClient();

  RpcClient(const RpcClient &) = delete;
  RpcClient &operator=(const RpcClient &) = delete;

  void connectToAgent(const std::string &serverName);
  bool isConnected() const;
  std::string call(const std::string &method, const JsonObj &params = {}, Callback callback = {});
  void disconnectFromAgent();

  nuski::Signal<> connected;
  nuski::Signal<> disconnected;
  nuski::Signal<std::string> connectionError;
  nuski::Signal<std::string, JsonObj> eventReceived;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

JsonObj blockingRpcCall(const std::string &serverName, const std::string &method,
                        const JsonObj &params, int timeoutMs, std::string *error = nullptr);

} // namespace CyberSnapper
