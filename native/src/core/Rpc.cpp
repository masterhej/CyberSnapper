#include "core/Rpc.h"

#include "core/Models.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cstring>
#include <deque>
#include <filesystem>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#else
#include <nuski/core/file_lock.h>

#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace CyberSnapper {
namespace {

using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;
using namespace std::chrono_literals;

constexpr std::size_t kMaxFrame = 16 * 1024 * 1024;
constexpr std::size_t kMaxQueued = 32 * 1024 * 1024;
constexpr std::size_t kChunk = 64 * 1024;
constexpr auto kConnectTimeout = 250ms;
constexpr auto kInvalidFrame = "Invalid or oversized RPC frame";
constexpr auto kTimeout = "Timed out waiting for CyberSnapper agent";
constexpr auto kDisconnected = "CyberSnapper agent disconnected";

int remainingMs(Deadline deadline) {
  const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
  return static_cast<int>(std::clamp<std::int64_t>(left.count(), 0, INT_MAX));
}

JsonObj rpcError(const std::string &code, const std::string &message) {
  return {{"code", code}, {"message", message}};
}

std::string requestFrame(const std::string &id, const std::string &method, const JsonObj &params) {
  return encodeRpcFrame({{"v", 1}, {"id", id}, {"method", method}, {"params", params}});
}

// Consume each chunk by advancing a view. Only an incomplete frame survives
// between reads, and a partial header never causes a payload allocation.
class Decoder {
public:
  std::optional<JsonObj> next(std::string_view &input, std::string &error) {
    while (m_headerBytes < 4 && !input.empty()) {
      m_size = (m_size << 8) | static_cast<unsigned char>(input.front());
      ++m_headerBytes;
      input.remove_prefix(1);
    }
    if (m_headerBytes < 4) return {};
    if (!m_size || m_size > kMaxFrame) {
      error = "Invalid RPC frame length: " + std::to_string(m_size);
      return {};
    }

    const auto count = std::min(input.size(), m_size - m_payload.size());
    m_payload.append(input.data(), count);
    input.remove_prefix(count);
    if (m_payload.size() != m_size) return {};

    auto message = jsonParseObj(m_payload, &error);
    m_payload.clear();
    if (m_payload.capacity() > kChunk) std::string{}.swap(m_payload);
    m_size = m_headerBytes = 0;
    if (!message) error = "Invalid RPC JSON: " + error;
    return message;
  }

private:
  unsigned m_headerBytes = 0;
  std::uint32_t m_size = 0;
  std::string m_payload;
};

#ifdef _WIN32
using Handle = HANDLE;
const Handle kInvalid = INVALID_HANDLE_VALUE;
#else
using Handle = int;
constexpr Handle kInvalid = -1;
#endif

class Endpoint {
public:
  explicit Endpoint(Handle handle = kInvalid) : m_handle(handle) {}
  ~Endpoint() { reset(); }
  Endpoint(const Endpoint &) = delete;
  Endpoint &operator=(const Endpoint &) = delete;
  Endpoint(Endpoint &&other) noexcept : m_handle(std::exchange(other.m_handle, kInvalid)) {}
  Endpoint &operator=(Endpoint &&other) noexcept {
    reset();
    m_handle = std::exchange(other.m_handle, kInvalid);
    return *this;
  }

  Handle get() const { return m_handle; }
  explicit operator bool() const { return m_handle != kInvalid; }
  void reset() {
    if (!*this) return;
#ifdef _WIN32
    CloseHandle(m_handle);
#else
    ::close(m_handle);
#endif
    m_handle = kInvalid;
  }

private:
  Handle m_handle;
};

#ifndef _WIN32

std::system_error socketError(const char *operation, int code = errno) {
  return std::system_error(code, std::generic_category(), operation);
}

sockaddr_un socketAddress(const std::string &name) {
  if (name.empty() || name.find('\0') != std::string::npos)
    throw std::invalid_argument("Invalid RPC socket name");
  std::string path = name;
  if (name.find('/') == std::string::npos)
    path = "/tmp/cybersnapper-" + std::to_string(geteuid()) + "/" + name;

  sockaddr_un address{};
  if (path.size() >= sizeof(address.sun_path))
    throw std::invalid_argument("RPC socket path is too long");
  address.sun_family = AF_UNIX;
#ifdef __APPLE__
  address.sun_len = sizeof(address);
#endif
  std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
  return address;
}

void prepareDirectory(const std::filesystem::path &dir) {
  if (dir.has_parent_path()) std::filesystem::create_directories(dir.parent_path());
  if (::mkdir(dir.c_str(), 0700) < 0 && errno != EEXIST) throw socketError("mkdir");
  Endpoint fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
  struct stat info{};
  if (!fd || ::fstat(fd.get(), &info) < 0) throw socketError("open RPC directory");
  if (info.st_uid != geteuid() || (info.st_mode & 0022))
    throw std::runtime_error("RPC directory must be owned and writable only by the current user");
  if ((info.st_mode & 0077) == 0) return;
  // Never change permissions on an unrelated, populated directory supplied
  // through a server-name override.
  if (!std::filesystem::is_empty(dir) || std::filesystem::equivalent(dir, "."))
    throw std::runtime_error("RPC requires a private runtime directory");
  if (::fchmod(fd.get(), 0700) < 0) throw socketError("chmod RPC directory");
}

bool configureSocket(int fd) {
  const int flags = ::fcntl(fd, F_GETFL);
  if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
      ::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) return false;
#ifdef SO_NOSIGPIPE
  const int enabled = 1;
  if (::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) < 0) return false;
#endif
  return true;
}

Endpoint makeSocket() {
#ifdef __linux__
  Endpoint socket(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
#else
  Endpoint socket(::socket(AF_UNIX, SOCK_STREAM, 0));
#endif
  if (!socket || !configureSocket(socket.get())) throw socketError("create RPC socket");
  return socket;
}

bool sameUser(int fd) {
#ifdef __linux__
  ucred credentials{};
  socklen_t length = sizeof(credentials);
  return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) == 0 &&
         length == sizeof(credentials) && credentials.uid == geteuid();
#else
  uid_t uid;
  gid_t gid;
  return ::getpeereid(fd, &uid, &gid) == 0 && uid == geteuid();
#endif
}

ssize_t sendBytes(int fd, const char *bytes, std::size_t count) {
#ifdef MSG_NOSIGNAL
  return ::send(fd, bytes, count, MSG_NOSIGNAL);
#else
  return ::send(fd, bytes, count, 0);
#endif
}

void waitForSocket(int fd, short events, Deadline deadline) {
  pollfd descriptor{fd, events, 0};
  for (;;) {
    const int result = ::poll(&descriptor, 1, remainingMs(deadline));
    if (result > 0) return; // Let the I/O operation report hangup or error.
    if (result < 0 && errno != EINTR) throw socketError("poll");
    if (!result || Clock::now() >= deadline) throw std::runtime_error(kTimeout);
  }
}

void connectSocket(int fd, const sockaddr_un &address, Deadline deadline) {
  for (;;) {
    if (Clock::now() >= deadline) throw std::runtime_error(kTimeout);
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0) return;
    const int code = errno;
    if (code == EISCONN) return;
    if (code == EINTR) continue;
    if (code == EINPROGRESS || code == EALREADY) break;
#ifdef __linux__
    // A full AF_UNIX backlog leaves no pending connect to poll for completion.
    if (code == EAGAIN) {
      if (::poll(nullptr, 0, std::min(10, remainingMs(deadline))) < 0 && errno != EINTR)
        throw socketError("poll");
      continue;
    }
#endif
    throw socketError("connect", code);
  }
  waitForSocket(fd, POLLOUT, deadline);
  int status = 0;
  socklen_t length = sizeof(status);
  while (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &status, &length) < 0) {
    if (errno != EINTR) throw socketError("getsockopt");
    if (Clock::now() >= deadline) throw std::runtime_error(kTimeout);
  }
  if (status) throw socketError("connect", status);
}

Endpoint connectEndpoint(const std::string &name, Deadline deadline) {
  const auto address = socketAddress(name);
  auto socket = makeSocket();
  connectSocket(socket.get(), address, deadline);
  if (!sameUser(socket.get())) throw std::runtime_error("RPC server user mismatch");
  return socket;
}

bool sameSocket(const char *path, const struct stat &original) {
  struct stat current{};
  return ::lstat(path, &current) == 0 && S_ISSOCK(current.st_mode) &&
         current.st_dev == original.st_dev && current.st_ino == original.st_ino;
}

void clearStaleSocket(const sockaddr_un &address) {
  struct stat info{};
  if (::lstat(address.sun_path, &info) < 0) {
    if (errno == ENOENT) return;
    throw socketError("stat RPC socket");
  }
  if (!S_ISSOCK(info.st_mode) || info.st_uid != geteuid())
    throw std::runtime_error("Refusing to replace existing RPC path");

  auto probe = makeSocket();
  try {
    connectSocket(probe.get(), address, Clock::now() + 250ms);
  } catch (const std::system_error &error) {
    if (error.code().value() != ECONNREFUSED) throw;
    if (!sameSocket(address.sun_path, info)) throw std::runtime_error("RPC socket changed");
    if (::unlink(address.sun_path) < 0) throw socketError("unlink stale RPC socket");
    return;
  }
  throw std::runtime_error("A CyberSnapper agent is already listening");
}

std::size_t transfer(int fd, bool writing, char *bytes, std::size_t count, Deadline deadline) {
  for (;;) {
    if (Clock::now() >= deadline) throw std::runtime_error(kTimeout);
    const auto n = writing ? sendBytes(fd, bytes, count) : ::recv(fd, bytes, count, 0);
    if (n > 0) return static_cast<std::size_t>(n);
    if (!n) throw std::runtime_error(kDisconnected);
    if (errno == EINTR) continue;
    if (errno != EAGAIN && errno != EWOULDBLOCK) throw socketError(writing ? "send" : "recv");
    waitForSocket(fd, writing ? POLLOUT : POLLIN, deadline);
  }
}

#else

std::system_error pipeError(const char *operation, DWORD code = GetLastError()) {
  return std::system_error(static_cast<int>(code), std::system_category(), operation);
}

std::wstring pipeName(const std::string &name) {
  if (name.empty() || name.find('\0') != std::string::npos)
    throw std::invalid_argument("Invalid RPC pipe name");
  const auto wide = std::filesystem::path(std::u8string(name.begin(), name.end())).wstring();
  const std::wstring prefix = LR"(\\.\pipe\)";
  return wide.starts_with(prefix) ? wide : prefix + wide;
}

class CurrentUser {
public:
  CurrentUser() {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) throw pipeError("OpenProcessToken");
    Endpoint owner(token);
    DWORD length = 0;
    if (!GetTokenInformation(token, TokenUser, m_user, sizeof(m_user), &length))
      throw pipeError("GetTokenInformation");
  }

  PSID sid() { return reinterpret_cast<TOKEN_USER *>(m_user)->User.Sid; }

private:
  alignas(TOKEN_USER) BYTE m_user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
};

Endpoint createPipe(const std::wstring &name, bool first) {
  CurrentUser user;
  SECURITY_DESCRIPTOR descriptor{};
  alignas(ACL) BYTE storage[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE]{};
  auto *acl = reinterpret_cast<ACL *>(storage);
  if (!InitializeAcl(acl, sizeof(storage), ACL_REVISION) ||
      !AddAccessAllowedAce(acl, ACL_REVISION, FILE_ALL_ACCESS, user.sid()) ||
      !InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
      !SetSecurityDescriptorOwner(&descriptor, user.sid(), FALSE) ||
      !SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE))
    throw pipeError("RPC pipe security descriptor");

  SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
  const DWORD flags = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
                      (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
  Endpoint pipe(CreateNamedPipeW(name.c_str(), flags,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                PIPE_UNLIMITED_INSTANCES, kChunk, kChunk, 0, &security));
  if (!pipe) throw pipeError("CreateNamedPipe");
  return pipe;
}

Endpoint connectEndpoint(const std::string &name, Deadline deadline) {
  const auto path = pipeName(name);
  for (;;) {
    Endpoint pipe(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | READ_CONTROL, 0, nullptr,
                              OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT |
                              SECURITY_IDENTIFICATION, nullptr));
    if (pipe) {
      CurrentUser user;
      PSID owner = nullptr;
      PSECURITY_DESCRIPTOR descriptor = nullptr;
      const DWORD status = GetSecurityInfo(pipe.get(), SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION,
                                           &owner, nullptr, nullptr, nullptr, &descriptor);
      if (status != ERROR_SUCCESS) throw pipeError("GetSecurityInfo", status);
      const bool matches = owner && EqualSid(user.sid(), owner);
      LocalFree(descriptor);
      if (!matches) throw std::runtime_error("RPC server user mismatch");
      return pipe;
    }
    if (GetLastError() != ERROR_PIPE_BUSY) throw pipeError("CreateFile");
    const int left = remainingMs(deadline);
    if (!left) throw std::runtime_error(kTimeout);
    if (!WaitNamedPipeW(path.c_str(), left)) {
      if (GetLastError() == ERROR_SEM_TIMEOUT) throw std::runtime_error(kTimeout);
      throw pipeError("WaitNamedPipe");
    }
  }
}

// Keep the OVERLAPPED and its buffer alive until cancellation completes.
struct PipeOperation {
  OVERLAPPED io{};
  HANDLE wait = nullptr;
  std::function<void()> notify;
  bool pending = false;

  PipeOperation() {
    io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!io.hEvent) throw pipeError("CreateEvent");
  }
  PipeOperation(const PipeOperation &) = delete;
  PipeOperation &operator=(const PipeOperation &) = delete;
  ~PipeOperation() { CloseHandle(io.hEvent); }

  void prepare() {
    const auto event = io.hEvent;
    io = {};
    io.hEvent = event;
    ResetEvent(event);
  }

  static void CALLBACK ready(void *context, BOOLEAN) {
    static_cast<PipeOperation *>(context)->notify();
  }

  DWORD watch(nuski::EventLoop &loop, DWORD status, nuski::EventLoop::Callback callback) {
    if (status == ERROR_SUCCESS)
      return loop.post(std::move(callback)) ? ERROR_SUCCESS : ERROR_OPERATION_ABORTED;
    if (status != ERROR_IO_PENDING) return status;
    pending = true;
    notify = [poster = loop.poster(), callback = std::move(callback)] { poster.post(callback); };
    if (!RegisterWaitForSingleObject(&wait, io.hEvent, ready, this, INFINITE, WT_EXECUTEONLYONCE))
      return GetLastError();
    return ERROR_SUCCESS;
  }

  void unwatch() {
    if (wait) UnregisterWaitEx(std::exchange(wait, nullptr), INVALID_HANDLE_VALUE);
    notify = {};
  }

  bool finish(HANDLE pipe, DWORD &count) {
    unwatch();
    pending = false;
    return GetOverlappedResult(pipe, &io, &count, FALSE) != FALSE;
  }

  void cancel(HANDLE pipe) {
    unwatch();
    if (pending) {
      CancelIoEx(pipe, &io);
      DWORD ignored;
      GetOverlappedResult(pipe, &io, &ignored, TRUE);
      pending = false;
    }
  }
};

std::size_t transfer(HANDLE pipe, bool writing, char *bytes, std::size_t count, Deadline deadline) {
  if (Clock::now() >= deadline) throw std::runtime_error(kTimeout);
  PipeOperation operation;
  const DWORD size = static_cast<DWORD>(count);
  const BOOL completed = writing ? WriteFile(pipe, bytes, size, nullptr, &operation.io)
                                 : ReadFile(pipe, bytes, size, nullptr, &operation.io);
  if (!completed) {
    if (GetLastError() != ERROR_IO_PENDING) throw pipeError(writing ? "WriteFile" : "ReadFile");
    operation.pending = true;
    const DWORD result = WaitForSingleObject(operation.io.hEvent, remainingMs(deadline));
    if (result != WAIT_OBJECT_0) {
      const DWORD code = GetLastError();
      operation.cancel(pipe);
      if (result == WAIT_TIMEOUT) throw std::runtime_error(kTimeout);
      throw pipeError("WaitForSingleObject", code);
    }
  }
  DWORD done = 0;
  if (!operation.finish(pipe, done)) throw pipeError("GetOverlappedResult");
  if (!done) throw std::runtime_error(kDisconnected);
  return done;
}

#endif

class Listener : public std::enable_shared_from_this<Listener> {
public:
  Listener(nuski::EventLoop &loop, std::function<void(Endpoint)> accept)
      : m_loop(loop), m_accept(std::move(accept)) {}
  ~Listener() { stop(); }

#ifndef _WIN32
  void start(const std::string &name) {
    const auto address = socketAddress(name);
    const std::filesystem::path path(address.sun_path);
    prepareDirectory(path.parent_path());
    m_lock = std::make_unique<nuski::core::FileLock>(path.string() + ".lock");
    std::string error;
    if (!m_lock->tryLock(&error)) throw std::runtime_error("Cannot lock RPC socket: " + error);
    clearStaleSocket(address);

    m_socket = makeSocket();
    if (::bind(m_socket.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) < 0)
      throw socketError("bind");
    if (::lstat(address.sun_path, &m_bound) < 0) throw socketError("stat bound RPC socket");
    m_path = address.sun_path;
    if (::chmod(m_path.c_str(), 0600) < 0) throw socketError("chmod RPC socket");
    if (::listen(m_socket.get(), SOMAXCONN) < 0) throw socketError("listen");
    m_watch = m_loop.addReadinessWatch(m_socket.get(), nuski::ReadinessMask::Readable,
                                      [weak = weak_from_this()] {
      if (auto self = weak.lock()) self->acceptReady();
    });
  }

  void stop() {
    if (m_watch) m_loop.removeFdWatch(std::exchange(m_watch, 0));
    m_socket.reset();
    if (!m_path.empty() && sameSocket(m_path.c_str(), m_bound)) ::unlink(m_path.c_str());
    m_path.clear();
    m_lock.reset();
  }

private:
  void acceptReady() {
    while (m_socket) {
#ifdef __linux__
      Endpoint peer(::accept4(m_socket.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
#else
      Endpoint peer(::accept(m_socket.get(), nullptr, nullptr));
#endif
      if (!peer) {
        if (errno == EINTR || errno == ECONNABORTED) continue;
        return;
      }
      if (configureSocket(peer.get()) && sameUser(peer.get())) m_accept(std::move(peer));
    }
  }

  std::unique_ptr<nuski::core::FileLock> m_lock;
  std::string m_path;
  struct stat m_bound{};
  nuski::EventLoop::FdWatchId m_watch = 0;
#else
  void start(const std::string &name) {
    m_name = pipeName(name);
    arm(true);
  }

  void stop() {
    if (m_retry) m_loop.cancelTimer(std::exchange(m_retry, 0));
    m_connect.cancel(m_socket.get());
    m_socket.reset();
  }

private:
  void arm(bool first) {
    m_socket = createPipe(m_name, first);
    m_connect.prepare();
    DWORD status = ConnectNamedPipe(m_socket.get(), &m_connect.io) ? ERROR_SUCCESS : GetLastError();
    if (status == ERROR_PIPE_CONNECTED) status = ERROR_SUCCESS;
    const bool immediate = status == ERROR_SUCCESS;
    const DWORD error = m_connect.watch(m_loop, status, [weak = weak_from_this(), immediate] {
      if (auto self = weak.lock(); self && self->m_socket) self->acceptReady(immediate);
    });
    if (error != ERROR_SUCCESS) throw pipeError("ConnectNamedPipe", error);
  }

  void rearm() {
    try {
      arm(false);
    } catch (const std::system_error &) {
      // A client can close its handle between pipe creation and ConnectNamedPipe.
      stop();
      m_retry = m_loop.addTimer(50, false, [weak = weak_from_this()] {
        if (auto self = weak.lock(); self && self->m_retry) {
          self->m_retry = 0;
          self->rearm();
        }
      });
    }
  }

  void acceptReady(bool immediate) {
    DWORD ignored = 0;
    const bool connected = immediate || m_connect.finish(m_socket.get(), ignored);
    Endpoint peer(std::move(m_socket));
    rearm();
    if (connected) m_accept(std::move(peer));
  }

  std::wstring m_name;
  PipeOperation m_connect;
  nuski::EventLoop::TimerId m_retry = 0;
#endif
  nuski::EventLoop &m_loop;
  std::function<void(Endpoint)> m_accept;
  Endpoint m_socket;
};

class Peer : public std::enable_shared_from_this<Peer> {
public:
  Peer(nuski::EventLoop &loop, Endpoint socket) : m_loop(loop), m_socket(std::move(socket)) {}
  ~Peer() { stop(); }

  std::function<void(Peer &, const JsonObj &)> received;
  std::function<void(Peer &, std::string)> disconnected;

  bool active() const { return static_cast<bool>(m_socket); }

  void start() {
#ifdef _WIN32
    readNext();
#else
    m_read = m_loop.addReadinessWatch(m_socket.get(), nuski::ReadinessMask::Readable,
                                     [weak = weak_from_this()] {
      if (auto self = weak.lock()) self->readReady();
    });
#endif
  }

  void stop() {
    if (!m_socket) return;
#ifdef _WIN32
    m_read.cancel(m_socket.get());
    m_write.cancel(m_socket.get());
#else
    if (m_read) m_loop.removeFdWatch(std::exchange(m_read, 0));
    if (m_write) m_loop.removeFdWatch(std::exchange(m_write, 0));
#endif
    m_socket.reset();
    m_tx.clear();
  }

  void fail(std::string message) {
    if (!m_socket) return;
    stop();
    disconnected(*this, std::move(message));
  }

  void send(const std::string &frame) {
    if (!m_socket || frame.empty()) return;
    if (frame.size() > kMaxQueued - m_queued) return fail("RPC send queue limit exceeded");
    const bool idle = m_tx.empty();
    m_tx.push_back(frame);
    m_queued += frame.size();
    if (idle) writeNext();
  }

private:
  void consume(std::string_view input) {
    while (m_socket && !input.empty()) {
      std::string error;
      auto message = m_decoder.next(input, error);
      if (!message) {
        if (!error.empty()) fail(std::move(error));
        return;
      }
      received(*this, *message);
    }
  }

  void advance(std::size_t bytes) {
    m_queued -= bytes;
    m_offset += bytes;
    if (m_offset == m_tx.front().size()) {
      m_tx.pop_front();
      m_offset = 0;
    }
  }

#ifndef _WIN32
  void readReady() {
    std::array<char, kChunk> buffer;
    // Bound work per dispatch even if the sender never stops writing.
    for (int i = 0; i < 16 && m_socket; ++i) {
      const auto n = ::recv(m_socket.get(), buffer.data(), buffer.size(), 0);
      if (n > 0) consume({buffer.data(), static_cast<std::size_t>(n)});
      else if (!n) return fail({});
      else if (errno == EAGAIN || errno == EWOULDBLOCK) return;
      else if (errno != EINTR) return fail(socketError("recv").what());
    }
  }

  void writeNext() {
    while (m_socket && !m_tx.empty()) {
      const auto &frame = m_tx.front();
      const auto n = sendBytes(m_socket.get(), frame.data() + m_offset, frame.size() - m_offset);
      if (n > 0) {
        advance(static_cast<std::size_t>(n));
        continue;
      }
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        if (!m_write) {
          m_write = m_loop.addReadinessWatch(m_socket.get(), nuski::ReadinessMask::Writable,
                                             [weak = weak_from_this()] {
            if (auto self = weak.lock()) self->writeNext();
          });
        }
        return;
      }
      return fail(n ? socketError("send").what() : kDisconnected);
    }
    if (m_write) m_loop.removeFdWatch(std::exchange(m_write, 0));
  }

  nuski::EventLoop::FdWatchId m_read = 0;
  nuski::EventLoop::FdWatchId m_write = 0;
#else
  void failPipe(const char *operation, DWORD code) {
    if (code == ERROR_BROKEN_PIPE || code == ERROR_PIPE_NOT_CONNECTED ||
        code == ERROR_NO_DATA || code == ERROR_HANDLE_EOF)
      return fail({});
    fail(pipeError(operation, code).what());
  }

  void readNext() {
    m_read.prepare();
    const BOOL done = ReadFile(m_socket.get(), m_buffer.data(), kChunk, nullptr, &m_read.io);
    const DWORD status = done ? ERROR_SUCCESS : GetLastError();
    const DWORD error = m_read.watch(m_loop, status, [weak = weak_from_this()] {
      if (auto self = weak.lock(); self && self->m_socket) {
        DWORD count = 0;
        if (!self->m_read.finish(self->m_socket.get(), count))
          return self->failPipe("ReadFile", GetLastError());
        if (!count) return self->fail({});
        self->consume({self->m_buffer.data(), count});
        if (self->m_socket) self->readNext();
      }
    });
    if (error != ERROR_SUCCESS) failPipe("ReadFile", error);
  }

  void writeNext() {
    m_write.prepare();
    const auto &frame = m_tx.front();
    const BOOL done = WriteFile(m_socket.get(), frame.data() + m_offset,
                                static_cast<DWORD>(frame.size() - m_offset), nullptr, &m_write.io);
    const DWORD status = done ? ERROR_SUCCESS : GetLastError();
    const DWORD error = m_write.watch(m_loop, status, [weak = weak_from_this()] {
      if (auto self = weak.lock(); self && self->m_socket) {
        DWORD count = 0;
        if (!self->m_write.finish(self->m_socket.get(), count))
          return self->failPipe("WriteFile", GetLastError());
        if (!count) return self->fail({});
        self->advance(count);
        if (!self->m_tx.empty()) self->writeNext();
      }
    });
    if (error != ERROR_SUCCESS) failPipe("WriteFile", error);
  }

  PipeOperation m_read;
  PipeOperation m_write;
  std::array<char, kChunk> m_buffer;
#endif
  nuski::EventLoop &m_loop;
  Endpoint m_socket;
  Decoder m_decoder;
  std::deque<std::string> m_tx;
  std::size_t m_offset = 0;
  std::size_t m_queued = 0;
};

void retire(nuski::EventLoop &loop, std::shared_ptr<Peer> peer) {
  peer->stop();
  loop.post([peer = std::move(peer)] {});
}

} // namespace

std::string encodeRpcFrame(const JsonObj &message) {
  std::string payload;
  try {
    payload = jsonCompact(message);
  } catch (const std::invalid_argument &) {
    return {};
  }
  if (payload.empty() || payload.size() > kMaxFrame) return {};
  const auto size = static_cast<std::uint32_t>(payload.size());
  std::string frame(4, '\0');
  frame.reserve(4 + size);
  for (unsigned i = 0; i < 4; ++i)
    frame[i] = static_cast<char>((size >> (24 - 8 * i)) & 0xff);
  frame.append(payload);
  return frame;
}

struct RpcServer::Impl {
  RpcServer &owner;
  nuski::EventLoop &loop;
  std::shared_ptr<Listener> listener;
  std::shared_ptr<Handler> handler;
  std::vector<std::shared_ptr<Peer>> peers;

  Impl(RpcServer &owner, nuski::EventLoop &loop) : owner(owner), loop(loop) {}

  void accept(Endpoint socket) {
    auto peer = std::make_shared<Peer>(loop, std::move(socket));
    peer->received = [dispatch = handler](Peer &peer, const JsonObj &request) {
      const auto id = jsonStr(request, "id");
      const auto method = jsonStr(request, "method");
      JsonObj response{{"v", 1}, {"id", id}};
      if (jsonDouble(request, "v") != 1 || id.empty() || method.empty()) {
        response["error"] = rpcError("invalid_request", "RPC v1 requires id and method");
      } else {
        try {
          auto result = *dispatch ? (*dispatch)(method, jsonObj(request, "params")) : JsonObj{};
          if (auto it = result.find("_error"); it != result.end())
            response["error"] = std::move(it->second);
          else
            response["result"] = std::move(result);
        } catch (const std::exception &exception) {
          response["error"] = rpcError("internal_error", exception.what());
        }
      }
      auto frame = encodeRpcFrame(response);
      if (frame.empty()) {
        response.erase("result");
        response["error"] = rpcError("internal_error", kInvalidFrame);
        frame = encodeRpcFrame(response);
      }
      peer.send(frame);
    };
    peer->disconnected = [this](Peer &dead, std::string) {
      const auto it = std::find_if(peers.begin(), peers.end(), [&](const auto &p) {
        return p.get() == &dead;
      });
      if (it == peers.end()) return;
      auto removed = std::move(*it);
      peers.erase(it);
      retire(loop, std::move(removed));
      owner.clientCountChanged.emit(owner.connectionCount());
    };
    peers.push_back(peer);
    peer->start();
    if (peer->active()) owner.clientCountChanged.emit(owner.connectionCount());
  }

  void stop() {
    if (listener) listener->stop();
    listener.reset();
    handler.reset();
    for (auto &peer : peers) retire(loop, std::move(peer));
    peers.clear();
  }
};

RpcServer::RpcServer(nuski::EventLoop &loop) : m_impl(std::make_unique<Impl>(*this, loop)) {}

RpcServer::~RpcServer() {
  detachLifetime();
  m_impl->stop();
}

bool RpcServer::listen(const std::string &name, Handler handler, std::string *error) {
  if (error) error->clear();
  if (m_impl->listener) {
    if (error) *error = "RPC server is already listening";
    return false;
  }
  try {
    auto listener = std::make_shared<Listener>(m_impl->loop, [this](Endpoint socket) {
      m_impl->accept(std::move(socket));
    });
    listener->start(name);
    m_impl->handler = std::make_shared<Handler>(std::move(handler));
    m_impl->listener = std::move(listener);
    return true;
  } catch (const std::exception &exception) {
    if (error) *error = exception.what();
    return false;
  }
}

void RpcServer::close() {
  const bool changed = !m_impl->peers.empty();
  m_impl->stop();
  if (changed) clientCountChanged.emit(0);
}

void RpcServer::broadcast(const std::string &event, const JsonObj &data) {
  const auto frame = encodeRpcFrame({{"v", 1}, {"event", event}, {"data", data}});
  if (frame.empty()) return;
  const auto peers = m_impl->peers; // A stalled peer may be removed during send.
  for (const auto &peer : peers) peer->send(frame);
}

int RpcServer::connectionCount() const { return static_cast<int>(m_impl->peers.size()); }

struct RpcClient::Impl {
  RpcClient &owner;
  nuski::EventLoop &loop;
  std::shared_ptr<Peer> peer;
  std::unordered_map<std::string, Callback> pending;
  std::uint64_t generation = 0;

  Impl(RpcClient &owner, nuski::EventLoop &loop) : owner(owner), loop(loop) {}

  void finish(const std::string &reason) {
    const auto finished = generation;
    const bool wasConnected = static_cast<bool>(peer);
    if (peer) retire(loop, std::move(peer));
    const auto callbacks = std::exchange(pending, {});
    const auto error = rpcError("disconnected", reason.empty() ? kDisconnected : reason);
    const nuski::WeakRef<RpcClient> weak(owner);
    for (const auto &[id, callback] : callbacks) callback({}, error);
    // A pending callback or the error signal itself may start a new connection.
    if (!reason.empty()) weak.invoke([&](RpcClient &client) {
      if (client.m_impl->generation == finished) client.connectionError.emit(reason);
    });
    if (wasConnected) weak.invoke([finished](RpcClient &client) {
      if (client.m_impl->generation == finished) client.disconnected.emit();
    });
  }

  void receive(const JsonObj &message) {
    if (jsonDouble(message, "v") != 1) return peer->fail("Invalid RPC response version");
    if (jsonHas(message, "event")) {
      owner.eventReceived.emit(jsonStr(message, "event"), jsonObj(message, "data"));
      return;
    }
    const auto id = jsonStr(message, "id");
    if (id.empty() || jsonHas(message, "result") == jsonHas(message, "error"))
      return peer->fail("Invalid RPC response");
    auto entry = pending.extract(id);
    if (entry) entry.mapped()(jsonObj(message, "result"), jsonObj(message, "error"));
  }
};

RpcClient::RpcClient(nuski::EventLoop &loop) : m_impl(std::make_unique<Impl>(*this, loop)) {}

RpcClient::~RpcClient() {
  detachLifetime();
  if (m_impl->peer) retire(m_impl->loop, std::move(m_impl->peer));
}

void RpcClient::connectToAgent(const std::string &serverName) {
  const nuski::WeakRef<RpcClient> weak(*this);
  const auto attempt = ++m_impl->generation;
  if (isConnected()) disconnectFromAgent();
  if (!weak.alive() || m_impl->generation != attempt) return;
  std::shared_ptr<Peer> peer;
  try {
    auto socket = connectEndpoint(serverName, Clock::now() + kConnectTimeout);
    peer = std::make_shared<Peer>(m_impl->loop, std::move(socket));
    peer->received = [this](Peer &, const JsonObj &message) { m_impl->receive(message); };
    peer->disconnected = [this](Peer &, std::string reason) {
      // A synchronous EOF on the first pipe read is a failed connection attempt.
      if (!m_impl->peer && reason.empty()) return m_impl->finish(kDisconnected);
      m_impl->finish(reason);
    };
    peer->start();
  } catch (const std::exception &exception) {
    if (peer && !peer->active()) throw; // The failure callback already ran.
    m_impl->finish(exception.what());
    return;
  }
  if (!peer->active() || !weak.alive() || m_impl->generation != attempt) return;
  m_impl->peer = std::move(peer);
  connected.emit();
}

bool RpcClient::isConnected() const { return static_cast<bool>(m_impl->peer); }

std::string RpcClient::call(const std::string &method, const JsonObj &params, Callback callback) {
  const auto id = newId();
  const auto peer = m_impl->peer;
  if (!peer) {
    if (callback) callback({}, rpcError("disconnected", kDisconnected));
    return id;
  }
  const auto frame = requestFrame(id, method, params);
  if (frame.empty()) {
    if (callback) callback({}, rpcError("invalid_request", kInvalidFrame));
    return id;
  }
  if (callback) m_impl->pending.emplace(id, std::move(callback));
  peer->send(frame);
  return id;
}

void RpcClient::disconnectFromAgent() {
  if (isConnected()) m_impl->finish({});
}

JsonObj blockingRpcCall(const std::string &serverName, const std::string &method,
                        const JsonObj &params, int timeoutMs, std::string *error) {
  if (error) error->clear();
  const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
  try {
    const auto id = newId();
    auto frame = requestFrame(id, method, params);
    if (frame.empty()) throw std::runtime_error(kInvalidFrame);
    auto socket = connectEndpoint(serverName, deadline);
    for (std::size_t offset = 0; offset < frame.size();) {
      offset += transfer(socket.get(), true, frame.data() + offset, frame.size() - offset, deadline);
    }

    Decoder decoder;
    std::array<char, kChunk> buffer;
    for (;;) {
      const auto count = transfer(socket.get(), false, buffer.data(), buffer.size(), deadline);
      std::string_view input(buffer.data(), count);
      // transfer checks the deadline before the next read. Drain this chunk first.
      while (!input.empty()) {
        std::string frameError;
        auto response = decoder.next(input, frameError);
        if (!response) {
          if (!frameError.empty()) throw std::runtime_error(frameError);
          break;
        }
        if (jsonDouble(*response, "v") != 1) throw std::runtime_error("Invalid RPC response version");
        if (jsonHas(*response, "event") || jsonStr(*response, "id") != id) continue;
        if (jsonHas(*response, "error")) {
          if (error) *error = jsonStr(jsonObj(*response, "error"), "message", "RPC error");
          return {};
        }
        if (!jsonHas(*response, "result")) throw std::runtime_error("Invalid RPC response");
        return jsonObj(*response, "result");
      }
    }
  } catch (const std::exception &exception) {
    if (error) *error = exception.what();
    return {};
  }
}

} // namespace CyberSnapper
