#include "core/AsyncProcess.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <functional>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <condition_variable>
#include <mutex>
#include <thread>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#ifdef __APPLE__
#include <crt_externs.h>
#else
extern char **environ;
#endif
#endif

namespace CyberSnapper {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr auto kPipeGrace = 250ms;
constexpr std::size_t kChunkSize = 64 * 1024;

#ifdef _WIN32
struct Handle {
  HANDLE value = nullptr;
  Handle() = default;
  Handle(const Handle &) = delete;
  ~Handle() { reset(); }
  void reset() {
    if (value) CloseHandle(std::exchange(value, nullptr));
  }
};
#else
struct Fd {
  int value = -1;
  Fd() = default;
  Fd(const Fd &) = delete;
  ~Fd() { reset(); }
  void reset() {
    if (value >= 0) ::close(std::exchange(value, -1));
  }
};
#endif
} // namespace

// Each launch has a separate weak lifetime. A finished slot can destroy the
// process or start another one before the dispatching callback returns.
struct AsyncProcess::Impl {
  struct Run;
  explicit Impl(nuski::EventLoop &loop) : loop(loop) {}
  nuski::EventLoop &loop;
  std::shared_ptr<Run> run;
};

struct AsyncProcess::Impl::Run final : nuski::WeakAnchor, std::enable_shared_from_this<Run> {
  AsyncProcess &owner;
  nuski::EventLoop &loop;
  bool running = false;
  bool stdoutEof = false;
  bool stderrEof = false;
  bool processReaped = false;
  bool crashed = false;
  int exitCode = -1;
  nuski::EventLoop::TimerId graceTimer = 0;
  Clock::time_point graceDeadline{};
  std::deque<std::string> pending;
  bool closing = false;

  Run(AsyncProcess &owner, nuski::EventLoop &loop) : owner(owner), loop(loop) {}
  ~Run() {
    detachLifetime();
    if (graceTimer) loop.cancelTimer(graceTimer);
    cleanup();
  }

  // Only pin a run during dispatch. Pending watches and posts must not keep
  // the child alive when the owner goes away.
  auto callback(auto fn) {
    return [weak = nuski::WeakRef(*this), fn] {
      weak.invoke([&](Run &run) {
        const auto pin = run.shared_from_this();
        std::invoke(fn, *pin);
      });
    };
  }

  void joinIfReady() {
    if (!running || !processReaped || !stdoutEof || !stderrEof) return;
    running = false;
    detachLifetime();
    if (graceTimer) loop.cancelTimer(std::exchange(graceTimer, 0));
    cleanup();
    owner.finished.emit(exitCode, crashed);
  }

  void reaped(int code, bool abnormal) {
    processReaped = true;
    exitCode = code;
    crashed = abnormal;
    if (!stdoutEof || !stderrEof) {
      graceDeadline = Clock::now() + kPipeGrace;
      graceTimer = loop.addTimer(static_cast<int>(kPipeGrace.count()), false,
                                  callback(&Run::expireGrace));
    }
    joinIfReady();
  }

  bool launch(const AsyncProcessSpec &spec, std::string &error);
  void cleanup();
  void expireGrace();
  void pump(int timeout);
  bool write(std::string_view bytes, bool closeAfter);
  void signalChild(bool force);

#ifdef _WIN32
  Handle job, process, input, output, diagnostic;
  bool forced = false;
  enum class Channel { Out, Err, Exit, WriteError };
  struct Message {
    Channel channel;
    std::string bytes;
    DWORD code = 0;
  };
  std::mutex mutex;
  std::condition_variable changed;
  std::deque<Message> messages;
  bool stopping = false;
  std::thread outThread, errThread, writer, waiter;
  void send(Message message);
  void readPipe(HANDLE pipe, Channel channel);
  void writePipe();
  void stopThreads();
#else
  struct PipeEnd {
    Fd fd;
    nuski::EventLoop::FdWatchId watch = 0;
  };
  PipeEnd input, output, diagnostic, pidfd;
  pid_t pid = -1;
  nuski::EventLoop::TimerId reapTimer = 0;
  std::size_t offset = 0;
  void unwatch(PipeEnd &end);
  void closeEnd(PipeEnd &end);
  int readPipe(bool standard);
  bool flush();
  void reap();
#endif
};

#ifndef _WIN32
namespace {
bool makePipe(Fd &parent, Fd &child, bool forInput) {
  int ends[2];
#ifdef __linux__
  if (::pipe2(ends, O_CLOEXEC) != 0) return false;
#else
  if (::pipe(ends) != 0) return false;
#endif
  parent.value = ends[forInput ? 1 : 0];
  child.value = ends[forInput ? 0 : 1];
  for (auto *fd : {&parent, &child}) {
    // Keep file actions valid even when the agent started with closed stdio.
    if (fd->value <= STDERR_FILENO) {
      const int copy = ::fcntl(fd->value, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
      if (copy < 0) return false;
      fd->reset();
      fd->value = copy;
    }
#ifndef __linux__
    if (::fcntl(fd->value, F_SETFD, FD_CLOEXEC) < 0) return false;
#endif
  }
#ifdef F_SETNOSIGPIPE
  if (forInput && ::fcntl(parent.value, F_SETNOSIGPIPE, 1) < 0) return false;
#endif
  const auto flags = ::fcntl(parent.value, F_GETFL);
  return flags >= 0 && ::fcntl(parent.value, F_SETFL, flags | O_NONBLOCK) == 0;
}

// A worker can close stdin between readiness and write. Suppress only the
// SIGPIPE generated here, without changing the agent's signal disposition.
ssize_t writePipeBytes(int fd, std::string_view bytes) {
#ifdef F_SETNOSIGPIPE
  return ::write(fd, bytes.data(), bytes.size());
#else
  sigset_t blocked, previous, pending;
  sigemptyset(&blocked);
  sigaddset(&blocked, SIGPIPE);
  if (int rc = pthread_sigmask(SIG_BLOCK, &blocked, &previous)) {
    errno = rc;
    return -1;
  }
  sigpending(&pending);
  const auto count = ::write(fd, bytes.data(), bytes.size());
  const auto error = errno;
  if (count < 0 && error == EPIPE && !sigismember(&pending, SIGPIPE)) {
    const timespec zero{};
    while (sigtimedwait(&blocked, nullptr, &zero) < 0 && errno == EINTR) {}
  }
  pthread_sigmask(SIG_SETMASK, &previous, nullptr);
  errno = error;
  return count;
#endif
}

std::vector<char *> pointers(std::vector<std::string> &strings) {
  std::vector<char *> result;
  for (auto &entry : strings) result.push_back(entry.data());
  result.push_back(nullptr);
  return result;
}
} // namespace

bool AsyncProcess::Impl::Run::launch(const AsyncProcessSpec &spec, std::string &error) {
  auto fail = [&](int rc) {
    error = std::generic_category().message(rc);
    return false;
  };
  Fd in, out, err;
  if (!makePipe(input.fd, in, true) || !makePipe(output.fd, out, false) ||
      !makePipe(diagnostic.fd, err, false)) return fail(errno);

  std::vector<std::string> args{spec.program.string()};
  args.insert(args.end(), spec.arguments.begin(), spec.arguments.end());
  auto argv = pointers(args);
  std::vector<std::string> environment;
#ifdef __APPLE__
  char **inherited = *_NSGetEnviron();
#else
  char **inherited = environ;
#endif
  for (auto **entry = inherited; entry && *entry; ++entry) {
    std::string item(*entry);
    if (!spec.environmentOverlay.contains(item.substr(0, item.find('='))))
      environment.push_back(std::move(item));
  }
  for (const auto &[key, value] : spec.environmentOverlay) environment.push_back(key + "=" + value);
  auto envp = pointers(environment);

  posix_spawn_file_actions_t actions;
  posix_spawnattr_t attributes;
  int rc = posix_spawn_file_actions_init(&actions);
  if (rc) return fail(rc);
  rc = posix_spawnattr_init(&attributes);
  if (rc) {
    posix_spawn_file_actions_destroy(&actions);
    return fail(rc);
  }
  // Spawn performs setpgid(0, 0) before exec, avoiding a parent-side race.
  rc = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
  if (!rc) rc = posix_spawnattr_setpgroup(&attributes, 0);
  if (!rc) rc = posix_spawn_file_actions_adddup2(&actions, in.value, STDIN_FILENO);
  if (!rc) rc = posix_spawn_file_actions_adddup2(&actions, out.value, STDOUT_FILENO);
  if (!rc) rc = posix_spawn_file_actions_adddup2(&actions, err.value, STDERR_FILENO);
  if (!rc && !spec.workingDirectory.empty())
    rc = posix_spawn_file_actions_addchdir_np(&actions, spec.workingDirectory.c_str());
  pid_t child = -1;
  if (!rc) rc = posix_spawnp(&child, spec.program.c_str(), &actions, &attributes, argv.data(), envp.data());
  posix_spawnattr_destroy(&attributes);
  posix_spawn_file_actions_destroy(&actions);
  if (rc) return fail(rc);
  pid = child;
  running = true;
  output.watch = loop.addFdWatch(output.fd.value, true, callback([](Run &run) { run.readPipe(true); }));
  diagnostic.watch = loop.addFdWatch(diagnostic.fd.value, true, callback([](Run &run) { run.readPipe(false); }));
#if defined(__linux__) && defined(SYS_pidfd_open)
  pidfd.fd.value = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
  if (pidfd.fd.value >= 0 && ::fcntl(pidfd.fd.value, F_SETFD, FD_CLOEXEC) < 0)
    pidfd.fd.reset();
#endif
  auto check = callback(&Run::reap);
  if (pidfd.fd.value >= 0) pidfd.watch = loop.addFdWatch(pidfd.fd.value, true, check);
  else reapTimer = loop.addTimer(20, true, check);
  return true;
}

void AsyncProcess::Impl::Run::unwatch(PipeEnd &end) {
  if (end.watch) loop.removeFdWatch(std::exchange(end.watch, 0));
}

void AsyncProcess::Impl::Run::closeEnd(PipeEnd &end) {
  unwatch(end);
  end.fd.reset();
}

void AsyncProcess::Impl::Run::signalChild(bool force) {
  if (pid > 0) ::kill(-pid, force ? SIGKILL : SIGTERM);
}

void AsyncProcess::Impl::Run::cleanup() {
  if (reapTimer) loop.cancelTimer(std::exchange(reapTimer, 0));
  closeEnd(input);
  closeEnd(output);
  closeEnd(diagnostic);
  closeEnd(pidfd);
  if (pid > 0 && running) {
    signalChild(true);
    if (!processReaped) {
      while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    }
  }
  pid = -1;
}

void AsyncProcess::Impl::Run::reap() {
  if (pid <= 0 || processReaped) return;
  int status = 0;
  pid_t result;
  do {
    result = ::waitpid(pid, &status, WNOHANG);
  } while (result < 0 && errno == EINTR);
  if (result == 0) return;
  closeEnd(pidfd);
  if (reapTimer) loop.cancelTimer(std::exchange(reapTimer, 0));
  closeEnd(input);
  pending.clear();
  if (result < 0) reaped(-1, true);
  else if (WIFEXITED(status)) reaped(WEXITSTATUS(status), false);
  else reaped(WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1, true);
}

int AsyncProcess::Impl::Run::readPipe(bool standard) {
  auto &end = standard ? output : diagnostic;
  if (end.fd.value < 0) return 0;
  char buffer[kChunkSize];
  ssize_t count;
  do {
    count = ::read(end.fd.value, buffer, sizeof(buffer));
  } while (count < 0 && errno == EINTR);
  if (count > 0) {
    (standard ? owner.stdoutChunk : owner.stderrChunk).emit({buffer, static_cast<std::size_t>(count)});
    return static_cast<int>(count);
  }
  if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
  closeEnd(end);
  (standard ? stdoutEof : stderrEof) = true;
  joinIfReady();
  return 0;
}

void AsyncProcess::Impl::Run::expireGrace() {
  if (graceTimer) loop.cancelTimer(std::exchange(graceTimer, 0));
  if (!running || !processReaped) return;
  signalChild(true);
  // A busy loop can deliver the timer before readable data. Drain the bytes
  // already buffered, with a finite budget even if a writer escaped the group.
  const auto weak = nuski::WeakRef(*this);
  for (bool standard : {true, false}) {
    const int fd = (standard ? output : diagnostic).fd.value;
    int available = 0;
    if (fd < 0 || ::ioctl(fd, FIONREAD, &available) < 0) continue;
    while (available > 0) {
      const int count = readPipe(standard);
      if (!weak.alive() || !running) return;
      if (!count) break;
      available -= count;
    }
  }
  closeEnd(output);
  closeEnd(diagnostic);
  stdoutEof = stderrEof = true;
  joinIfReady();
}

bool AsyncProcess::Impl::Run::write(std::string_view bytes, bool closeAfter) {
  if (input.fd.value < 0 || closing) return false;
  if (!bytes.empty()) pending.emplace_back(bytes);
  closing = closeAfter;
  return flush();
}

bool AsyncProcess::Impl::Run::flush() {
  while (!pending.empty()) {
    const auto bytes = std::string_view(pending.front()).substr(offset);
    const auto count = writePipeBytes(input.fd.value, bytes);
    if (count < 0 && errno == EINTR) continue;
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      if (!input.watch) {
        input.watch = loop.addFdWatch(input.fd.value, false, callback(&Run::flush));
      }
      return true;
    }
    if (count <= 0) {
      const auto error = std::generic_category().message(errno);
      closeEnd(input);
      pending.clear();
      owner.errorOccurred.emit(error);
      return false;
    }
    offset += static_cast<std::size_t>(count);
    if (offset == pending.front().size()) {
      pending.pop_front();
      offset = 0;
    }
  }
  unwatch(input);
  if (closing) closeEnd(input);
  return true;
}

// Synchronous shutdown can run inside a loop callback or after loop.quit().
// Poll only this child, using the same drains and join as asynchronous dispatch.
void AsyncProcess::Impl::Run::pump(int timeout) {
  pollfd fds[] = {{output.fd.value, POLLIN, 0}, {diagnostic.fd.value, POLLIN, 0},
                  {input.watch ? input.fd.value : -1, POLLOUT, 0}, {pidfd.fd.value, POLLIN, 0}};
  if (!processReaped && pidfd.fd.value < 0) timeout = std::min(timeout, 20);
  if (::poll(fds, 4, timeout) < 0) return;
  const auto weak = nuski::WeakRef(*this);
  if (fds[0].revents) readPipe(true);
  if (weak.alive() && fds[1].revents) readPipe(false);
  if (weak.alive() && fds[2].revents) flush();
  if (weak.alive()) reap();
}
#else
namespace {
std::wstring wide(std::string_view text) {
  if (text.empty()) return {};
  const auto size = static_cast<int>(text.size());
  const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
  if (!length) throw std::system_error(GetLastError(), std::system_category());
  std::wstring result(length, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, result.data(), length);
  return result;
}

// The Windows CRT doubles trailing backslashes before a closing quote.
std::wstring quote(const std::wstring &text) {
  std::wstring result = L"\"";
  std::size_t slashes = 0;
  for (wchar_t c : text) {
    if (c == L'\\') {
      ++slashes;
      continue;
    }
    result.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
    result += c;
    slashes = 0;
  }
  result.append(2 * slashes, L'\\');
  result += L'"';
  return result;
}

std::wstring environmentBlock(const AsyncProcessSpec &spec) {
  const auto less = [](const std::wstring &a, const std::wstring &b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
  };
  std::map<std::wstring, std::wstring, decltype(less)> variables(less);
  std::unique_ptr<wchar_t, decltype(&FreeEnvironmentStringsW)> inherited(
      GetEnvironmentStringsW(), &FreeEnvironmentStringsW);
  if (!inherited) throw std::system_error(GetLastError(), std::system_category());
  for (auto *p = inherited.get(); *p;) {
    const std::wstring item(p);
    auto split = item.find(L'=', 1); // Preserve drive-specific entries such as =C:.
    if (split != item.npos) variables[item.substr(0, split)] = item.substr(split + 1);
    p += item.size() + 1;
  }
  for (const auto &[key, value] : spec.environmentOverlay) variables[wide(key)] = wide(value);
  std::wstring block;
  for (const auto &[key, value] : variables) block += key + L"=" + value + L'\0';
  block.append(block.empty() ? 2 : 1, L'\0');
  return block;
}

bool makePipe(Handle &parent, Handle &child, bool forInput) {
  SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  return CreatePipe(forInput ? &child.value : &parent.value, forInput ? &parent.value : &child.value,
                    &attributes, 0) && SetHandleInformation(parent.value, HANDLE_FLAG_INHERIT, 0);
}
} // namespace

bool AsyncProcess::Impl::Run::launch(const AsyncProcessSpec &spec, std::string &error) {
  const auto fail = [&] {
    error = std::system_category().message(GetLastError());
    return false;
  };
  Handle in, out, err;
  if (!makePipe(input, in, true) || !makePipe(output, out, false) ||
      !makePipe(diagnostic, err, false)) return fail();

  job.value = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation,
                                             &limits, sizeof(limits))) return fail();

  auto command = quote(spec.program.native());
  for (const auto &arg : spec.arguments) command += L" " + quote(wide(arg));
  auto environment = environmentBlock(spec);
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = in.value;
  startup.StartupInfo.hStdOutput = out.value;
  startup.StartupInfo.hStdError = err.value;
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<unsigned char> storage(size);
  startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size)) return fail();
  HANDLE handles[] = {in.value, out.value, err.value};
  PROCESS_INFORMATION info{};
  const auto flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW |
                     CREATE_UNICODE_ENVIRONMENT;
  const bool created = UpdateProcThreadAttribute(startup.lpAttributeList, 0,
      PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr) &&
      CreateProcessW(spec.program.has_parent_path() ? spec.program.c_str() : nullptr,
                     command.data(), nullptr, nullptr, TRUE, flags, environment.data(),
                     spec.workingDirectory.empty() ? nullptr : spec.workingDirectory.c_str(),
                     &startup.StartupInfo, &info);
  const auto creationError = GetLastError();
  DeleteProcThreadAttributeList(startup.lpAttributeList);
  if (!created) {
    error = std::system_category().message(creationError);
    return false;
  }
  process.value = info.hProcess;
  Handle primary;
  primary.value = info.hThread;
  if (!AssignProcessToJobObject(job.value, process.value) || ResumeThread(primary.value) == DWORD(-1)) {
    fail();
    TerminateProcess(process.value, 1);
    return false;
  }
  running = true;
  outThread = std::thread(&Run::readPipe, this, output.value, Channel::Out);
  errThread = std::thread(&Run::readPipe, this, diagnostic.value, Channel::Err);
  writer = std::thread(&Run::writePipe, this);
  waiter = std::thread([this] {
    DWORD code = DWORD(-1);
    if (WaitForSingleObject(process.value, INFINITE) == WAIT_OBJECT_0)
      GetExitCodeProcess(process.value, &code);
    send({Channel::Exit, {}, code});
  });
  return true;
}

void AsyncProcess::Impl::Run::send(Message message) {
  {
    std::unique_lock lock(mutex);
    // Backpressure for busy workers, including while the loop is servicing status().
    changed.wait(lock, [&] { return stopping || messages.size() < 64 || message.channel == Channel::Exit; });
    messages.push_back(std::move(message));
  }
  changed.notify_all();
  loop.poster().post(callback([](Run &run) { run.pump(0); }));
}

void AsyncProcess::Impl::Run::readPipe(HANDLE pipe, Channel channel) {
  char buffer[kChunkSize];
  for (;;) {
    {
      std::lock_guard lock(mutex);
      if (stopping) break;
    }
    DWORD count = 0;
    if (!ReadFile(pipe, buffer, sizeof(buffer), &count, nullptr) || !count) break;
    send({channel, std::string(buffer, count)});
  }
  send({channel, {}});
}

bool AsyncProcess::Impl::Run::write(std::string_view bytes, bool closeAfter) {
  std::lock_guard lock(mutex);
  if (closing || stopping || processReaped) return false;
  if (!bytes.empty()) pending.emplace_back(bytes);
  closing = closeAfter;
  changed.notify_all();
  return true;
}

void AsyncProcess::Impl::Run::writePipe() {
  std::unique_lock lock(mutex);
  for (;;) {
    changed.wait(lock, [&] { return stopping || closing || !pending.empty(); });
    if (stopping || pending.empty()) break;
    auto bytes = std::move(pending.front());
    pending.pop_front();
    std::size_t offset = 0;
    while (offset < bytes.size() && !stopping) {
      lock.unlock();
      DWORD count = 0;
      const auto length = static_cast<DWORD>(std::min(bytes.size() - offset, kChunkSize));
      const bool ok = WriteFile(input.value, bytes.data() + offset, length, &count, nullptr);
      const DWORD error = ok ? ERROR_WRITE_FAULT : GetLastError();
      lock.lock();
      if (!ok || !count) {
        closing = true;
        pending.clear();
        input.reset();
        if (!stopping) {
          lock.unlock();
          send({Channel::WriteError, {}, error});
        }
        return;
      }
      offset += count;
    }
  }
  input.reset();
}

void AsyncProcess::Impl::Run::pump(int timeout) {
  Message message;
  {
    std::unique_lock lock(mutex);
    if (!changed.wait_for(lock, std::chrono::milliseconds(timeout), [&] { return !messages.empty(); })) return;
    message = std::move(messages.front());
    messages.pop_front();
  }
  changed.notify_all();
  if (!running) return;
  if (message.channel == Channel::Exit) {
    reaped(static_cast<int>(message.code), forced || message.code >= 0xc0000000u);
  } else if (message.channel == Channel::WriteError) {
    owner.errorOccurred.emit(std::system_category().message(message.code));
  } else if (message.bytes.empty()) {
    (message.channel == Channel::Out ? stdoutEof : stderrEof) = true;
    joinIfReady();
  } else {
    (message.channel == Channel::Out ? owner.stdoutChunk : owner.stderrChunk).emit(message.bytes);
  }
}

void AsyncProcess::Impl::Run::signalChild(bool) {
  if (job.value) {
    forced = true;
    TerminateJobObject(job.value, 1);
  }
}

void AsyncProcess::Impl::Run::stopThreads() {
  {
    std::lock_guard lock(mutex);
    stopping = true;
  }
  changed.notify_all();
  for (auto *thread : {&outThread, &errThread, &writer}) {
    if (!thread->joinable()) continue;
    // A thread may enter ReadFile/WriteFile just after checking stopping.
    auto handle = reinterpret_cast<HANDLE>(thread->native_handle());
    while (WaitForSingleObject(handle, 0) == WAIT_TIMEOUT) {
      CancelSynchronousIo(handle);
      WaitForSingleObject(handle, 5);
    }
    thread->join();
  }
  if (waiter.joinable()) waiter.join();
  input.reset();
  output.reset();
  diagnostic.reset();
}

void AsyncProcess::Impl::Run::expireGrace() {
  if (graceTimer) loop.cancelTimer(std::exchange(graceTimer, 0));
  if (!running || !processReaped) return;
  signalChild(true);
  stopThreads();
  // The readers queued their EOFs after their last chunks, even on cancellation.
  // Consume these in order before declaring the join complete.
  const auto weak = nuski::WeakRef(*this);
  while (weak.alive() && running && !messages.empty()) pump(0);
}

void AsyncProcess::Impl::Run::cleanup() {
  job.reset();
  stopThreads();
  process.reset();
}
#endif

AsyncProcess::AsyncProcess(nuski::EventLoop &loop) : m_impl(std::make_unique<Impl>(loop)) {}

AsyncProcess::~AsyncProcess() {
  detachLifetime();
  if (m_impl->run) m_impl->run->detachLifetime();
}

bool AsyncProcess::start(const AsyncProcessSpec &spec, std::string *error) {
  std::string message;
  if (isRunning()) {
    message = "Process is already running";
  } else if (spec.program.empty()) {
    message = "Missing executable";
  } else {
    auto launch = std::make_shared<Impl::Run>(*this, m_impl->loop);
    bool ok = false;
    try {
      ok = launch->launch(spec, message);
    } catch (const std::system_error &failure) {
      message = failure.what();
    }
    if (ok) {
      m_impl->run = std::move(launch);
      started.emit();
      return true;
    }
  }
  if (error) *error = message;
  errorOccurred.emit(message);
  return false;
}

bool AsyncProcess::writeStdin(std::string_view bytes) {
  const auto run = m_impl->run;
  return run && run->running && run->write(bytes, false);
}

void AsyncProcess::closeStdin() {
  const auto run = m_impl->run;
  if (run && run->running) run->write({}, true);
}

void AsyncProcess::terminate() {
  if (isRunning()) m_impl->run->signalChild(false);
}

void AsyncProcess::kill() {
  if (isRunning()) m_impl->run->signalChild(true);
}

bool AsyncProcess::isRunning() const noexcept { return m_impl->run && m_impl->run->running; }

bool AsyncProcess::waitForFinished(int timeoutMs) {
  const auto run = m_impl->run;
  if (!run) return true;
  const auto weak = nuski::WeakRef(*run);
  const auto deadline = timeoutMs < 0 ? Clock::time_point::max()
                                     : Clock::now() + std::chrono::milliseconds(timeoutMs);
  while (weak.alive() && run->running) {
    auto until = deadline;
    if (run->graceTimer) until = std::min(until, run->graceDeadline);
    const auto now = Clock::now();
    if (run->graceTimer && now >= run->graceDeadline) {
      run->expireGrace();
      continue;
    }
    if (now >= deadline) {
      if (timeoutMs == 0) run->pump(0);
      return !weak.alive() || !run->running;
    }
    const auto delay = std::min(1000ms, std::chrono::ceil<std::chrono::milliseconds>(until - now));
    run->pump(static_cast<int>(delay.count()));
  }
  return true;
}

} // namespace CyberSnapper
