#pragma once

#include "core/JsonUtil.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace CyberSnapper {

// Atomic JSON-backed key/value settings store replacing QSettings.
// Supports dotted/slash keys (e.g., "projects/recentRoots", "api/port").
class AppSettings final {
public:
  explicit AppSettings(std::filesystem::path filePath, bool ownerOnly = false);

  static std::filesystem::path defaultAgentSettingsPath();
  static std::filesystem::path defaultUiSettingsPath();

  void reload();
  bool sync(std::string *error = nullptr);

  bool contains(std::string_view key) const;
  void remove(std::string_view key);
  void removeGroup(std::string_view prefix);

  std::string getString(std::string_view key, const std::string &fallback = {}) const;
  bool getBool(std::string_view key, bool fallback = false) const;
  int getInt(std::string_view key, int fallback = 0) const;
  double getDouble(std::string_view key, double fallback = 0.0) const;
  std::vector<std::string> getStringList(std::string_view key) const;
  JsonObj getObject(std::string_view key) const;

  void setString(std::string_view key, const std::string &value);
  void setBool(std::string_view key, bool value);
  void setInt(std::string_view key, int value);
  void setDouble(std::string_view key, double value);
  void setStringList(std::string_view key, const std::vector<std::string> &values);
  void setObject(std::string_view key, const JsonObj &value);

  const std::filesystem::path &path() const noexcept { return m_path; }

private:
  std::filesystem::path m_path;
  bool m_ownerOnly = false;
  JsonObj m_data;
};

} // namespace CyberSnapper
