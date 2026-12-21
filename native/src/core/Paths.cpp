#include "core/Paths.h"

#include "core/PlatformUtil.h"

#include <nuski/core/crypto.h>
#include <nuski/core/fs.h>

#include <cerrno>
#include <fstream>
#include <string_view>
#include <system_error>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace CyberSnapper::Paths {

namespace {

std::string clean(const std::filesystem::path &path) { return Platform::toGenericUtf8(path); }

std::filesystem::path pathFromUtf8(std::string_view value) {
#ifdef _WIN32
  if (value.empty()) return {};
  const auto *first = reinterpret_cast<const char8_t *>(value.data());
  return std::filesystem::path(std::u8string_view(first, value.size()));
#else
  return std::filesystem::path(value);
#endif
}

std::filesystem::path temporaryDirectory() {
  std::error_code error;
  const std::filesystem::path path = std::filesystem::temp_directory_path(error);
  return error ? std::filesystem::path("/tmp") : path;
}

bool makeDirectories(const std::filesystem::path &path) {
  std::error_code error;
  if (std::filesystem::is_directory(path, error)) return true;
  error.clear();
  return std::filesystem::create_directories(path, error) || std::filesystem::is_directory(path, error);
}

std::string ensurePath(const std::filesystem::path &path, const std::filesystem::path &fallback) {
  std::filesystem::path selected = path.empty() ? fallback : path;
  makeDirectories(selected);
  return clean(selected);
}

std::filesystem::path organizationApp(const std::filesystem::path &base) {
  return base / "CyberBrand" / "CyberSnapper";
}

std::filesystem::path homeDirectory() { return nuski::core::StandardPaths::homeDir(); }

std::filesystem::path dataHome() {
#ifdef _WIN32
  const std::string local = Platform::getEnv("LOCALAPPDATA");
  if (!local.empty()) return pathFromUtf8(local);
  return homeDirectory() / "AppData" / "Local";
#elif defined(__APPLE__)
  return homeDirectory() / "Library" / "Application Support";
#else
  const std::string data = Platform::getEnv("XDG_DATA_HOME");
  const std::filesystem::path dataPath = pathFromUtf8(data);
  if (!data.empty() && dataPath.is_absolute()) return dataPath;
  return homeDirectory() / ".local" / "share";
#endif
}

std::filesystem::path absolutePath(const std::filesystem::path &path) {
  std::error_code error;
  const std::filesystem::path absolute = std::filesystem::absolute(path, error);
  return error ? path : absolute;
}

std::string existingCandidate(const std::vector<std::string> &candidates) {
  for (const std::string &candidate : candidates) {
    if (candidate.empty()) continue;
    std::error_code error;
    const std::filesystem::path candidatePath = pathFromUtf8(candidate);
    if (!std::filesystem::exists(candidatePath, error)) continue;
    const std::filesystem::path absolute = absolutePath(candidatePath);
    return clean(absolute.lexically_normal());
  }
  return {};
}

std::filesystem::path applicationDirectory() {
  const std::filesystem::path executable = Platform::currentExecutablePath();
  if (!executable.empty()) return executable.parent_path();
  std::error_code error;
  const std::filesystem::path current = std::filesystem::current_path(error);
  return error ? std::filesystem::path{} : current;
}

#ifndef _WIN32
std::string runtimeUserSuffix() {
  return std::to_string(static_cast<unsigned long long>(::getuid()));
}

std::filesystem::path userRuntimeDirectory(const std::filesystem::path &base) {
  return base / ("cybersnapper-" + runtimeUserSuffix());
}

bool secureRuntimePermissions(const std::filesystem::path &path) {
  std::string native = path.native();
  while (native.size() > 1 && native.back() == '/') native.pop_back();
  if (native.empty()) return false;
  struct stat info {};
  if (::lstat(native.c_str(), &info) != 0) return false;
  if (!S_ISDIR(info.st_mode) || info.st_uid != ::getuid()) return false;
  return ::chmod(native.c_str(), 0700) == 0;
}

bool prepareRuntimeDirectory(const std::filesystem::path &path) {
  makeDirectories(path);
  return secureRuntimePermissions(path);
}
#endif

std::filesystem::path parseXdgPicturesDirectory() {
#if defined(_WIN32) || defined(__APPLE__)
  return {};
#else
  const std::filesystem::path home = homeDirectory();
  std::filesystem::path config = nuski::core::StandardPaths::configDir();
  if (config.empty()) config = home / ".config";
  std::ifstream input(config / "user-dirs.dirs");
  std::string line;
  while (std::getline(input, line)) {
    constexpr std::string_view prefix = "XDG_PICTURES_DIR=";
    if (!line.starts_with(prefix)) continue;
    std::string value = line.substr(prefix.size());
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
      value = value.substr(1, value.size() - 2);
    }
    constexpr std::string_view homeToken = "$HOME";
    if (value.starts_with(homeToken)) value = clean(home) + value.substr(homeToken.size());
    const std::filesystem::path pictures = pathFromUtf8(value);
    if (!value.empty() && pictures.is_absolute()) return pictures;
  }
  return {};
#endif
}

std::filesystem::path picturesDirectory() {
#ifdef __APPLE__
  return homeDirectory() / "Pictures";
#elif defined(_WIN32)
  return homeDirectory() / "Pictures";
#else
  const std::filesystem::path xdg = parseXdgPicturesDirectory();
  return xdg.empty() ? homeDirectory() / "Pictures" : xdg;
#endif
}

bool copyDirectoryContents(const std::filesystem::path &source, const std::filesystem::path &destination) {
  std::error_code error;
  if (!std::filesystem::is_directory(source, error) || !makeDirectories(destination)) return false;
  std::filesystem::recursive_directory_iterator iterator(
      source, std::filesystem::directory_options::skip_permission_denied, error);
  if (error) return false;
  const std::filesystem::recursive_directory_iterator end;
  for (; iterator != end; iterator.increment(error)) {
    if (error) return false;
    const std::filesystem::path sourcePath = iterator->path();
    const std::filesystem::path relative = sourcePath.lexically_relative(source);
    if (relative.empty()) continue;
    const std::filesystem::path destinationPath = destination / relative;
    std::error_code statusError;
    const std::filesystem::file_status status = iterator->status(statusError);
    if (statusError) return false;
    const std::filesystem::file_type type = status.type();
    if (type == std::filesystem::file_type::directory) {
      if (!makeDirectories(destinationPath)) return false;
      continue;
    }
    if (type != std::filesystem::file_type::regular) continue;
    if (!makeDirectories(destinationPath.parent_path())) return false;
    std::error_code copyError;
    if (!std::filesystem::exists(destinationPath, copyError) &&
        !std::filesystem::copy_file(sourcePath, destinationPath, std::filesystem::copy_options::none, copyError)) {
      return false;
    }
    copyError.clear();
    std::filesystem::permissions(destinationPath, status.permissions(),
                                 std::filesystem::perm_options::replace, copyError);
  }
  return true;
}

bool directoryEmpty(const std::filesystem::path &path) {
  std::error_code error;
  const std::filesystem::directory_iterator it(path, error);
  return !error && it == std::filesystem::directory_iterator();
}

std::string cleanOverride(const std::string &value) {
  return clean(pathFromUtf8(value).lexically_normal());
}

} // namespace

std::string appConfigDir() {
  const std::filesystem::path base = nuski::core::StandardPaths::configDir();
  const std::filesystem::path fallback = temporaryDirectory() / "CyberSnapper" / "config";
  return ensurePath(base.empty() ? std::filesystem::path{} : organizationApp(base), fallback);
}

std::string appDataDir() {
  const std::filesystem::path base = dataHome();
  const std::filesystem::path fallback = temporaryDirectory() / "CyberSnapper" / "data";
  return ensurePath(base.empty() ? std::filesystem::path{} : organizationApp(base), fallback);
}

std::string cacheDir() {
  const std::filesystem::path base = nuski::core::StandardPaths::cacheDir();
  const std::filesystem::path fallback = temporaryDirectory() / "CyberSnapper" / "cache";
  return ensurePath(base.empty() ? std::filesystem::path{} : organizationApp(base), fallback);
}

std::string runtimeDir() {
  std::filesystem::path selected;
#ifndef _WIN32
  bool systemRuntime = false;
#ifdef __linux__
  const std::string xdgRuntime = Platform::getEnv("XDG_RUNTIME_DIR");
  const std::filesystem::path xdgPath = pathFromUtf8(xdgRuntime);
  if (!xdgRuntime.empty() && xdgPath.is_absolute()) {
    selected = xdgPath;
    systemRuntime = true;
  }
#endif
#endif
  if (selected.empty()) {
#ifdef _WIN32
    selected = temporaryDirectory() / "CyberSnapper" / "runtime";
#else
    selected = userRuntimeDirectory(temporaryDirectory());
#endif
  }
  makeDirectories(selected);
#ifndef _WIN32
  bool ready = secureRuntimePermissions(selected);
  if (!ready && systemRuntime) {
    selected = userRuntimeDirectory(temporaryDirectory());
    ready = prepareRuntimeDirectory(selected);
  }
  if (!ready) return {};
#endif
  return clean(selected);
}

std::string defaultProjectRoot() {
  const std::string overridden = Platform::getEnv("CYBERSNAPPER_DEFAULT_PROJECT");
  if (!overridden.empty()) return clean(absolutePath(pathFromUtf8(overridden)).lexically_normal());
  std::filesystem::path pictures = picturesDirectory();
  if (pictures.empty()) pictures = homeDirectory();
  return clean(pictures / "CyberSnapper" / "Quick Captures");
}

std::string agentServerName() {
  const std::string overridden = Platform::getEnv("CYBERSNAPPER_AGENT_SERVER");
  std::string endpoint;
  if (!overridden.empty()) {
    endpoint = cleanOverride(overridden);
  } else {
    const std::string identity = clean(homeDirectory()) + "cyberbrand.net";
    const std::string suffix = nuski::core::sha256(identity).substr(0, 12);
    const std::string name = "net.cyberbrand.CyberSnapper.Agent.v2." + suffix;
#ifdef _WIN32
    endpoint = name;
#else
    // Filesystem sockets can be permissioned by the runtime directory and are
    // visible across process launch contexts.
    const std::string runtime = runtimeDir();
    if (!runtime.empty()) endpoint = clean(pathFromUtf8(runtime) / (name + ".sock"));
    if (endpoint.empty() || endpoint.size() >= 104) {
      const std::filesystem::path fallback = userRuntimeDirectory(std::filesystem::path("/tmp"));
      if (!prepareRuntimeDirectory(fallback)) return {};
      endpoint = clean(fallback / ("cs-" + suffix + ".sock"));
    }
#endif
  }
#ifndef _WIN32
  if (endpoint.size() >= 104) return {};
#endif
  return endpoint;
}

std::string agentExecutable() {
  const std::string env = Platform::getEnv("CYBERSNAPPER_AGENT");
  const std::filesystem::path appDir = applicationDirectory();
#ifdef _WIN32
  const std::string name = "cybersnapper-agent.exe";
#else
  const std::string name = "cybersnapper-agent";
#endif
  const std::string found = existingCandidate({env, clean(appDir / name), clean(appDir / ".." / "bin" / name)});
  return found.empty() ? name : found;
}

std::string guiExecutable() {
  const std::string env = Platform::getEnv("CYBERSNAPPER_GUI");
  const std::filesystem::path appDir = applicationDirectory();
#ifdef _WIN32
  const std::string name = "CyberSnapper.exe";
#else
  const std::string name = "CyberSnapper";
#endif
  const std::string found = existingCandidate({env, clean(appDir / name), clean(appDir / ".." / "bin" / name)});
  return found.empty() ? name : found;
}

std::string workerEntry() {
  const std::string env = Platform::getEnv("CYBERSNAPPER_WORKER_ENTRY");
  const std::filesystem::path appDir = applicationDirectory();
  const std::string source = std::string(CYBERSNAPPER_SOURCE_ROOT) + "/worker/dist/main.cjs";
#ifdef __APPLE__
  const std::string resources = clean(appDir / ".." / "Resources" / "worker" / "main.cjs");
#else
  const std::string resources = clean(appDir / ".." / "share" / "cybersnapper" / "worker" / "main.cjs");
#endif
  return existingCandidate({env, source, resources, clean(appDir / "worker" / "main.cjs")});
}

std::string nodeExecutable() {
  const std::string env = Platform::getEnv("CYBERSNAPPER_NODE");
  const std::filesystem::path appDir = applicationDirectory();
#ifdef _WIN32
  const std::string bundled = clean(appDir / "runtime" / "node.exe");
#elif defined(__APPLE__)
  const std::string bundled = clean(appDir / ".." / "Resources" / "runtime" / "node");
#else
  const std::string bundled = clean(appDir / ".." / "lib" / "cybersnapper" / "runtime" / "node");
#endif
  const std::string found = existingCandidate({env, bundled});
  return found.empty() ? "node" : found;
}

std::string browserCacheDir() {
  const std::string overridden = Platform::getEnv("CYBERSNAPPER_BROWSER_CACHE");
  if (!overridden.empty()) {
    const std::filesystem::path overriddenPath = pathFromUtf8(overridden);
    makeDirectories(overriddenPath);
    return clean(overriddenPath.lexically_normal());
  }
  const std::string version = CYBERSNAPPER_VERSION;
  const std::string major = version.substr(0, version.find('.'));
  const std::filesystem::path writable = pathFromUtf8(appDataDir()) / "browsers" / ("v" + major);
  makeDirectories(writable);
  const std::filesystem::path appDir = applicationDirectory();
#ifdef _WIN32
  const std::filesystem::path bundled = appDir / "browsers";
#elif defined(__APPLE__)
  const std::filesystem::path bundled = appDir / ".." / "Resources" / "browsers";
#else
  const std::filesystem::path bundled = appDir / ".." / "share" / "cybersnapper" / "browsers";
#endif
  std::error_code error;
  if (std::filesystem::is_directory(bundled, error) && directoryEmpty(writable)) {
    copyDirectoryContents(bundled, writable);
  }
  return clean(writable);
}

bool ensureDirectory(const std::string &path, std::string *error) {
  if (makeDirectories(pathFromUtf8(path))) return true;
  if (error) *error = "Could not create directory: " + path;
  return false;
}

} // namespace CyberSnapper::Paths
