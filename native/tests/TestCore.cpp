#include "core/AgentService.h"
#include "core/AppSettings.h"
#include "core/AsyncProcess.h"
#include "core/BrowserManager.h"
#include "core/ContentRulesets.h"
#include "core/IpPolicy.h"
#include "core/JobManager.h"
#include "core/JsonUtil.h"
#include "core/Models.h"
#include "core/PlatformUtil.h"
#include "core/ProjectStore.h"
#include "core/RestServer.h"
#include "core/Rpc.h"
#include "core/Scheduler.h"
#include "core/SqliteDb.h"
#include "core/SubscriptionRefresher.h"
#include "core/TimeUtil.h"

#include <nuski/core/crypto.h>
#include <nuski/core/event_loop.h>
#include <nuski/core/fs.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <cerrno>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

using namespace CyberSnapper;

namespace {

class TestFailure final : public std::runtime_error {
public:
  TestFailure(const char *file, int line, const std::string &message)
      : std::runtime_error(std::string(file) + ":" + std::to_string(line) + ": " + message) {}
};

template<class T>
std::string printable(const T &value) {
  std::ostringstream out;
  out << value;
  return out.str();
}

template<>
std::string printable<std::string>(const std::string &value) {
  return "'" + value + "'";
}

template<>
std::string printable<bool>(const bool &value) {
  return value ? "true" : "false";
}

[[noreturn]] void failCheck(const char *file, int line, const std::string &message) {
  throw TestFailure(file, line, message);
}

void checkTrue(bool value, const char *expression, const char *file, int line) {
  if (!value) failCheck(file, line, std::string("check failed: ") + expression);
}

template<class A, class E>
void checkEqual(const A &actual, const E &expected, const char *actualExpression,
                const char *expectedExpression, const char *file, int line) {
  if (actual == expected) return;
  failCheck(file, line, std::string("expected ") + actualExpression + " == " + expectedExpression +
                          ", actual " + printable(actual) + " vs expected " + printable(expected));
}

void checkContains(std::string_view text, std::string_view needle, const char *file, int line) {
  if (text.find(needle) != std::string_view::npos) return;
  failCheck(file, line, "expected '" + std::string(text) + "' to contain '" + std::string(needle) + "'");
}

using TestFunction = void (*)();

struct TestCase {
  const char *name;
  TestFunction function;
};

std::vector<TestCase> &testRegistry() {
  static std::vector<TestCase> tests;
  return tests;
}

struct Registrar {
  Registrar(const char *name, TestFunction function) { testRegistry().push_back({name, function}); }
};

int &temporaryDirectoryCount() {
  static int count = 0;
  return count;
}

class TemporaryDirectory final {
public:
  TemporaryDirectory() {
    const std::filesystem::path base = std::filesystem::temp_directory_path();
    for (int attempt = 0; attempt < 100; ++attempt) {
      const std::filesystem::path candidate =
          base / ("cybersnapper-core-tests-" + nuski::core::uuidV4());
      std::error_code error;
      if (!std::filesystem::create_directories(candidate, error)) continue;
      m_path = candidate;
      std::filesystem::permissions(candidate, std::filesystem::perms::owner_all,
                                   std::filesystem::perm_options::replace, error);
      ++temporaryDirectoryCount();
      return;
    }
    throw std::runtime_error("Could not create a temporary test directory");
  }

  TemporaryDirectory(const TemporaryDirectory &) = delete;
  TemporaryDirectory &operator=(const TemporaryDirectory &) = delete;

  ~TemporaryDirectory() {
    if (!m_path.empty()) {
      std::error_code error;
      std::filesystem::remove_all(m_path, error);
    }
    if (!m_path.empty()) --temporaryDirectoryCount();
  }

  const std::filesystem::path &path() const { return m_path; }

  std::string string() const { return Platform::toGenericUtf8(m_path); }

  std::string filePath(const std::string &relative) const {
    return Platform::toGenericUtf8((m_path / std::filesystem::path(relative)).lexically_normal());
  }

private:
  std::filesystem::path m_path;
};

class ScopedEnvironment final {
public:
  ScopedEnvironment(std::string name, const std::string &value) : m_name(std::move(name)) {
    if (Platform::hasEnv(m_name)) m_previous = Platform::getEnv(m_name);
    Platform::setEnv(m_name, value);
  }

  ScopedEnvironment(const ScopedEnvironment &) = delete;
  ScopedEnvironment &operator=(const ScopedEnvironment &) = delete;

  ScopedEnvironment(ScopedEnvironment &&other) noexcept
      : m_name(std::move(other.m_name)), m_previous(std::move(other.m_previous)),
        m_active(std::exchange(other.m_active, false)) {}

  ~ScopedEnvironment() {
    if (!m_active) return;
    if (m_previous) Platform::setEnv(m_name, *m_previous);
    else Platform::unsetEnv(m_name);
  }

private:
  std::string m_name;
  std::optional<std::string> m_previous;
  bool m_active = true;
};

class IsolatedEnvironment final {
public:
  explicit IsolatedEnvironment(const std::filesystem::path &root) {
    const auto set = [&](const std::string &name, const std::filesystem::path &path) {
      std::filesystem::create_directories(path);
      m_values.emplace_back(name, Platform::toGenericUtf8(path));
    };
#ifdef _WIN32
    set("LOCALAPPDATA", root / "windows-local");
    set("APPDATA", root / "windows-roaming");
    set("USERPROFILE", root / "home");
#else
    set("HOME", root / "home");
    set("XDG_CONFIG_HOME", root / "config");
    set("XDG_CACHE_HOME", root / "cache");
    set("XDG_DATA_HOME", root / "data");
    const std::filesystem::path runtime = root / "runtime";
    set("XDG_RUNTIME_DIR", runtime);
    std::error_code error;
    std::filesystem::permissions(runtime, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace, error);
#endif
    m_values.emplace_back("CYBERSNAPPER_DEFAULT_PROJECT",
                          Platform::toGenericUtf8(root / "default-project"));
    m_values.emplace_back("CYBERSNAPPER_BROWSER_CACHE",
                          Platform::toGenericUtf8(root / "browser-cache"));
  }

private:
  std::vector<ScopedEnvironment> m_values;
};

bool writeTextFile(const std::filesystem::path &path, std::string_view bytes) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  return output.good();
}

std::optional<std::string> readTextFile(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return std::nullopt;
  return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

template<class Predicate>
bool pumpUntil(nuski::EventLoop &loop, const Predicate &predicate, int timeoutMs) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (!predicate()) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) break;
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    loop.runOnce(static_cast<int>(std::clamp<std::int64_t>(remaining, 1, 20)));
  }
  return predicate();
}

SysTime mustParseTime(std::string_view text) {
  const std::optional<SysTime> parsed = parseIsoUtc(text);
  if (!parsed) throw std::runtime_error("test timestamp did not parse: " + std::string(text));
  return *parsed;
}

void checkSameTime(const std::optional<SysTime> &actual, SysTime expected, const char *file,
                   int line) {
  if (!actual) failCheck(file, line, "expected a valid scheduled time");
  if (*actual == expected) return;
  failCheck(file, line, "expected " + formatIsoUtc(expected) + ", got " + formatIsoUtc(*actual));
}

std::filesystem::path requireNode() {
  const std::optional<std::filesystem::path> node =
      nuski::core::StandardPaths::findExecutable("node");
  if (!node) throw std::runtime_error("Node.js is required for subprocess runtime tests");
  return *node;
}

bool jsonArrayContains(const JsonArr &array, std::string_view wanted) {
  return std::any_of(array.begin(), array.end(), [&](const Json &value) {
    return jsonValStr(value) == wanted;
  });
}

std::string taskState(const BrowserManager &manager, const std::string &id) {
  return jsonStr(jsonObj(manager.task(id), "install"), "state");
}

#define CHECK_TRUE(expression) checkTrue(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

class LoopbackSocket final {
public:
#ifdef _WIN32
  using Handle = SOCKET;
  using Length = int;
#else
  using Handle = int;
  using Length = socklen_t;
#endif

  LoopbackSocket() {
#ifdef _WIN32
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) throw std::runtime_error("WSAStartup failed");
#endif
    m_fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (m_fd == static_cast<Handle>(-1)) {
#ifdef _WIN32
      WSACleanup();
#endif
      throw std::runtime_error("Could not create a loopback TCP socket");
    }
  }

  LoopbackSocket(const LoopbackSocket &) = delete;
  LoopbackSocket &operator=(const LoopbackSocket &) = delete;
  ~LoopbackSocket() {
#ifdef _WIN32
    closesocket(m_fd);
    WSACleanup();
#else
    ::close(m_fd);
#endif
  }

  Handle fd() const { return m_fd; }

private:
  Handle m_fd;
};

sockaddr_in loopbackAddress(std::uint16_t port) {
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(port);
  return address;
}

std::uint16_t unusedLoopbackPort() {
  LoopbackSocket socket;
  auto address = loopbackAddress(0);
  LoopbackSocket::Length length = sizeof(address);
  CHECK_TRUE(::bind(socket.fd(), reinterpret_cast<sockaddr *>(&address), length) == 0);
  CHECK_TRUE(::getsockname(socket.fd(), reinterpret_cast<sockaddr *>(&address), &length) == 0);
  CHECK_TRUE(address.sin_port != 0);
  return ntohs(address.sin_port);
}

void requestProjects(const LoopbackSocket &socket, std::uint16_t port, const std::string &token) {
  auto address = loopbackAddress(port);
  CHECK_TRUE(::connect(socket.fd(), reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0);
#ifdef _WIN32
  const DWORD timeout = 2000;
#else
  const timeval timeout{2, 0};
#endif
  CHECK_TRUE(::setsockopt(socket.fd(), SOL_SOCKET, SO_RCVTIMEO,
                          reinterpret_cast<const char *>(&timeout), sizeof(timeout)) == 0);
  const std::string request = "GET /api/v1/projects HTTP/1.1\r\nHost: 127.0.0.1:" +
      std::to_string(port) + "\r\nAuthorization: Bearer " + token + "\r\nConnection: close\r\n\r\n";
  std::string_view remaining(request);
  while (!remaining.empty()) {
    const auto sent = ::send(socket.fd(), remaining.data(), static_cast<int>(remaining.size()), 0);
    CHECK_TRUE(sent > 0);
    remaining.remove_prefix(static_cast<std::size_t>(sent));
  }
}

std::string randomHex(std::size_t byteCount) {
  constexpr char digits[] = "0123456789abcdef";
  const std::vector<std::uint8_t> bytes = Platform::secureRandomBytes(byteCount);
  std::string result;
  result.reserve(byteCount * 2);
  for (const std::uint8_t byte : bytes) {
    result.push_back(digits[byte >> 4]);
    result.push_back(digits[byte & 0x0f]);
  }
  return result;
}

class ScopedRpcEndpoint final {
public:
  ScopedRpcEndpoint() {
#ifdef _WIN32
    m_endpoint = "cs-t-" + randomHex(8);
#else
    for (int attempt = 0; attempt < 100; ++attempt) {
      const std::string token = randomHex(4);
      const std::filesystem::path candidate = std::filesystem::path("/tmp") / ("cs-t-" + token);
      std::error_code error;
      if (::mkdir(candidate.c_str(), 0700) != 0) {
        if (errno == EEXIST) continue;
        throw std::runtime_error("Could not create RPC test directory: " + std::string(std::strerror(errno)));
      }
      std::filesystem::permissions(candidate, std::filesystem::perms::owner_all,
                                   std::filesystem::perm_options::replace, error);
      if (error) {
        std::filesystem::remove_all(candidate, error);
        throw std::runtime_error("Could not secure RPC test directory: " + error.message());
      }
      m_directory = candidate;
      m_endpoint = Platform::toGenericUtf8(candidate / ("cs-t-" + token + ".sock"));
      return;
    }
    throw std::runtime_error("Could not allocate a unique RPC test directory");
#endif
  }

  ScopedRpcEndpoint(const ScopedRpcEndpoint &) = delete;
  ScopedRpcEndpoint &operator=(const ScopedRpcEndpoint &) = delete;

  ~ScopedRpcEndpoint() {
#ifndef _WIN32
    if (!m_directory.empty()) {
      std::error_code error;
      std::filesystem::remove_all(m_directory, error);
    }
#endif
  }

  const std::string &endpoint() const { return m_endpoint; }

private:
  std::string m_endpoint;
#ifndef _WIN32
  std::filesystem::path m_directory;
#endif
};

class ThreadJoiner final {
public:
  ThreadJoiner() = default;
  ThreadJoiner(const ThreadJoiner &) = delete;
  ThreadJoiner &operator=(const ThreadJoiner &) = delete;
  ~ThreadJoiner() { joinAll(); }

  template<class Function>
  void emplace(Function &&function) {
    m_threads.emplace_back(std::forward<Function>(function));
  }

  void joinAll() {
    for (std::thread &thread : m_threads) {
      if (thread.joinable()) thread.join();
    }
    m_threads.clear();
  }

private:
  std::vector<std::thread> m_threads;
};

class AgentCallerThreads final {
public:
  explicit AgentCallerThreads(AgentService &service) : m_service(service) {}
  AgentCallerThreads(const AgentCallerThreads &) = delete;
  AgentCallerThreads &operator=(const AgentCallerThreads &) = delete;
  ~AgentCallerThreads() { shutdownAndJoin(); }

  template<class Function>
  void emplace(Function &&function) {
    m_threads.emplace(std::forward<Function>(function));
  }

  void shutdownAndJoin() {
    m_service.shutdown();
    m_threads.joinAll();
  }

private:
  AgentService &m_service;
  ThreadJoiner m_threads;
};

#ifndef _WIN32
bool processExists(std::int64_t pid) {
  if (pid <= 0) return false;
  if (::kill(static_cast<pid_t>(pid), 0) != 0) return errno == EPERM;
#ifdef __linux__
  // A container's PID 1 may leave a killed orphan unreaped. The command
  // field can itself contain spaces and parentheses, so use the last ')'.
  const auto stat = readTextFile("/proc/" + std::to_string(pid) + "/stat");
  if (stat) {
    const auto end = stat->rfind(')');
    if (end != std::string::npos && end + 2 < stat->size()) {
      const char state = (*stat)[end + 2];
      if (state == 'Z' || state == 'X') return false;
    }
  }
#endif
  return true;
}

bool waitForProcessExit(std::int64_t pid, int timeoutMs) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (processExists(pid) && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  return !processExists(pid);
}
#endif

void expectOwnerOnlyFile(const std::filesystem::path &path, const char *file, int line) {
#ifndef _WIN32
  std::error_code error;
  const auto permissions = std::filesystem::status(path, error).permissions();
  if (error) failCheck(file, line, "Could not inspect settings permissions: " + error.message());
  const auto masked = permissions & std::filesystem::perms::all;
  const auto wanted = std::filesystem::perms::owner_read | std::filesystem::perms::owner_write;
  if (masked != wanted) {
    failCheck(file, line, "settings file is not owner-only (0600), mode bits: " +
                              printable(static_cast<unsigned>(masked)));
  }
#else
  (void)path;
  (void)file;
  (void)line;
#endif
}

} // namespace

#define CHECK_FALSE(expression) checkTrue(!(expression), "!(" #expression ")", __FILE__, __LINE__)
#define CHECK_EQ(actual, expected) checkEqual((actual), (expected), #actual, #expected, __FILE__, __LINE__)
#define CHECK_CONTAINS(text, needle) checkContains((text), (needle), __FILE__, __LINE__)
#define CHECK_TIME(actual, expected) checkSameTime((actual), (expected), __FILE__, __LINE__)

#define CORE_TEST(testName) \
  void testName(); \
  namespace { \
  const Registrar registrar_##testName(#testName, &testName); \
  } \
  void testName()

CORE_TEST(base64UrlEncoding) {
  constexpr std::uint8_t text[] = {'f', 'o', 'o'};
  constexpr std::uint8_t binary[] = {0xfb, 0xff, 0xfe};
  CHECK_TRUE(Platform::base64UrlEncode(nullptr, 0).empty());
  CHECK_TRUE(Platform::base64UrlEncode(text, 0).empty());
  CHECK_EQ(Platform::base64UrlEncode(text, 1), std::string("Zg"));
  CHECK_EQ(Platform::base64UrlEncode(text, 2), std::string("Zm8"));
  CHECK_EQ(Platform::base64UrlEncode(text, 3), std::string("Zm9v"));
  CHECK_EQ(Platform::base64UrlEncode(binary, 3), std::string("-__-"));
}

CORE_TEST(desktopUrlValidation) {
  for (const auto *url : {"", "file:///etc/passwd", "javascript:alert(1)", "https://example.com/a b",
                          "http://example.com/\t", "https://example.com/\n"}) {
    std::string error;
    CHECK_FALSE(Platform::openDesktopUrl(url, &error));
    CHECK_EQ(error, std::string("Only explicit http and https URLs can be opened"));
  }
  std::string pathError;
  CHECK_FALSE(Platform::openDesktopPath({}, &pathError));
  CHECK_EQ(pathError, std::string("The target path is empty"));
}

CORE_TEST(profileNormalization) {
  CHECK_EQ(defaultProfile().colorScheme, std::string("light"));
  CHECK_EQ(defaultProfile().namingTemplate, std::string("{url}-{preset}"));
  for (const std::string scheme : {"light", "dark", "both"}) {
    const CaptureProfile themed = profileFromJson({{"colorScheme", scheme}});
    CHECK_EQ(jsonStr(toJson(themed), "colorScheme"), scheme);
  }
  CHECK_EQ(profileFromJson({{"colorScheme", "invalid"}}).colorScheme, std::string("light"));
  CHECK_EQ(profileFromJson({{"namingTemplate", "{hostname}-{preset}"}}).namingTemplate,
           std::string("{url}-{preset}"));
  CHECK_EQ(profileFromJson({{"namingTemplate", "{date}/{hostname}/{preset}"}}).namingTemplate,
           std::string("{date}/{hostname}/{preset}"));
  const CaptureProfile profile = profileFromJson(
      {{"id", "custom"}, {"name", "Custom"}, {"concurrency", 999}, {"captureMode", "invalid"},
       {"formats", JsonArr{"png", "webp"}},
       {"presentation", JsonObj{{"enabled", true}, {"scene", "unknown"}, {"frame", "laptop"},
                                {"aspect", "wide"}, {"padding", "huge"}, {"shadow", "fog"},
                                {"solidColor", "red"}}},
       {"viewports", JsonArr{JsonObj{{"id", "tiny"}, {"name", "Tiny"}, {"width", 1},
                                     {"height", 999999}}}}});
  CHECK_EQ(profile.id, std::string("custom"));
  CHECK_EQ(profile.concurrency, 10);
  CHECK_EQ(profile.captureMode, std::string("fullPage"));
  CHECK_EQ(profile.viewports.front().width, 64);
  CHECK_EQ(profile.viewports.front().height, 16384);
  CHECK_TRUE(profile.presentation.enabled);
  CHECK_EQ(profile.presentation.scene, std::string("aurora"));
  CHECK_EQ(profile.presentation.frame, std::string("auto"));
  CHECK_EQ(profile.presentation.aspect, std::string("auto"));
  CHECK_EQ(profile.presentation.padding, std::string("balanced"));
  CHECK_EQ(profile.presentation.shadow, std::string("soft"));
  CHECK_EQ(profile.presentation.solidColor, std::string("#0B1220"));
  CHECK_TRUE(jsonBool(jsonObj(toJson(profile), "presentation"), "enabled"));

  for (const std::string tabletFrame : {"lightTablet", "darkTablet"}) {
    const CaptureProfile tabletProfile =
        profileFromJson({{"presentation", JsonObj{{"frame", tabletFrame}}}});
    CHECK_EQ(tabletProfile.presentation.frame, tabletFrame);
    CHECK_EQ(jsonStr(jsonObj(toJson(tabletProfile), "presentation"), "frame"), tabletFrame);
  }
}

CORE_TEST(themeArtifactLimit) {
  TemporaryDirectory temporary;
  nuski::EventLoop loop;
  ProjectStore store;
  std::string error;
  CHECK_TRUE(store.create(temporary.string(), "Theme limit", &error));
  JobManager manager(loop);
  JobRequest request;
  request.profile = defaultProfile();
  const Viewport viewport = request.profile.viewports.front();
  request.profile.viewports.clear();
  for (int i = 0; i < 6; ++i) {
    Viewport copy = viewport;
    copy.id = std::to_string(i);
    copy.enabled = true;
    request.profile.viewports.push_back(copy);
  }
  request.profile.formats = {"png"};
  request.profile.engines = {"chromium"};
  request.profile.colorScheme = "both";
  request.urls.assign(1000, "https://example.com/sample");
  CHECK_TRUE(manager.submit(&store, request, &error).empty());
  CHECK_CONTAINS(error, "10,000");
  CHECK_EQ(store.jobs().size(), std::size_t(0));
  request.profile.colorScheme = "light";
  error.clear();
  const std::string jobId = manager.submit(&store, request, &error);
  if (jobId.empty()) failCheck(__FILE__, __LINE__, "job submission failed: " + error);
  CHECK_TRUE(manager.cancel(jobId, &error));
}

CORE_TEST(projectPersistence) {
  TemporaryDirectory temporary;
  ProjectStore store;
  std::string error;
  if (!store.create(temporary.string(), "Test Project", &error))
    failCheck(__FILE__, __LINE__, "project creation failed: " + error);
  CHECK_FALSE(store.projectId().empty());
  CHECK_EQ(store.projectName(), std::string("Test Project"));
  CHECK_TRUE(std::filesystem::exists(temporary.path() / "project.cybersnapper.json"));
  CHECK_TRUE(std::filesystem::exists(temporary.path() / ".cybersnapper/project.sqlite"));
  CHECK_EQ(store.profiles().size(), std::size_t(1));

  JobRequest request;
  request.id = newId();
  request.projectId = store.projectId();
  request.projectRoot = store.root();
  request.profileId = "default";
  request.urls = {"https://example.com"};
  request.profile = defaultProfile();
  if (!store.insertJob(request, &error))
    failCheck(__FILE__, __LINE__, "job insertion failed: " + error);
  const std::string artifactId = newId();
  CHECK_TRUE(store.insertArtifact(request.id,
      {{"id", artifactId}, {"url", "https://example.com"}, {"engine", "chromium"},
       {"viewportId", "desktop"}, {"viewportName", "Desktop"}, {"captureMode", "fullPage"},
       {"format", "png"}, {"relativePath", "captures/test.png"}, {"status", "succeeded"},
       {"createdAt", utcNow()}}));
  CHECK_EQ(store.jobs().size(), std::size_t(1));
  CHECK_EQ(store.events(request.id).size(), std::size_t(1));
  CHECK_EQ(jsonStr(store.artifact(artifactId), "relativePath"), std::string("captures/test.png"));
  CHECK_TRUE(store.setBaseline("key", artifactId));
  CHECK_EQ(jsonStr(store.baseline("key"), "artifactId"), artifactId);
}

CORE_TEST(strictProjectLifecycle) {
  TemporaryDirectory temporary;
  const std::string missing = temporary.filePath("moved-project");
  ProjectStore missingStore;
  std::string error;
  CHECK_FALSE(missingStore.open(missing, &error));
  CHECK_FALSE(std::filesystem::exists(missing));
  const std::string lowered = Platform::toLowerAscii(error);
  CHECK_TRUE(lowered.find("manifest") != std::string::npos ||
             lowered.find("project") != std::string::npos);

  const std::string projectRoot = temporary.filePath("project");
  std::filesystem::create_directories(projectRoot);
  {
    ProjectStore created;
    if (!created.create(projectRoot, "Persistent", &error))
      failCheck(__FILE__, __LINE__, "project creation failed: " + error);
    CHECK_TRUE(created.setAllowLocalhost(true, &error));
  }
  ProjectStore reopened;
  if (!reopened.open(projectRoot, &error))
    failCheck(__FILE__, __LINE__, "project reopen failed: " + error);
  CHECK_EQ(reopened.projectName(), std::string("Persistent"));
  CHECK_TRUE(reopened.allowLocalhost());

  const std::string nonempty = temporary.filePath("nonempty");
  std::filesystem::create_directories(nonempty);
  const std::filesystem::path marker = std::filesystem::path(nonempty) / "keep.txt";
  CHECK_TRUE(writeTextFile(marker, "keep"));
  ProjectStore refused;
  CHECK_FALSE(refused.create(nonempty, "No", &error));
  CHECK_TRUE(std::filesystem::exists(marker));
}

CORE_TEST(transactionalWorkerEvents) {
  TemporaryDirectory temporary;
  ProjectStore store;
  std::string error;
  if (!store.create(temporary.string(), "Events", &error))
    failCheck(__FILE__, __LINE__, "project creation failed: " + error);
  JobRequest request;
  request.id = newId();
  request.urls = {"https://example.com"};
  request.profile = defaultProfile();
  CHECK_TRUE(store.insertJob(request, &error));
  CHECK_TRUE(store.applyWorkerEvent(request.id,
      {{"sequence", 2}, {"type", "job_started"}, {"timestamp", utcNow()}}, &error));
  const std::string artifactId = newId();
  const JsonObj artifact{{"id", artifactId}, {"jobId", request.id}, {"url", "https://example.com"},
                         {"engine", "chromium"}, {"viewportId", "desktop"},
                         {"viewportName", "Desktop"}, {"captureMode", "fullPage"},
                         {"format", "png"}, {"relativePath", "captures/result.png"},
                         {"status", "succeeded"}, {"createdAt", utcNow()}};
  CHECK_TRUE(store.applyWorkerEvent(request.id,
      {{"sequence", 3}, {"type", "artifact_completed"}, {"timestamp", utcNow()},
       {"artifact", artifact}},
      &error));
  JsonObj job = store.job(request.id);
  CHECK_EQ(jsonStr(job, "status"), std::string("running"));
  CHECK_EQ(jsonInt(job, "completedArtifacts"), 1);
  CHECK_EQ(store.events(request.id).size(), std::size_t(3));
  CHECK_EQ(jsonStr(store.artifact(artifactId), "status"), std::string("succeeded"));

  CHECK_FALSE(store.applyWorkerEvent(request.id,
      {{"sequence", 3}, {"type", "job_failed"}, {"timestamp", utcNow()}}, &error));
  CHECK_EQ(jsonStr(store.job(request.id), "status"), std::string("running"));
  CHECK_EQ(store.events(request.id).size(), std::size_t(3));
}

CORE_TEST(schemaThreeMigration) {
  TemporaryDirectory temporary;
  std::string comparisonId;
  {
    ProjectStore store;
    std::string error;
    if (!store.create(temporary.string(), "Migration", &error))
      failCheck(__FILE__, __LINE__, "project creation failed: " + error);
    JobRequest request;
    request.id = newId();
    request.urls = {"https://example.com"};
    request.profile = defaultProfile();
    CHECK_TRUE(store.insertJob(request, &error));
    const std::string artifactId = newId();
    CHECK_TRUE(store.insertArtifact(request.id,
        {{"id", artifactId}, {"url", "https://example.com"}, {"targetId", "home"},
         {"targetName", "Homepage"}, {"targetSetId", "production"}, {"targetSetName", "Production"},
         {"engine", "chromium"}, {"viewportId", "desktop"}, {"viewportName", "Desktop"},
         {"captureMode", "fullPage"}, {"format", "png"}, {"relativePath", "captures/current.png"},
         {"status", "succeeded"}, {"createdAt", utcNow()}}));
    comparisonId = newId();
    CHECK_TRUE(store.insertComparison(
        {{"id", comparisonId}, {"jobId", request.id}, {"comparisonKey", "key"},
         {"currentArtifactId", artifactId}, {"status", "changed"}, {"createdAt", utcNow()}}));
  }

  {
    SqliteDb database;
    std::string error;
    const std::filesystem::path databasePath = temporary.path() / ".cybersnapper/project.sqlite";
    if (!database.open(databasePath, &error))
      failCheck(__FILE__, __LINE__, "fixture database open failed: " + error);
    for (const char *sql : {
             "UPDATE metadata SET value='3' WHERE key='schemaVersion'",
             "DROP TABLE comparison_reviews",
             "DROP TABLE targets",
             "DROP TABLE target_sets",
             "UPDATE artifacts SET target_id='',target_name='',target_set_id='',target_set_name=''",
             "UPDATE comparisons SET target_url='',target_id='',target_name='',target_set_id='',"
             "target_set_name='',engine='',viewport_id='',viewport_name='',capture_mode='',format=''",
         }) {
      if (!database.exec(sql, &error))
        failCheck(__FILE__, __LINE__, std::string("fixture migration setup failed: ") + error);
    }
    database.close();
  }

  ProjectStore migrated;
  std::string error;
  if (!migrated.open(temporary.string(), &error))
    failCheck(__FILE__, __LINE__, "schema migration failed: " + error);
  const JsonObj comparison = migrated.comparison(comparisonId);
  CHECK_EQ(jsonStr(comparison, "targetId"), std::string("home"));
  CHECK_EQ(jsonStr(comparison, "targetSetName"), std::string("Production"));
  const JsonObj saved = migrated.saveTargetSet({{"name", "Recreated"}, {"targets", JsonArr{}}}, &error);
  if (saved.empty()) failCheck(__FILE__, __LINE__, "target-set recreation failed: " + error);
}

CORE_TEST(targetSetsAndReviewWorkflow) {
  TemporaryDirectory temporary;
  ProjectStore store;
  std::string error;
  if (!store.create(temporary.string(), "Review", &error))
    failCheck(__FILE__, __LINE__, "project creation failed: " + error);
  const JsonObj saved = store.saveTargetSet(
      {{"name", "Production"}, {"description", "Public pages"},
       {"targets", JsonArr{JsonObj{{"id", "home"}, {"label", "Home"}, {"url", "https://example.com"},
                                   {"enabled", true}},
                           JsonObj{{"id", "pricing"}, {"label", "Pricing"},
                                   {"url", "https://example.com/pricing"}, {"enabled", false}}}}},
      &error);
  if (saved.empty()) failCheck(__FILE__, __LINE__, "target-set save failed: " + error);
  CHECK_EQ(store.targetSets().size(), std::size_t(1));
  CHECK_EQ(jsonArr(store.targetSet(jsonStr(saved, "id")), "targets").size(), std::size_t(2));

  JobRequest request;
  request.id = newId();
  request.urls = {"https://example.com"};
  request.profile = defaultProfile();
  CHECK_TRUE(store.insertJob(request, &error));
  const std::string artifactId = newId();
  CHECK_TRUE(store.insertArtifact(request.id,
      {{"id", artifactId}, {"url", "https://example.com"}, {"targetId", "home"},
       {"targetName", "Home"}, {"targetSetId", jsonStr(saved, "id")}, {"targetSetName", "Production"},
       {"engine", "chromium"}, {"viewportId", "desktop"}, {"viewportName", "Desktop"},
       {"captureMode", "fullPage"}, {"format", "png"}, {"relativePath", "captures/current.png"},
       {"status", "succeeded"}, {"createdAt", utcNow()}}));
  const std::string comparisonId = newId();
  CHECK_TRUE(store.insertComparison(
      {{"id", comparisonId}, {"jobId", request.id},
       {"comparisonKey", "https://example.com|chromium|desktop|fullPage|png"},
       {"currentArtifactId", artifactId}, {"status", "missing_baseline"}, {"url", "https://example.com"},
       {"targetId", "home"}, {"targetName", "Home"}, {"targetSetId", jsonStr(saved, "id")},
       {"targetSetName", "Production"}, {"engine", "chromium"}, {"viewportId", "desktop"},
       {"viewportName", "Desktop"}, {"captureMode", "fullPage"}, {"format", "png"},
       {"analysisWidth", 1440}, {"analysisHeight", 900}, {"analysisScale", 1.0},
       {"createdAt", utcNow()}}));
  CHECK_EQ(jsonStr(jsonObj(store.comparison(comparisonId), "review"), "status"),
           std::string("unreviewed"));
  const JsonObj ignored = store.setComparisonReview(comparisonId, "ignored", "Expected animation", 0, &error);
  if (ignored.empty()) failCheck(__FILE__, __LINE__, "review update failed: " + error);
  CHECK_EQ(jsonInt(jsonObj(ignored, "review"), "revision"), 1);
  CHECK_TRUE(store.setComparisonReview(comparisonId, "unreviewed", "Expected animation", 0, &error).empty());
  const JsonObj accepted =
      store.acceptComparison(comparisonId, "baselines/current.png", "Approved", 1, false, &error);
  if (accepted.empty()) failCheck(__FILE__, __LINE__, "comparison acceptance failed: " + error);
  CHECK_EQ(jsonStr(store.baseline(jsonStr(accepted, "comparisonKey")), "artifactId"), artifactId);
  CHECK_EQ(jsonInt(store.dashboard(), "needsReview"), 0);

  JsonObj schedule{{"id", "schedule"}, {"name", "Daily"}, {"enabled", true},
                   {"profileId", "default"}, {"targetSetId", jsonStr(saved, "id")},
                   {"urls", JsonArr{}},
                   {"recurrence", JsonObj{{"type", "daily"}, {"time", "09:00"}, {"timeZone", "UTC"}}},
                   {"nextRun", "2030-01-01T09:00:00.000Z"}};
  CHECK_TRUE(store.upsertSchedule(schedule, &error));
  CHECK_FALSE(store.removeTargetSet(jsonStr(saved, "id"), &error));
  CHECK_CONTAINS(error, "Daily");
}

CORE_TEST(restServerReportsRequestedPort) {
  const std::uint16_t port = unusedLoopbackPort();
  RestServer server;
  std::string error;
  if (!server.start(port, std::string(64, '0'),
                    [](const std::string &, const JsonObj &) { return JsonObj{{"ok", true}}; },
                    &error)) {
    failCheck(__FILE__, __LINE__, "REST server did not start: " + error);
  }
  CHECK_TRUE(server.isRunning());
  CHECK_EQ(server.port(), port);
  server.stop();
  CHECK_FALSE(server.isRunning());
  CHECK_EQ(server.port(), std::uint16_t(0));
}

CORE_TEST(intervalSchedule) {
  const SysTime start = mustParseTime("2026-08-14T12:00:00Z");
  const std::optional<SysTime> next =
      Scheduler::nextOccurrence({{"type", "interval"}, {"minutes", 30}}, start);
  CHECK_TIME(next, start + std::chrono::seconds(1800));
}

CORE_TEST(dailySchedule) {
  const SysTime start = mustParseTime("2026-08-14T18:00:00Z");
  const std::optional<SysTime> next = Scheduler::nextOccurrence(
      {{"type", "daily"}, {"time", "09:00"}, {"timeZone", "UTC"}}, start);
  CHECK_TIME(next, mustParseTime("2026-08-15T09:00:00Z"));
}

#if !defined(__APPLE__) && !defined(_WIN32)
namespace {

void checkZoneOffset(std::string_view zone, std::string_view timestamp, int offsetSeconds) {
  const SysTime utc = mustParseTime(timestamp);
  const auto local = TimeZone::utcToLocal(utc, zone);
  CHECK_TRUE(local.has_value());
  CHECK_TIME(TimeZone::localToUtc(*local, "UTC"), utc + std::chrono::seconds(offsetSeconds));
  CHECK_TIME(TimeZone::localToUtc(*local, zone), utc);
}

// Minimal TZif block with a single standard type and no transitions.
std::string fixedBlock(char version) {
  std::string block = "TZif";
  block.resize(44, '\0');
  block[4] = version;
  block[39] = 1; // typecnt
  block[43] = 4; // charcnt
  block.append(6, '\0');
  block.append("STD", 4);
  return block;
}

} // namespace

CORE_TEST(tzifHistoricalAndModernOffsets) {
  checkZoneOffset("America/New_York", "1969-04-27T06:59:59Z", -5 * 3600);
  checkZoneOffset("America/New_York", "1969-04-27T07:00:00Z", -4 * 3600);
  checkZoneOffset("America/New_York", "2006-03-15T12:00:00Z", -5 * 3600);
  checkZoneOffset("America/New_York", "2007-03-15T12:00:00Z", -4 * 3600);
  checkZoneOffset("Europe/Berlin", "2026-03-29T00:59:59Z", 3600);
  checkZoneOffset("Europe/Berlin", "2026-03-29T01:00:00Z", 2 * 3600);
  checkZoneOffset("Australia/Sydney", "2026-10-03T15:59:59Z", 10 * 3600);
  checkZoneOffset("Australia/Sydney", "2026-10-03T16:00:00Z", 11 * 3600);
  checkZoneOffset("Asia/Kolkata", "2026-07-15T21:00:00Z", 19800);
}

CORE_TEST(tzifFutureSeasonsAndSchedules) {
  checkZoneOffset("America/New_York", "2045-01-15T12:00:00Z", -5 * 3600);
  checkZoneOffset("America/New_York", "2045-07-15T12:00:00Z", -4 * 3600);
  checkZoneOffset("Australia/Sydney", "2045-01-15T12:00:00Z", 11 * 3600);
  checkZoneOffset("Australia/Sydney", "2045-07-15T12:00:00Z", 10 * 3600);
  checkZoneOffset("Europe/Berlin", "2045-03-26T01:00:00Z", 2 * 3600);
  checkZoneOffset("Asia/Kolkata", "2045-07-15T12:00:00Z", 19800);
  CHECK_TIME(
      Scheduler::nextOccurrence({{"type", "daily"}, {"time", "02:30"}, {"timeZone", "America/New_York"}},
                                mustParseTime("2045-03-12T05:00:00Z")),
      mustParseTime("2045-03-12T07:00:00Z"));
  CHECK_TIME(TimeZone::localToUtc({2045, 11, 5, 1, 30, 0}, "America/New_York"),
             mustParseTime("2045-11-05T05:30:00Z"));
  CHECK_TIME(TimeZone::localToUtc({2045, 4, 2, 2, 30, 0}, "Australia/Sydney"),
             mustParseTime("2045-04-01T15:30:00Z"));
}

CORE_TEST(tzifTransitionWidthsAndMalformedFiles) {
  TemporaryDirectory temp;
  ScopedEnvironment zoneDir("TZDIR", temp.string());
  // Type 0 is DST (+1 hour), type 1 is standard (UTC). Before the first
  // transition the first standard type applies, even with DST listed first.
  const auto transitionBlock = [](char version, const std::string &stamp) {
    auto block = fixedBlock(version).substr(0, 44);
    block[35] = 1;
    block[39] = 2;
    block[43] = 8;
    block += stamp;
    block.push_back('\0');
    block.append("\0\0\x0e\x10\1\0", 6);
    block.append("\0\0\0\0\0\4", 6);
    block.append("DST\0STD", 8);
    return block;
  };
  const auto v1 = transitionBlock('\0', std::string(4, '\xff'));
  CHECK_TRUE(writeTextFile(temp.path() / "Early", v1));
  checkZoneOffset("Early", "1969-12-31T23:59:58Z", 0);
  checkZoneOffset("Early", "1969-12-31T23:59:59Z", 3600);
  const auto v4 = fixedBlock('4') + transitionBlock('4', std::string("\0\0\0\1\0\0\0\0", 8)) + "\n\n";
  CHECK_TRUE(writeTextFile(temp.path() / "Late", v4));
  checkZoneOffset("Late", "2106-02-07T06:28:15Z", 0);
  checkZoneOffset("Late", "2106-02-07T06:28:16Z", 3600);

  auto badIndex = v1;
  badIndex[48] = 2;
  CHECK_TRUE(writeTextFile(temp.path() / "BadIndex", badIndex));
  CHECK_FALSE(TimeZone::isValidTimeZone("BadIndex"));
  auto badCount = v1;
  badCount[32] = '\xff';
  CHECK_TRUE(writeTextFile(temp.path() / "BadCount", badCount));
  CHECK_FALSE(TimeZone::isValidTimeZone("BadCount"));
  CHECK_TRUE(writeTextFile(temp.path() / "Truncated", v4.substr(0, v4.size() - 3)));
  CHECK_FALSE(TimeZone::isValidTimeZone("Truncated"));
}

CORE_TEST(tzifFooterRulesWithoutTransitions) {
  TemporaryDirectory temp;
  ScopedEnvironment zoneDir("TZDIR", temp.string());
  const auto addZone = [&](const char *name, const char *footer) {
    const auto block = fixedBlock('3');
    CHECK_TRUE(writeTextFile(temp.path() / name, block + block + "\n" + footer + "\n"));
  };
  addZone("Quoted", "<+0530>-5:30");
  checkZoneOffset("Quoted", "2045-01-01T00:00:00Z", 19800);
  {
    const auto root = temp.path() / "second";
    const auto block = fixedBlock('2');
    CHECK_TRUE(writeTextFile(root / "Quoted", block + block + "\nEST5EDT\n"));
    ScopedEnvironment otherDir("TZDIR", Platform::toGenericUtf8(root));
    checkZoneOffset("Quoted", "2045-07-15T12:00:00Z", -4 * 3600);
    checkZoneOffset("Quoted", "2045-01-15T12:00:00Z", -5 * 3600);
  }
  checkZoneOffset("Quoted", "2045-07-15T12:00:00Z", 19800);
  if (std::chrono::floor<std::chrono::days>(SysTime::max()) <
      std::chrono::sys_days{std::chrono::year{9998} / 1 / 1}) {
    CHECK_FALSE(TimeZone::localToUtc({9999, 1, 1}, "Quoted"));
  }
  addZone("Julian", "STD0DST-0:30:15,J60/0,J300/26");
  addZone("Ordinal", "STD0DST,59/0,300/2");
  checkZoneOffset("Julian", "2044-02-29T12:00:00Z", 0);
  checkZoneOffset("Julian", "2044-03-01T00:00:00Z", 1815);
  checkZoneOffset("Ordinal", "2044-02-29T12:00:00Z", 3600);
  addZone("Extended", "STD0DST,J1/-2,J2/26");
  checkZoneOffset("Extended", "2044-12-31T22:00:00Z", 3600);
  checkZoneOffset("Extended", "2045-01-03T00:59:59Z", 3600);
  checkZoneOffset("Extended", "2045-01-03T02:00:00Z", 0);
  addZone("BadRule", "STD0DST,M13.1.0,M10.5.0");
  CHECK_FALSE(TimeZone::isValidTimeZone("BadRule"));
  addZone("LongGap", "STD0DST-4,J1/0,J200/0");
  std::string error;
  CHECK_FALSE(TimeZone::localToUtc({2045, 1, 1}, "LongGap", &error));
  CHECK_CONTAINS(error, "does not exist");
  CHECK_TIME(TimeZone::localToUtc({2045, 1, 1, 1}, "LongGap", &error),
             mustParseTime("2045-01-01T00:00:00Z"));
  CHECK_TRUE(error.empty());
}

CORE_TEST(tzifZonePathsAndEnumeration) {
  TemporaryDirectory temp;
  const auto root = temp.path() / "zones";
  ScopedEnvironment zoneDir("TZDIR", Platform::toGenericUtf8(root));
  const auto bytes = fixedBlock('\0');
  CHECK_TRUE(writeTextFile(root / "America/Test", bytes));
  CHECK_TRUE(writeTextFile(root / "posix/Test", bytes));
  CHECK_TRUE(writeTextFile(root / "right/Test", bytes));
  CHECK_TRUE(writeTextFile(root / "zone.tab", "metadata"));
  CHECK_TRUE(writeTextFile(temp.path() / "outside", bytes));
  std::filesystem::create_symlink("America/Test", root / "Alias");
  std::filesystem::create_symlink("../outside", root / "Escape");
  for (const auto *id :
       {"", "../etc/passwd", "/etc/passwd", "America/../../UTC", "../outside", "America//Test",
        "America/./Test", "America/Test/", "America\\Test", "America/\nTest", "Escape", "zone.tab"}) {
    CHECK_FALSE(TimeZone::isValidTimeZone(id));
  }
  CHECK_FALSE(TimeZone::isValidTimeZone(std::string_view("Alias\0suffix", 12)));
  CHECK_FALSE(TimeZone::utcToLocal(SysTime{}, "Escape"));
  std::string error;
  CHECK_FALSE(TimeZone::localToUtc({}, "Escape", &error));
  CHECK_CONTAINS(error, "invalid");
  CHECK_TRUE(TimeZone::isValidTimeZone("Alias"));
  const std::vector<std::string> expected{"Alias", "America/Test", "UTC"};
  CHECK_TRUE(TimeZone::availableTimeZones() == expected);
}
#endif

CORE_TEST(weeklyMonthlyAndOnceSchedules) {
  const SysTime friday = mustParseTime("2026-08-14T18:00:00Z");
  CHECK_TIME(Scheduler::nextOccurrence(
                 {{"type", "weekly"}, {"time", "09:30"}, {"daysOfWeek", JsonArr{1, 3}},
                  {"timeZone", "UTC"}},
                 friday),
             mustParseTime("2026-08-17T09:30:00Z"));
  CHECK_TIME(Scheduler::nextOccurrence(
                 {{"type", "monthly"}, {"time", "08:00"}, {"day", "last"}, {"timeZone", "UTC"}},
                 friday),
             mustParseTime("2026-08-31T08:00:00Z"));
  const SysTime once = friday + std::chrono::seconds(3600);
  CHECK_TIME(Scheduler::nextOccurrence({{"type", "once"}, {"at", formatIsoUtc(once)}}, friday), once);
  CHECK_FALSE(Scheduler::nextOccurrence({{"type", "once"}, {"at", formatIsoUtc(friday)}}, friday)
                  .has_value());
}

CORE_TEST(contentRulesetCrud) {
  TemporaryDirectory temporary;
  ProjectStore store;
  std::string error;
  if (!store.create(temporary.string(), "Rulesets", &error))
    failCheck(__FILE__, __LINE__, "project creation failed: " + error);

  const JsonObj saved = store.saveContentRuleset(
      {{"name", "My banners"}, {"rulesText", "example.org##.cookie-banner\n! kept as-is"},
       {"actions", JsonArr{JsonObj{{"domains", JsonArr{"example.org"}},
                                   {"selector", "button#reject-all"}, {"action", "click"},
                                   {"delayMs", 250}}}}},
      &error);
  if (saved.empty()) failCheck(__FILE__, __LINE__, "ruleset save failed: " + error);
  CHECK_FALSE(jsonStr(saved, "id").empty());

  const std::string id = jsonStr(saved, "id");
  CHECK_EQ(jsonStr(store.contentRuleset(id), "name"), std::string("My banners"));
  CHECK_EQ(jsonStr(store.contentRuleset(id), "kind"), std::string("custom"));
  CHECK_EQ(store.contentRulesets().size(), std::size_t(1));

  std::string rejection;
  const JsonObj updated = store.saveContentRuleset(
      {{"id", id}, {"name", "Renamed"}, {"autoUpdate", true},
       {"rulesText", "example.org##.cookie-banner"}},
      &rejection);
  if (updated.empty()) failCheck(__FILE__, __LINE__, "ruleset update failed: " + rejection);
  CHECK_EQ(jsonStr(store.contentRuleset(id), "name"), std::string("Renamed"));
  CHECK_TRUE(jsonBool(store.contentRuleset(id), "autoUpdate"));

  CHECK_TRUE(store.saveContentRuleset(
      {{"name", "Bad"},
       {"actions", JsonArr{JsonObj{{"domains", JsonArr{"example.org"}}, {"selector", "ok"},
                                   {"action", "eval"}, {"delayMs", 0}}}}},
      &rejection).empty());
  CHECK_TRUE(store.saveContentRuleset(
      {{"name", "Bad"},
       {"actions", JsonArr{JsonObj{{"domains", JsonArr{}}, {"selector", "ok"},
                                   {"action", "click"}, {"delayMs", 0}}}}},
      &rejection).empty());
  CHECK_TRUE(store.saveContentRuleset({{"name", "Bad"}}, &rejection).empty());

  if (!store.removeContentRuleset(id, &error))
    failCheck(__FILE__, __LINE__, "ruleset removal failed: " + error);
  CHECK_TRUE(store.contentRuleset(id).empty());
}

CORE_TEST(rulesSnapshotBuilderAndJobContract) {
  TemporaryDirectory temporary;
  ProjectStore store;
  std::string error;
  if (!store.create(temporary.string(), "Snapshots", &error))
    failCheck(__FILE__, __LINE__, "project creation failed: " + error);

  CaptureProfile profile = defaultProfile();
  CHECK_TRUE(profile.contentBlocking.enabled);
  const JsonObj custom = store.saveContentRuleset(
      {{"name", "Custom"}, {"rulesText", "example.org##.banner"},
       {"actions", JsonArr{JsonObj{{"domains", JsonArr{"example.org"}},
                                   {"selector", "button.accept"}, {"action", "hide"},
                                   {"delayMs", 0}}}}},
      &error);
  profile.contentBlocking.customRulesetIds.push_back(jsonStr(custom, "id"));
  CHECK_TRUE(std::find(profile.contentBlocking.subscriptionIds.begin(),
                       profile.contentBlocking.subscriptionIds.end(),
                       "easylist-cookie") != profile.contentBlocking.subscriptionIds.end());

  const RulesetReferenceInfo reference = ContentRulesets::buildSnapshot(&store, profile, &error);
  if (!reference.enabled) failCheck(__FILE__, __LINE__, "ruleset snapshot failed: " + error);
  CHECK_EQ(reference.digest.size(), std::size_t(64));
  CHECK_TRUE(reference.relativePath.starts_with(".cybersnapper/rulesets/"));
  CHECK_TRUE(std::filesystem::exists(temporary.path() / reference.relativePath));
  CHECK_FALSE(reference.warnings.empty());
  CHECK_FALSE(reference.sources.empty());

  const std::optional<std::string> envelopeBytes =
      readTextFile(temporary.path() / reference.relativePath);
  CHECK_TRUE(envelopeBytes.has_value());
  const std::optional<JsonObj> envelope = jsonParseObj(*envelopeBytes);
  CHECK_TRUE(envelope.has_value());
  CHECK_EQ(jsonInt(*envelope, "format"), 1);
  CHECK_EQ(jsonStr(*envelope, "digest"), reference.digest);
  const std::string payload = jsonStr(*envelope, "payload");
  CHECK_EQ(nuski::core::sha256(payload), reference.digest);
  const std::optional<JsonObj> parsed = jsonParseObj(payload);
  CHECK_TRUE(parsed.has_value());
  CHECK_TRUE(jsonArrayContains(jsonArr(*parsed, "rulesText"), "example.org##.banner"));
  CHECK_EQ(jsonArr(*parsed, "actions").size(), std::size_t(1));

  const RulesetReferenceInfo repeated = ContentRulesets::buildSnapshot(&store, profile, &error);
  CHECK_EQ(repeated.digest, reference.digest);
  CHECK_EQ(repeated.relativePath, reference.relativePath);

  JobRequest request;
  request.id = newId();
  request.projectId = store.projectId();
  request.projectRoot = store.root();
  request.urls = {"https://example.org"};
  request.profile = profile;
  request.rulesetDigest = reference.digest;
  request.rulesetRelativePath = reference.relativePath;
  request.rulesetSources = reference.sources;
  request.rulesetWarnings = reference.warnings;
  const JsonObj serialized = toJson(request);
  const JsonObj rulesetJson = jsonObj(serialized, "ruleset");
  CHECK_EQ(jsonStr(rulesetJson, "digest"), reference.digest);
  CHECK_EQ(jsonStr(rulesetJson, "relativePath"), reference.relativePath);
  CHECK_FALSE(jsonHas(serialized, "rulesetDigest"));
  if (!store.insertJob(request, &error))
    failCheck(__FILE__, __LINE__, "job insertion failed: " + error);
  const JobRequest restored = jobRequestFromJson(jsonObj(store.job(request.id), "request"));
  CHECK_EQ(restored.rulesetDigest, reference.digest);
  CHECK_EQ(restored.rulesetRelativePath, reference.relativePath);
  CHECK_EQ(restored.rulesetSources.size(), reference.sources.size());
  CHECK_TRUE(restored.profile.contentBlocking.enabled);

  CaptureProfile offProfile = defaultProfile();
  offProfile.contentBlocking.enabled = false;
  CHECK_FALSE(ContentRulesets::buildSnapshot(&store, offProfile, &error).enabled);
}

CORE_TEST(rulesSnapshotUsesCachedSubscriptions) {
  TemporaryDirectory cacheRoot;
  ScopedEnvironment cacheEnvironment("XDG_CACHE_HOME", cacheRoot.string());
  ScopedEnvironment homeEnvironment("HOME", cacheRoot.string());
  ScopedEnvironment localAppDataEnvironment("LOCALAPPDATA", cacheRoot.string());
  const std::string rulesetCache = ContentRulesets::cacheDirectory();
  std::filesystem::create_directories(rulesetCache);
  const std::string listBody =
      "! EasyList Cookie fixture\n[Adblock Plus 2.0]\n||cdn.example^$script\nexample.org##.consent\n";
  CHECK_TRUE(writeTextFile(std::filesystem::path(rulesetCache) / "easylist-cookie.txt", listBody));
  const std::string digest = nuski::core::sha256(listBody);
  CHECK_TRUE(writeTextFile(std::filesystem::path(rulesetCache) / "easylist-cookie.json",
                           jsonCompact(JsonObj{{"digest", digest}, {"ruleCount", 2},
                                               {"fetchedAt", "2026-01-01T00:00:00Z"}})));

  const JsonObj status = subscriptionCacheMeta("easylist-cookie");
  CHECK_TRUE(jsonBool(status, "downloaded"));
  CHECK_EQ(jsonInt(status, "ruleCount"), 2);
  CHECK_EQ(jsonStr(status, "digest"), digest);

  TemporaryDirectory temporary;
  ProjectStore store;
  std::string error;
  if (!store.create(temporary.string(), "Cached", &error))
    failCheck(__FILE__, __LINE__, "project creation failed: " + error);

  CaptureProfile profile = defaultProfile();
  profile.contentBlocking.customRulesetIds.clear();
  profile.contentBlocking.subscriptionIds = {"easylist-cookie"};

  const RulesetReferenceInfo reference = ContentRulesets::buildSnapshot(&store, profile, &error);
  if (!reference.enabled) failCheck(__FILE__, __LINE__, "cached ruleset snapshot failed: " + error);
  CHECK_TRUE(reference.warnings.empty());
  const JsonObj source = jsonObj(reference.sources, "easylist-cookie");
  CHECK_EQ(jsonStr(source, "digest"), digest);
  CHECK_EQ(jsonStr(source, "license"), std::string("CC BY-SA 3.0"));

  const std::optional<std::string> snapshotBytes =
      readTextFile(std::filesystem::path(store.root()) / reference.relativePath);
  CHECK_TRUE(snapshotBytes.has_value());
  const std::optional<JsonObj> snapshot = jsonParseObj(*snapshotBytes);
  CHECK_TRUE(snapshot.has_value());
  const std::optional<JsonObj> payload = jsonParseObj(jsonStr(*snapshot, "payload"));
  CHECK_TRUE(payload.has_value());
  CHECK_TRUE(jsonArrayContains(jsonArr(*payload, "rulesText"), "||cdn.example^$script"));
  CHECK_EQ(jsonArr(*payload, "actions").size(), std::size_t(0));
}

CORE_TEST(browserManagerQueuesVerifiesAndCancels) {
  const std::filesystem::path node = requireNode();
  const std::string fixture =
      std::string(CYBERSNAPPER_SOURCE_ROOT) + "/native/tests/fixtures/browser-worker.cjs";
  CHECK_TRUE(std::filesystem::exists(fixture));
  TemporaryDirectory cache;
  ScopedEnvironment workerEnvironment("CYBERSNAPPER_WORKER_ENTRY", fixture);
  ScopedEnvironment nodeEnvironment("CYBERSNAPPER_NODE", Platform::toGenericUtf8(node));
  ScopedEnvironment cacheEnvironment("CYBERSNAPPER_BROWSER_CACHE", cache.string());

  nuski::EventLoop loop;
  BrowserManager manager(loop);
  int progressCount = 0;
  int finishedCount = 0;
  std::vector<nuski::ScopedConnection> connections;
  connections.push_back(manager.progressPublished.connect([&](const JsonObj &) { ++progressCount; }));
  connections.push_back(manager.finishedPublished.connect([&](const JsonObj &) { ++finishedCount; }));

  const JsonObj chromium = manager.install("chromium");
  const JsonObj duplicate = manager.install("chromium");
  CHECK_TRUE(jsonBool(duplicate, "duplicate"));
  CHECK_EQ(jsonStr(duplicate, "installId"), jsonStr(chromium, "installId"));
  const JsonObj firefox = manager.install("firefox");
  CHECK_EQ(manager.queuedCount(), 2);
  CHECK_TRUE(jsonBool(manager.cancel(jsonStr(firefox, "installId")), "cancelled"));
  CHECK_EQ(taskState(manager, jsonStr(firefox, "installId")), std::string("cancelled"));
  CHECK_TRUE(pumpUntil(loop, [&] { return finishedCount >= 2; }, 5000));
  CHECK_EQ(taskState(manager, jsonStr(chromium, "installId")), std::string("ready"));
  CHECK_TRUE(progressCount > 0);

  const JsonObj webkit = manager.verify("webkit");
  const std::string webkitId = jsonStr(webkit, "installId");
  CHECK_TRUE(pumpUntil(loop, [&] { return taskState(manager, webkitId) == "verifying"; }, 2000));
  CHECK_TRUE(jsonBool(manager.cancel(webkitId), "cancelling"));
  CHECK_TRUE(pumpUntil(loop, [&] { return taskState(manager, webkitId) == "cancelled"; }, 5000));

  const JsonObj firefoxCheck = manager.verify("firefox");
  const std::string firefoxCheckId = jsonStr(firefoxCheck, "installId");
  CHECK_TRUE(pumpUntil(loop, [&] { return taskState(manager, firefoxCheckId) == "ready"; }, 5000));
  const JsonArr firefoxLogs = jsonArr(jsonObj(manager.task(firefoxCheckId), "install"), "logs");
  for (const Json &line : firefoxLogs) {
    CHECK_FALSE(jsonValStr(line).find("browser_install_result") != std::string::npos);
  }

  const JsonObj failedWebkit = manager.install("webkit");
  const std::string failedWebkitId = jsonStr(failedWebkit, "installId");
  CHECK_TRUE(pumpUntil(loop, [&] { return taskState(manager, failedWebkitId) == "failed"; }, 5000));
  CHECK_FALSE(manager.hasPendingOperations());
}

CORE_TEST(rpcFramingRoundTripAndDisconnect) {
  constexpr std::size_t maximumPayload = 16 * 1024 * 1024;
  const std::size_t overhead = jsonCompact(JsonObj{{"data", std::string()}}).size();
  std::string frame;
  {
    JsonObj object;
    object["data"] = std::string(maximumPayload - overhead, 'x');
    frame = encodeRpcFrame(object);
  }
  CHECK_EQ(frame.size(), maximumPayload + 4);
  const std::uint32_t encodedSize =
      (static_cast<std::uint32_t>(static_cast<unsigned char>(frame[0])) << 24) |
      (static_cast<std::uint32_t>(static_cast<unsigned char>(frame[1])) << 16) |
      (static_cast<std::uint32_t>(static_cast<unsigned char>(frame[2])) << 8) |
      static_cast<std::uint32_t>(static_cast<unsigned char>(frame[3]));
  CHECK_EQ(encodedSize, static_cast<std::uint32_t>(maximumPayload));
  {
    JsonObj object;
    object["data"] = std::string(maximumPayload - overhead + 1, 'x');
    CHECK_TRUE(encodeRpcFrame(object).empty());
  }

  ScopedRpcEndpoint endpoint;
  nuski::EventLoop loop;
  RpcServer server(loop);
  std::string error;
  if (!server.listen(endpoint.endpoint(),
                     [](const std::string &method, const JsonObj &params) {
                       if (method == "echo") return params;
                       return JsonObj{{"_error", JsonObj{{"code", "unknown_method"},
                                                         {"message", "Unknown method"},
                                                         {"status", 404}}}};
                     },
                     &error)) {
    failCheck(__FILE__, __LINE__, "RPC listen failed: " + error);
  }

  RpcClient client(loop);
  std::vector<nuski::ScopedConnection> connections;
  bool disconnected = false;
  connections.push_back(client.disconnected.connect([&] { disconnected = true; }));
  client.connectToAgent(endpoint.endpoint());
  CHECK_TRUE(client.isConnected());
  CHECK_TRUE(pumpUntil(loop, [&] { return server.connectionCount() == 1; }, 1000));

  bool responseReady = false;
  JsonObj response;
  JsonObj responseError;
  client.call("echo", {{"echo", "round-trip"}, {"number", 7}},
              [&](const JsonObj &result, const JsonObj &callError) {
                response = result;
                responseError = callError;
                responseReady = true;
              });
  CHECK_TRUE(pumpUntil(loop, [&] { return responseReady; }, 2000));
  CHECK_TRUE(responseError.empty());
  CHECK_EQ(jsonStr(response, "echo"), std::string("round-trip"));
  CHECK_EQ(jsonInt(response, "number"), 7);

  std::atomic_bool blockingDone{false};
  JsonObj blockingResult;
  std::string blockingError;
  ThreadJoiner blockingThread;
  blockingThread.emplace([&] {
    blockingResult =
        blockingRpcCall(endpoint.endpoint(), "echo", {{"blocking", true}}, 3000, &blockingError);
    blockingDone.store(true);
  });
  CHECK_TRUE(pumpUntil(loop, [&] { return blockingDone.load(); }, 4000));
  blockingThread.joinAll();
  if (!blockingError.empty()) failCheck(__FILE__, __LINE__, "blocking RPC failed: " + blockingError);
  CHECK_TRUE(jsonBool(blockingResult, "blocking"));

  bool eventReady = false;
  std::string eventName;
  JsonObj eventData;
  connections.push_back(client.eventReceived.connect([&](const std::string &name, const JsonObj &data) {
    eventName = name;
    eventData = data;
    eventReady = true;
  }));
  server.broadcast("notice", {{"answer", 42}});
  CHECK_TRUE(pumpUntil(loop, [&] { return eventReady; }, 1000));
  CHECK_EQ(eventName, std::string("notice"));
  CHECK_EQ(jsonInt(eventData, "answer"), 42);

  bool pendingFinished = false;
  JsonObj pendingError;
  client.call("neverAnswered", {}, [&](const JsonObj &, const JsonObj &callError) {
    pendingError = callError;
    pendingFinished = true;
  });
  server.close();
  CHECK_TRUE(pumpUntil(loop, [&] { return pendingFinished; }, 2000));
  CHECK_TRUE(disconnected);
  CHECK_FALSE(client.isConnected());
  CHECK_EQ(jsonStr(pendingError, "code"), std::string("disconnected"));
}

CORE_TEST(asyncProcessDrainAndOrphanGrace) {
  const std::filesystem::path node = requireNode();
  nuski::EventLoop loop;

  {
    AsyncProcess process(loop);
    std::string stdoutBytes;
    std::string stderrBytes;
    bool finished = false;
    int exitCode = -1;
    bool crashed = true;
    std::vector<nuski::ScopedConnection> connections;
    connections.push_back(process.stdoutChunk.connect(
        [&](std::string_view chunk) { stdoutBytes.append(chunk); }));
    connections.push_back(process.stderrChunk.connect(
        [&](std::string_view chunk) { stderrBytes.append(chunk); }));
    connections.push_back(process.finished.connect([&](int code, bool abnormal) {
      finished = true;
      exitCode = code;
      crashed = abnormal;
    }));
    AsyncProcessSpec spec;
    spec.program = node;
    spec.arguments = {"-e", "process.stdout.write('x'.repeat(131072))"};
    std::string error;
    if (!process.start(spec, &error))
      failCheck(__FILE__, __LINE__, "drain child did not start: " + error);
    CHECK_TRUE(pumpUntil(loop, [&] { return finished; }, 5000));
    CHECK_EQ(exitCode, 0);
    CHECK_FALSE(crashed);
    CHECK_EQ(stdoutBytes.size(), std::size_t(131072));
    CHECK_TRUE(stderrBytes.empty());
  }

  TemporaryDirectory temporary;
  const std::filesystem::path pidFile = temporary.path() / "grandchild.pid";
  AsyncProcess orphanProcess(loop);
  bool orphanFinished = false;
  int orphanExitCode = -1;
  bool orphanCrashed = true;
  std::vector<nuski::ScopedConnection> orphanConnections;
  orphanConnections.push_back(orphanProcess.finished.connect([&](int code, bool abnormal) {
    orphanFinished = true;
    orphanExitCode = code;
    orphanCrashed = abnormal;
  }));
  const std::string orphanScript =
      "const {spawn}=require('child_process');"
      "const fs=require('fs');"
      "const child=spawn(process.execPath,['-e','setTimeout(()=>{},30000)'],"
      "{stdio:['ignore','inherit','inherit']});"
      "fs.writeFileSync(process.env.ORPHAN_PID_FILE,String(child.pid));"
      "child.unref();";
  AsyncProcessSpec orphanSpec;
  orphanSpec.program = node;
  orphanSpec.arguments = {"-e", orphanScript};
  orphanSpec.environmentOverlay = {{"ORPHAN_PID_FILE", Platform::toGenericUtf8(pidFile)}};
  std::string orphanError;
  if (!orphanProcess.start(orphanSpec, &orphanError))
    failCheck(__FILE__, __LINE__, "orphan child did not start: " + orphanError);
  CHECK_TRUE(pumpUntil(loop, [&] { return orphanFinished; }, 5000));
  CHECK_EQ(orphanExitCode, 0);
  CHECK_FALSE(orphanCrashed);

#ifndef _WIN32
  const std::optional<std::string> pidText = readTextFile(pidFile);
  CHECK_TRUE(pidText.has_value());
  const std::int64_t pid = std::stoll(Platform::trim(*pidText));
  const bool exited = waitForProcessExit(pid, 2000);
  if (!exited && processExists(pid)) ::kill(static_cast<pid_t>(pid), SIGKILL);
  CHECK_TRUE(exited);
#endif
}

CORE_TEST(ipPolicySsrfBoundaryMatrix) {
  for (const std::string_view rejected : {
           "0.0.0.1", "10.0.0.1", "100.64.0.1", "127.0.0.1", "169.254.1.1",
           "172.16.0.1", "172.31.255.255", "192.0.0.1", "192.0.2.1", "192.168.1.1",
           "198.18.0.1", "198.51.100.1", "203.0.113.1", "224.0.0.1", "255.255.255.255",
           "::", "::1", "fc00::1", "fd12::1", "fe80::1", "ff02::1", "2001:db8::1",
           "100::1", "2002::1", "2001::1", "64:ff9b::808:808", "64:ff9b:1::1",
           "::ffff:10.0.0.1", "::ffff:127.0.0.1", "::ffff:169.254.1.1", "not-an-ip",
       }) {
    CHECK_FALSE(IpPolicy::isGlobalIpLiteral(rejected));
  }
  for (const std::string_view accepted : {
           "1.1.1.1", "8.8.8.8", "9.9.9.9", "2606:4700:4700::1111",
           "2001:4860:4860::8888", "::ffff:8.8.8.8",
       }) {
    CHECK_TRUE(IpPolicy::isGlobalIpLiteral(accepted));
  }
}

CORE_TEST(jsonNumericCoercionTimeDstAndSettingsPermissions) {
  JsonObj values;
  values["integer"] = static_cast<std::int64_t>(42);
  values["realIntegral"] = 42.9;
  values["negativeReal"] = -3.25;
  values["smallInteger"] = static_cast<std::int64_t>(7);
  values["outOfRange"] = 1e30;
  CHECK_EQ(jsonInt64(values, "integer", -1), std::int64_t(42));
  CHECK_EQ(jsonInt64(values, "realIntegral", -1), std::int64_t(42));
  CHECK_EQ(jsonInt64(values, "negativeReal", -1), std::int64_t(-3));
  CHECK_EQ(jsonInt64(values, "outOfRange", -1), std::int64_t(-1));
  CHECK_EQ(jsonDouble(values, "integer", -1.0), 42.0);
  CHECK_EQ(jsonDouble(values, "realIntegral", -1.0), 42.9);
  CHECK_EQ(jsonInt(values, "smallInteger", -1), 7);
  CHECK_EQ(jsonInt(values, "outOfRange", -1), -1);

  CHECK_TRUE(TimeZone::isValidTimeZone("America/New_York"));
  const CivilDateTime springGap{2026, 3, 8, 2, 30, 0};
  std::string timeError;
  const std::optional<SysTime> spring =
      TimeZone::localToUtc(springGap, "America/New_York", &timeError);
  CHECK_TRUE(spring.has_value());
  CHECK_EQ(formatIsoUtc(*spring), std::string("2026-03-08T07:00:00Z"));
  const std::optional<CivilDateTime> springLocal = TimeZone::utcToLocal(*spring, "America/New_York");
  CHECK_TRUE(springLocal.has_value());
  CHECK_EQ(springLocal->hour, 3);
  CHECK_EQ(springLocal->minute, 0);

  const CivilDateTime fallFold{2026, 11, 1, 1, 30, 0};
  const std::optional<SysTime> fall =
      TimeZone::localToUtc(fallFold, "America/New_York", &timeError);
  CHECK_TRUE(fall.has_value());
  CHECK_EQ(formatIsoUtc(*fall), std::string("2026-11-01T05:30:00Z"));
  const std::optional<CivilDateTime> fallLocal = TimeZone::utcToLocal(*fall, "America/New_York");
  CHECK_TRUE(fallLocal.has_value());
  CHECK_EQ(fallLocal->hour, 1);
  CHECK_EQ(fallLocal->minute, 30);

  TemporaryDirectory temporary;
  const std::filesystem::path settingsPath = temporary.path() / "settings" / "agent.json";
  {
    AppSettings settings(settingsPath, true);
    settings.setString("api/tokenHash", "secret");
    settings.setInt("api/port", 39071);
    std::string error;
    if (!settings.sync(&error)) failCheck(__FILE__, __LINE__, "settings sync failed: " + error);
  }
  expectOwnerOnlyFile(settingsPath, __FILE__, __LINE__);
  AppSettings reloaded(settingsPath, true);
  CHECK_EQ(reloaded.getString("api/tokenHash"), std::string("secret"));
  CHECK_EQ(reloaded.getInt("api/port"), 39071);
}

CORE_TEST(agentServiceLoopGateAndRestShutdown) {
  const std::uint16_t port = unusedLoopbackPort();
  const std::filesystem::path settingsPath = AppSettings::defaultAgentSettingsPath();
  CHECK_TRUE(writeTextFile(settingsPath, jsonCompact(JsonObj{{"api", JsonObj{{"port", int(port)}}}})));

  std::mutex startMutex;
  std::condition_variable startedCondition;
  bool requestPosted = false;
  nuski::EventLoop loop;
  AgentService service(loop);
  std::string error;
  if (!service.start(&error)) failCheck(__FILE__, __LINE__, "agent service start failed: " + error);
  const JsonObj enabled = service.handle("api.setEnabled", {{"enabled", true}});
  if (jsonHas(enabled, "_error")) {
    failCheck(__FILE__, __LINE__,
              "REST enable failed: " + jsonStr(jsonObj(enabled, "_error"), "message"));
  }
  CHECK_TRUE(jsonBool(enabled, "enabled"));
  CHECK_EQ(jsonInt(enabled, "port"), int(port));
  expectOwnerOnlyFile(settingsPath, __FILE__, __LINE__);

  // Leave the owner loop blocked until shutdown. Before the direct callers
  // start, the REST worker is the only source of a cross-thread post.
  const auto token = jsonStr(enabled, "token");
  CHECK_FALSE(token.empty());
  LoopbackSocket http;
  loop.runOnce(0);
  loop.setWaitHook({}, [&] {
    std::lock_guard lock(startMutex);
    requestPosted = true;
    startedCondition.notify_one();
  });
  requestProjects(http, port, token);
  {
    std::unique_lock lock(startMutex);
    CHECK_TRUE(startedCondition.wait_for(lock, std::chrono::seconds(2),
                                         [&] { return requestPosted; }));
  }
  loop.setWaitHook({});

  constexpr int callCount = 8;
  std::vector<JsonObj> results(static_cast<std::size_t>(callCount));
  int started = 0;
  AgentCallerThreads callers(service);
  for (int index = 0; index < callCount; ++index) {
    callers.emplace([&, index] {
      {
        std::lock_guard lock(startMutex);
        ++started;
      }
      startedCondition.notify_one();
      results[static_cast<std::size_t>(index)] = service.invokeThreadSafe("agent.ping", {});
    });
  }
  {
    std::unique_lock lock(startMutex);
    CHECK_TRUE(startedCondition.wait_for(lock, std::chrono::seconds(2),
                                         [&] { return started == callCount; }));
  }

  const auto shutdownStarted = std::chrono::steady_clock::now();
  callers.shutdownAndJoin();
  const auto shutdownElapsed = std::chrono::steady_clock::now() - shutdownStarted;
  CHECK_TRUE(shutdownElapsed < std::chrono::seconds(2));
  std::string response;
  char buffer[1024];
  for (;;) {
    const auto received = ::recv(http.fd(), buffer, sizeof(buffer), 0);
    CHECK_TRUE(received >= 0);
    if (received == 0) break;
    response.append(buffer, static_cast<std::size_t>(received));
  }
  CHECK_TRUE(response.starts_with("HTTP/1.1 503 "));
  CHECK_CONTAINS(response, "agent_stopping");
  for (const JsonObj &result : results) {
    CHECK_EQ(jsonStr(jsonObj(result, "_error"), "code"), std::string("agent_stopping"));
  }
  CHECK_FALSE(jsonBool(service.handle("api.status", {}), "enabled"));
}

int main() {
  int failed = 0;
  TemporaryDirectory isolatedRoot;
  IsolatedEnvironment isolatedEnvironment(isolatedRoot.path());
  std::cout << "cybersnapper-core-tests: running " << testRegistry().size() << " tests\n";
  for (const TestCase &test : testRegistry()) {
    std::cout << "[ RUN      ] " << test.name << '\n';
    try {
      test.function();
      std::cout << "[       OK ] " << test.name << '\n';
    } catch (const std::exception &error) {
      ++failed;
      std::cout << "[  FAILED  ] " << test.name << " — " << error.what() << '\n';
    } catch (...) {
      ++failed;
      std::cout << "[  FAILED  ] " << test.name << " — unknown exception\n";
    }
  }
  if (temporaryDirectoryCount() != 1) {
    ++failed;
    std::cout << "[  FAILED  ] temporary directory leak detected\n";
  }
  std::cout << "cybersnapper-core-tests: " << (failed ? "FAILED" : "PASSED") << " ("
            << testRegistry().size() << " tests, " << failed << " failures)\n";
  return failed ? 1 : 0;
}
