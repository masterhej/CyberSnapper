#include "core/PlatformUtil.h"

#include <nuski/core/fs.h>
#include <nuski/core/process.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cctype>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <system_error>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/random.h>
#endif
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#endif

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace CyberSnapper::Platform {

namespace {

bool asciiSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

#ifdef _WIN32

std::wstring wideFromUtf8(std::string_view text) {
  if (text.empty()) return {};
  if (text.size() > static_cast<std::size_t>(INT_MAX)) return {};
  const int inputSize = static_cast<int>(text.size());
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), inputSize, nullptr, 0);
  if (size <= 0) return {};
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  if (MultiByteToWideChar(CP_UTF8, 0, text.data(), inputSize, out.data(), size) != size) return {};
  return out;
}

std::string utf8FromWide(std::wstring_view text) {
  if (text.empty()) return {};
  if (text.size() > static_cast<std::size_t>(INT_MAX)) return {};
  const int inputSize = static_cast<int>(text.size());
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), inputSize, nullptr, 0, nullptr, nullptr);
  if (size <= 0) return {};
  std::string out(static_cast<std::size_t>(size), '\0');
  if (WideCharToMultiByte(CP_UTF8, 0, text.data(), inputSize, out.data(), size, nullptr, nullptr) != size) {
    return {};
  }
  return out;
}

std::string pathUtf8(const std::filesystem::path &path) { return utf8FromWide(path.native()); }
std::string genericPathUtf8(const std::filesystem::path &path) { return utf8FromWide(path.generic_wstring()); }

#else

std::string pathUtf8(const std::filesystem::path &path) { return path.native(); }
std::string genericPathUtf8(const std::filesystem::path &path) { return path.generic_string(); }

#endif

bool pathExists(const std::filesystem::path &path) {
  std::error_code error;
  return std::filesystem::exists(path, error);
}

bool createDirectories(const std::filesystem::path &path) {
  std::error_code error;
  if (std::filesystem::is_directory(path, error)) return true;
  error.clear();
  return std::filesystem::create_directories(path, error) || std::filesystem::is_directory(path, error);
}

struct Utf8CodePoint {
  std::size_t bytes = 1;
  std::uint32_t codePoint = 0xfffd;
  bool valid = false;
};

Utf8CodePoint decodeUtf8(std::string_view text, std::size_t pos) {
  const auto lead = static_cast<unsigned char>(text[pos]);
  if (lead < 0x80) return {1, lead, true};
  std::size_t size = 0;
  std::uint32_t value = 0;
  std::uint32_t minimum = 0;
  if (lead >= 0xc2 && lead <= 0xdf) {
    size = 2;
    value = lead & 0x1f;
    minimum = 0x80;
  } else if (lead >= 0xe0 && lead <= 0xef) {
    size = 3;
    value = lead & 0x0f;
    minimum = 0x800;
  } else if (lead >= 0xf0 && lead <= 0xf4) {
    size = 4;
    value = lead & 0x07;
    minimum = 0x10000;
  } else {
    return {};
  }
  if (pos + size > text.size()) return {};
  for (std::size_t i = 1; i < size; ++i) {
    const auto continuation = static_cast<unsigned char>(text[pos + i]);
    if ((continuation & 0xc0) != 0x80) return {};
    value = (value << 6) | (continuation & 0x3f);
  }
  if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return {};
  return {size, value, true};
}

void appendReplacement(std::string &out) { out += "\xef\xbf\xbd"; }

std::string xmlEscape(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    switch (c) {
    case '&': out += "&amp;"; break;
    case '<': out += "&lt;"; break;
    case '>': out += "&gt;"; break;
    case '"': out += "&quot;"; break;
    case '\'': out += "&apos;"; break;
    default: out += c; break;
    }
  }
  return out;
}

std::filesystem::path autostartPath() {
#if defined(_WIN32)
  return {};
#elif defined(__APPLE__)
  return nuski::core::StandardPaths::homeDir() / "Library/LaunchAgents/net.cyberbrand.CyberSnapper.Agent.plist";
#else
  if (!getEnv("XDG_CONFIG_HOME").empty()) {
    return nuski::core::StandardPaths::configDir() / "autostart" / "cybersnapper-agent.desktop";
  }
  return nuski::core::StandardPaths::homeDir() / ".config" / "autostart" / "cybersnapper-agent.desktop";
#endif
}

#ifdef _WIN32
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"CyberSnapperAgent";

std::string windowsError(DWORD code) {
  return "Windows error " + std::to_string(static_cast<unsigned long>(code));
}
#endif

bool shellOpenTarget(const std::string &target, std::string *error) {
  if (error) error->clear();
#ifdef _WIN32
  const std::wstring file = wideFromUtf8(target);
  if (file.empty()) {
    if (error) *error = "The target path is invalid";
    return false;
  }
  SHELLEXECUTEINFOW info{};
  info.cbSize = sizeof(info);
  info.lpVerb = L"open";
  info.lpFile = file.c_str();
  info.nShow = SW_SHOWNORMAL;
  if (ShellExecuteExW(&info) && reinterpret_cast<INT_PTR>(info.hInstApp) > 32) return true;
  const DWORD code = GetLastError();
  if (error) *error = code == ERROR_SUCCESS ? "The operating system could not open the target"
                                            : windowsError(code);
  return false;
#else
#ifdef __APPLE__
  const std::string opener = "open";
#else
  const std::string opener = "xdg-open";
#endif
  if (!nuski::core::Process::spawnDetached(opener, {target}, {}, error)) return false;
  return true;
#endif
}

} // namespace

std::string getEnv(std::string_view name) {
  if (name.empty() || name.find('=') != std::string_view::npos) return {};
#ifdef _WIN32
  const std::wstring wideName = wideFromUtf8(name);
  if (wideName.empty()) return {};
  const DWORD size = GetEnvironmentVariableW(wideName.c_str(), nullptr, 0);
  if (size == 0) return {};
  std::wstring value(size, L'\0');
  const DWORD read = GetEnvironmentVariableW(wideName.c_str(), value.data(), size);
  if (read == 0 || read >= size) return {};
  value.resize(read);
  return utf8FromWide(value);
#else
  const std::string copy(name);
  const char *value = std::getenv(copy.c_str());
  return value ? std::string(value) : std::string{};
#endif
}

bool hasEnv(std::string_view name) {
  if (name.empty() || name.find('=') != std::string_view::npos) return false;
#ifdef _WIN32
  const std::wstring wideName = wideFromUtf8(name);
  return !wideName.empty() && GetEnvironmentVariableW(wideName.c_str(), nullptr, 0) != 0;
#else
  const std::string copy(name);
  return std::getenv(copy.c_str()) != nullptr;
#endif
}

bool setEnv(std::string_view name, std::string_view value) {
  if (name.empty() || name.find('=') != std::string_view::npos) return false;
#ifdef _WIN32
  const std::wstring wideName = wideFromUtf8(name);
  const std::wstring wideValue = wideFromUtf8(value);
  return !wideName.empty() && SetEnvironmentVariableW(wideName.c_str(), wideValue.c_str()) != 0;
#else
  const std::string copiedName(name);
  const std::string copiedValue(value);
  return ::setenv(copiedName.c_str(), copiedValue.c_str(), 1) == 0;
#endif
}

bool unsetEnv(std::string_view name) {
  if (name.empty() || name.find('=') != std::string_view::npos) return false;
#ifdef _WIN32
  const std::wstring wideName = wideFromUtf8(name);
  return !wideName.empty() && SetEnvironmentVariableW(wideName.c_str(), nullptr) != 0;
#else
  const std::string copy(name);
  return ::unsetenv(copy.c_str()) == 0;
#endif
}

std::vector<std::uint8_t> secureRandomBytes(std::size_t count) {
  std::vector<std::uint8_t> out(count);
  if (count == 0) return out;
#ifdef _WIN32
  if (count > static_cast<std::size_t>(ULONG_MAX)) return {};
  if (BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(out.size()),
                      BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
    return {};
  }
  return out;
#else
  std::size_t written = 0;
#ifdef __linux__
  while (written < count) {
    const ssize_t amount = ::getrandom(out.data() + written, count - written, 0);
    if (amount > 0) {
      written += static_cast<std::size_t>(amount);
      continue;
    }
    if (amount < 0 && errno == EINTR) continue;
    if (amount < 0 && errno == ENOSYS) break;
    return {};
  }
  if (written == count) return out;
#endif
  const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return {};
  while (written < count) {
    const ssize_t amount = ::read(fd, out.data() + written, count - written);
    if (amount > 0) {
      written += static_cast<std::size_t>(amount);
      continue;
    }
    if (amount < 0 && errno == EINTR) continue;
    ::close(fd);
    return {};
  }
  if (::close(fd) != 0) return {};
  return out;
#endif
}

std::string base64UrlEncode(const std::uint8_t *data, std::size_t size) {
  static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  std::size_t reserve = size;
  if (size <= (std::numeric_limits<std::size_t>::max() - 2) / 4) reserve = (size * 4 + 2) / 3;
  out.reserve(reserve);
  for (std::size_t i = 0; i < size; i += 3) {
    const std::uint32_t first = data[i];
    const bool hasSecond = i + 1 < size;
    const bool hasThird = i + 2 < size;
    const std::uint32_t second = hasSecond ? data[i + 1] : 0;
    const std::uint32_t third = hasThird ? data[i + 2] : 0;
    const std::uint32_t block = (first << 16) | (second << 8) | third;
    out += alphabet[(block >> 18) & 0x3f];
    out += alphabet[(block >> 12) & 0x3f];
    if (hasSecond) out += alphabet[(block >> 6) & 0x3f];
    if (hasThird) out += alphabet[block & 0x3f];
  }
  return out;
}

bool constantTimeEqual(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  volatile unsigned char difference = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    difference = static_cast<unsigned char>(difference |
                                            (static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i])));
  }
  return difference == 0;
}

std::string trim(std::string_view text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && asciiSpace(text[begin])) ++begin;
  while (end > begin && asciiSpace(text[end - 1])) --end;
  return std::string(text.substr(begin, end - begin));
}

std::string toLowerAscii(std::string_view text) {
  std::string out(text);
  for (char &c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

std::string toUpperAscii(std::string_view text) {
  std::string out(text);
  for (char &c : out) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  }
  return out;
}

bool startsWith(std::string_view text, std::string_view prefix) { return text.starts_with(prefix); }
bool endsWith(std::string_view text, std::string_view suffix) { return text.ends_with(suffix); }

bool containsInsensitive(std::string_view haystack, std::string_view needle) {
  if (needle.empty()) return true;
  if (needle.size() > haystack.size()) return false;
  const auto foldAscii = [](unsigned char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<unsigned char>(c - 'A' + 'a') : c;
  };
  for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
    bool same = true;
    for (std::size_t j = 0; j < needle.size(); ++j) {
      const auto a = static_cast<unsigned char>(haystack[i + j]);
      const auto b = static_cast<unsigned char>(needle[j]);
      if (foldAscii(a) != foldAscii(b)) {
        same = false;
        break;
      }
    }
    if (same) return true;
  }
  return false;
}

std::vector<std::string> split(std::string_view text, char delim, bool skipEmpty) {
  std::vector<std::string> out;
  std::size_t begin = 0;
  while (begin <= text.size()) {
    const std::size_t end = text.find(delim, begin);
    const std::string_view part = text.substr(begin, end == std::string_view::npos ? end : end - begin);
    if (!skipEmpty || !part.empty()) out.emplace_back(part);
    if (end == std::string_view::npos) break;
    begin = end + 1;
  }
  return out;
}

std::vector<std::string> splitLines(std::string_view text) {
  std::vector<std::string> lines = split(text, '\n');
  for (std::string &line : lines) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
  }
  return lines;
}

std::string join(const std::vector<std::string> &items, std::string_view sep) {
  std::string out;
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (i != 0) out += sep;
    out += items[i];
  }
  return out;
}

std::string replaceAll(std::string text, std::string_view from, std::string_view to) {
  if (from.empty()) return text;
  std::size_t pos = 0;
  while ((pos = text.find(from, pos)) != std::string::npos) {
    text.replace(pos, from.size(), to);
    pos += to.size();
  }
  return text;
}

std::string truncateUtf16Units(std::string_view text, std::size_t maxUnits) {
  std::string out;
  const std::size_t reserve = maxUnits <= std::numeric_limits<std::size_t>::max() / 4
                                  ? std::min(text.size(), maxUnits * 4)
                                  : text.size();
  out.reserve(reserve);
  std::size_t units = 0;
  std::size_t pos = 0;
  while (pos < text.size()) {
    const Utf8CodePoint decoded = decodeUtf8(text, pos);
    const std::size_t cost = decoded.valid && decoded.codePoint > 0xffff ? 2 : 1;
    if (units + cost > maxUnits) break;
    if (decoded.valid) out.append(text.substr(pos, decoded.bytes));
    else appendReplacement(out);
    units += cost;
    pos += decoded.bytes;
  }
  return out;
}

int compareVersions(std::string_view a, std::string_view b) {
  const std::vector<std::string> left = split(a, '.');
  const std::vector<std::string> right = split(b, '.');
  const std::size_t count = std::max(left.size(), right.size());
  for (std::size_t i = 0; i < count; ++i) {
    auto component = [](const std::vector<std::string> &parts, std::size_t index) {
      if (index >= parts.size()) return std::string("0");
      std::size_t length = 0;
      while (length < parts[index].size() && parts[index][length] >= '0' && parts[index][length] <= '9') ++length;
      std::string digits = parts[index].substr(0, length);
      const std::size_t significant = digits.find_first_not_of('0');
      if (significant == std::string::npos) return std::string("0");
      return digits.substr(significant);
    };
    const std::string x = component(left, i);
    const std::string y = component(right, i);
    if (x.size() != y.size()) return x.size() < y.size() ? -1 : 1;
    if (x != y) return x < y ? -1 : 1;
  }
  return 0;
}

std::optional<std::string> readFileBytes(const std::filesystem::path &path, std::string *error) {
  if (error) error->clear();
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    if (error) *error = "Could not open file: " + pathUtf8(path);
    return std::nullopt;
  }
  std::string bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
  if (input.bad()) {
    if (error) *error = "Could not read file: " + pathUtf8(path);
    return std::nullopt;
  }
  return bytes;
}

bool writeFileAtomic(const std::filesystem::path &path, std::string_view bytes, std::string *error,
                     bool ownerOnlyPermissions) {
  if (error) error->clear();
  nuski::core::AtomicFile file(path);
  if (!file.append(bytes, error)) return false;
  if (!file.commit(false, error)) return false;
#ifndef _WIN32
  if (ownerOnlyPermissions) {
    std::error_code permissionError;
    std::filesystem::permissions(path,
                                 std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace, permissionError);
    if (permissionError) {
      if (error) *error = permissionError.message();
      return false;
    }
  }
#else
  (void)ownerOnlyPermissions;
#endif
  return true;
}

std::filesystem::path currentExecutablePath() {
#ifdef _WIN32
  std::vector<wchar_t> buffer(260);
  for (;;) {
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) return {};
    if (length < buffer.size() - 1) return std::filesystem::path(std::wstring(buffer.data(), length));
    buffer.resize(buffer.size() * 2);
    if (buffer.size() > 32768) return {};
  }
#elif defined(__APPLE__)
  std::vector<char> buffer(1024);
  uint32_t size = static_cast<uint32_t>(buffer.size());
  if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
    buffer.resize(size);
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) return {};
  }
  std::error_code error;
  const std::filesystem::path resolved = std::filesystem::weakly_canonical(buffer.data(), error);
  return error ? std::filesystem::path(buffer.data()) : resolved;
#else
  std::vector<char> buffer(1024);
  for (;;) {
    const ssize_t length = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
    if (length < 0) return {};
    if (static_cast<std::size_t>(length) < buffer.size() - 1) {
      return std::filesystem::path(std::string(buffer.data(), static_cast<std::size_t>(length)));
    }
    buffer.resize(buffer.size() * 2);
    if (buffer.size() > 65536) return {};
  }
#endif
}

bool openDesktopPath(const std::filesystem::path &path, std::string *error) {
  if (error) error->clear();
  if (path.empty()) {
    if (error) *error = "The target path is empty";
    return false;
  }
  std::error_code ec;
  std::filesystem::path absolute = std::filesystem::absolute(path, ec);
  if (ec) absolute = path;
  return shellOpenTarget(pathUtf8(absolute), error);
}

bool openDesktopUrl(std::string_view url, std::string *error) {
  if (error) error->clear();
  const std::string lowered = toLowerAscii(url);
  const bool allowed = startsWith(lowered, "https://") || startsWith(lowered, "http://");
  const bool whitespace = std::any_of(url.begin(), url.end(), asciiSpace);
  if (!allowed || whitespace) {
    if (error) *error = "Only explicit http and https URLs can be opened";
    return false;
  }
  return shellOpenTarget(std::string(url), error);
}

bool autostartEnabled() {
#ifdef _WIN32
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return false;
  DWORD type = 0;
  const LONG result = RegQueryValueExW(key, kRunValue, nullptr, &type, nullptr, nullptr);
  RegCloseKey(key);
  return result == ERROR_SUCCESS;
#else
  return pathExists(autostartPath());
#endif
}

bool setAutostartEnabled(bool enabled, const std::filesystem::path &agentExecutable, std::string *error) {
  if (error) error->clear();
#ifdef _WIN32
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE | KEY_QUERY_VALUE,
                      nullptr, &key, nullptr) != ERROR_SUCCESS) {
    if (error) *error = "Could not update the Windows startup entry";
    return false;
  }
  LONG result = ERROR_SUCCESS;
  if (enabled) {
    std::wstring command = L"\"" + agentExecutable.native() + L"\" --headless";
    result = RegSetValueExW(key, kRunValue, 0, REG_SZ,
                            reinterpret_cast<const BYTE *>(command.c_str()),
                            static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
  } else {
    result = RegDeleteValueW(key, kRunValue);
    if (result == ERROR_FILE_NOT_FOUND) result = ERROR_SUCCESS;
  }
  RegCloseKey(key);
  if (result == ERROR_SUCCESS) return true;
  if (error) *error = "Could not update the Windows startup entry";
  return false;
#else
  const std::filesystem::path destination = autostartPath();
  if (!enabled) {
    std::error_code removeError;
    if (!pathExists(destination)) return true;
    if (std::filesystem::remove(destination, removeError)) return true;
    if (error) *error = "Could not remove the login startup file";
    return false;
  }
  if (!createDirectories(destination.parent_path())) {
    if (error) *error = "Could not create directory: " + pathUtf8(destination.parent_path());
    return false;
  }
  const std::string executable = pathUtf8(agentExecutable);
#ifdef __APPLE__
  const std::string contents =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
      "<plist version=\"1.0\"><dict><key>Label</key><string>net.cyberbrand.CyberSnapper.Agent</string>"
      "<key>ProgramArguments</key><array><string>" + xmlEscape(executable) +
      "</string><string>--headless</string></array>"
      "<key>RunAtLoad</key><true/></dict></plist>\n";
#else
  const std::string escaped = replaceAll(replaceAll(executable, "\\", "\\\\"), "\"", "\\\"");
  const std::string contents = "[Desktop Entry]\nType=Application\nName=CyberSnapper Agent\nExec=\"" + escaped +
                               "\" --headless\nX-GNOME-Autostart-enabled=true\n";
#endif
  return writeFileAtomic(destination, contents, error);
#endif
}

std::string toGenericUtf8(const std::filesystem::path &path) {
  if (path.empty()) return {};
  const std::filesystem::path normalized = path.lexically_normal();
  std::string out = genericPathUtf8(normalized);
  const std::string root = genericPathUtf8(normalized.root_path());
  while (out.size() > root.size() && !out.empty() && out.back() == '/') out.pop_back();
  return out;
}

bool isPathInsideRoot(const std::filesystem::path &root, const std::filesystem::path &candidate) {
  if (root.empty() || candidate.empty()) return false;
  auto resolve = [](const std::filesystem::path &input) -> std::optional<std::filesystem::path> {
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(input, error);
    if (error) return std::nullopt;
    error.clear();
    const std::filesystem::path resolved = std::filesystem::weakly_canonical(absolute, error);
    if (error) return std::nullopt;
    return resolved;
  };
  const std::optional<std::filesystem::path> resolvedRoot = resolve(root);
  const std::optional<std::filesystem::path> resolvedCandidate = resolve(candidate);
  if (!resolvedRoot || !resolvedCandidate) return false;
  std::string rootText = toGenericUtf8(*resolvedRoot);
  std::string candidateText = toGenericUtf8(*resolvedCandidate);
#ifdef _WIN32
  rootText = toLowerAscii(rootText);
  candidateText = toLowerAscii(candidateText);
#endif
  if (rootText.empty() || candidateText.empty()) return false;
  if (candidateText == rootText) return true;
  if (rootText.back() != '/') rootText += '/';
  return candidateText.size() > rootText.size() && candidateText.compare(0, rootText.size(), rootText) == 0;
}

} // namespace CyberSnapper::Platform
