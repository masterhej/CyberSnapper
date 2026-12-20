#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace CyberSnapper::Platform {

std::string getEnv(std::string_view name);
bool hasEnv(std::string_view name);
bool setEnv(std::string_view name, std::string_view value);
bool unsetEnv(std::string_view name);

std::vector<std::uint8_t> secureRandomBytes(std::size_t count);
std::string base64UrlEncode(const std::uint8_t *data, std::size_t size);
bool constantTimeEqual(std::string_view a, std::string_view b);

std::string trim(std::string_view text);
std::string toLowerAscii(std::string_view text);
std::string toUpperAscii(std::string_view text);
bool startsWith(std::string_view text, std::string_view prefix);
bool endsWith(std::string_view text, std::string_view suffix);
bool containsInsensitive(std::string_view haystack, std::string_view needle);
std::vector<std::string> split(std::string_view text, char delim, bool skipEmpty = false);
std::vector<std::string> splitLines(std::string_view text);
std::string join(const std::vector<std::string> &items, std::string_view sep);
std::string replaceAll(std::string text, std::string_view from, std::string_view to);

// Truncates a UTF-8 string cleanly at codepoint boundary matching UTF-16 code unit budget.
std::string truncateUtf16Units(std::string_view text, std::size_t maxUnits);

// Compares dotted numeric semantic versions (e.g. "2.4.1" vs "2.4.0").
// Returns <0 if a < b, 0 if equal, >0 if a > b.
int compareVersions(std::string_view a, std::string_view b);

// Reads an entire file into a UTF-8/byte string.
std::optional<std::string> readFileBytes(const std::filesystem::path &path,
                                         std::string *error = nullptr);
// Writes file atomically using nuski::core::AtomicFile.
bool writeFileAtomic(const std::filesystem::path &path, std::string_view bytes,
                     std::string *error = nullptr, bool ownerOnlyPermissions = false);

// Returns current process executable path.
std::filesystem::path currentExecutablePath();

// Opens a local file/directory or external http/https URL in the OS shell.
bool openDesktopPath(const std::filesystem::path &path, std::string *error = nullptr);
bool openDesktopUrl(std::string_view url, std::string *error = nullptr);

// Cross-platform non-privileged login autostart for cybersnapper-agent --headless.
bool autostartEnabled();
bool setAutostartEnabled(bool enabled, const std::filesystem::path &agentExecutable,
                         std::string *error = nullptr);

// Normalizes path to forward-slash lexical/canonical UTF-8 string matching Qt conventions.
std::string toGenericUtf8(const std::filesystem::path &path);

// Checks whether child resolves strictly inside (or equal to) root.
bool isPathInsideRoot(const std::filesystem::path &root, const std::filesystem::path &candidate);

} // namespace CyberSnapper::Platform
