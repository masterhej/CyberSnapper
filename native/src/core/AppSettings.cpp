#include "core/AppSettings.h"

#include "core/PlatformUtil.h"

#include <nuski/core/fs.h>

#include <limits>
#include <system_error>

namespace CyberSnapper {

namespace {

std::vector<std::string> keySegments(std::string_view key) {
  std::vector<std::string> segments;
  std::size_t begin = 0;
  while (begin <= key.size()) {
    std::size_t end = begin;
    while (end < key.size() && key[end] != '/' && key[end] != '.') ++end;
    if (end > begin) segments.emplace_back(key.substr(begin, end - begin));
    if (end == key.size()) break;
    begin = end + 1;
  }
  return segments;
}

const Json *nestedFind(const JsonObj &root, const std::vector<std::string> &segments) {
  if (segments.empty()) return nullptr;
  const JsonObj *object = &root;
  const Json *value = nullptr;
  for (std::size_t i = 0; i < segments.size(); ++i) {
    const auto it = object->find(segments[i]);
    if (it == object->end()) return nullptr;
    value = &it->second;
    if (i + 1 == segments.size()) return value;
    object = value->getIf<JsonObj>();
    if (!object) return nullptr;
  }
  return value;
}

const Json *findValue(const JsonObj &root, std::string_view key) {
  const std::vector<std::string> segments = keySegments(key);
  if (const Json *nested = nestedFind(root, segments)) return nested;
  const auto flat = root.find(std::string(key));
  return flat == root.end() ? nullptr : &flat->second;
}

void assignValue(JsonObj &root, const std::vector<std::string> &segments, Json value) {
  if (segments.empty()) return;
  JsonObj *object = &root;
  for (std::size_t i = 0; i + 1 < segments.size(); ++i) {
    Json &entry = (*object)[segments[i]];
    if (entry.type() != Json::Type::Object) entry = JsonObj{};
    object = entry.getIf<JsonObj>();
  }
  (*object)[segments.back()] = std::move(value);
}

bool removeNested(JsonObj &object, const std::vector<std::string> &segments, std::size_t index) {
  if (index >= segments.size()) return false;
  const auto it = object.find(segments[index]);
  if (it == object.end()) return false;
  if (index + 1 == segments.size()) {
    object.erase(it);
    return true;
  }
  JsonObj *child = it->second.getIf<JsonObj>();
  if (!child) return false;
  const bool removed = removeNested(*child, segments, index + 1);
  if (child->empty()) object.erase(it);
  return removed;
}

void eraseNestedAndFlat(JsonObj &root, std::string_view key) {
  const std::vector<std::string> segments = keySegments(key);
  if (!segments.empty()) removeNested(root, segments, 0);
  root.erase(std::string(key));
}

bool createParent(const std::filesystem::path &path, std::string *error) {
  const std::filesystem::path parent = path.parent_path();
  if (parent.empty()) return true;
  std::error_code ec;
  if (std::filesystem::is_directory(parent, ec)) return true;
  ec.clear();
  if (std::filesystem::create_directories(parent, ec) || std::filesystem::is_directory(parent, ec)) return true;
  if (error) *error = "Could not create directory: " + Platform::toGenericUtf8(parent);
  return false;
}

} // namespace

AppSettings::AppSettings(std::filesystem::path filePath, bool ownerOnly)
    : m_path(std::move(filePath)), m_ownerOnly(ownerOnly) {
  reload();
}

std::filesystem::path AppSettings::defaultAgentSettingsPath() {
  return nuski::core::StandardPaths::configDir() / "CyberBrand" / "CyberSnapper" / "agent.json";
}

std::filesystem::path AppSettings::defaultUiSettingsPath() {
  return nuski::core::StandardPaths::configDir() / "CyberBrand" / "CyberSnapper" / "ui.json";
}

void AppSettings::reload() {
  m_data.clear();
  const std::optional<std::string> bytes = Platform::readFileBytes(m_path);
  if (!bytes) return;
  if (std::optional<JsonObj> parsed = jsonParseObj(*bytes)) m_data = std::move(*parsed);
}

bool AppSettings::sync(std::string *error) {
  if (error) error->clear();
  if (!createParent(m_path, error)) return false;
  return Platform::writeFileAtomic(m_path, jsonIndented(m_data, 2) + '\n', error, m_ownerOnly);
}

bool AppSettings::contains(std::string_view key) const { return findValue(m_data, key) != nullptr; }

void AppSettings::remove(std::string_view key) {
  if (key.empty()) {
    m_data.clear();
    return;
  }
  eraseNestedAndFlat(m_data, key);
}

void AppSettings::removeGroup(std::string_view prefix) {
  if (prefix.empty()) {
    m_data.clear();
    return;
  }
  std::string copied(prefix);
  while (!copied.empty() && (copied.back() == '/' || copied.back() == '.')) copied.pop_back();
  if (copied.empty()) {
    m_data.clear();
    return;
  }
  eraseNestedAndFlat(m_data, copied);
  if (copied != prefix) m_data.erase(std::string(prefix));
  for (auto it = m_data.begin(); it != m_data.end();) {
    const bool slashChild = it->first.size() > copied.size() + 1 &&
                            it->first.compare(0, copied.size(), copied) == 0 &&
                            (it->first[copied.size()] == '/' || it->first[copied.size()] == '.');
    it = slashChild ? m_data.erase(it) : std::next(it);
  }
}

std::string AppSettings::getString(std::string_view key, const std::string &fallback) const {
  const Json *value = findValue(m_data, key);
  return value ? jsonValStr(*value, fallback) : fallback;
}

bool AppSettings::getBool(std::string_view key, bool fallback) const {
  const Json *value = findValue(m_data, key);
  return value ? jsonValBool(*value, fallback) : fallback;
}

int AppSettings::getInt(std::string_view key, int fallback) const {
  const Json *value = findValue(m_data, key);
  if (!value) return fallback;
  const std::int64_t integer = jsonValInt64(*value, fallback);
  if (integer < std::numeric_limits<int>::min() || integer > std::numeric_limits<int>::max()) return fallback;
  return static_cast<int>(integer);
}

double AppSettings::getDouble(std::string_view key, double fallback) const {
  const Json *value = findValue(m_data, key);
  return value ? jsonValDouble(*value, fallback) : fallback;
}

std::vector<std::string> AppSettings::getStringList(std::string_view key) const {
  const Json *value = findValue(m_data, key);
  if (!value) return {};
  if (const auto *array = value->getIf<JsonArr>()) return jsonToStringList(*array);
  if (const auto *text = value->getIf<std::string>()) return text->empty() ? std::vector<std::string>{} : std::vector<std::string>{*text};
  return {};
}

JsonObj AppSettings::getObject(std::string_view key) const {
  const Json *value = findValue(m_data, key);
  return value ? jsonValObj(*value) : JsonObj{};
}

void AppSettings::setString(std::string_view key, const std::string &value) {
  eraseNestedAndFlat(m_data, key);
  assignValue(m_data, keySegments(key), value);
}

void AppSettings::setBool(std::string_view key, bool value) {
  eraseNestedAndFlat(m_data, key);
  assignValue(m_data, keySegments(key), value);
}

void AppSettings::setInt(std::string_view key, int value) {
  eraseNestedAndFlat(m_data, key);
  assignValue(m_data, keySegments(key), static_cast<std::int64_t>(value));
}

void AppSettings::setDouble(std::string_view key, double value) {
  eraseNestedAndFlat(m_data, key);
  assignValue(m_data, keySegments(key), value);
}

void AppSettings::setStringList(std::string_view key, const std::vector<std::string> &values) {
  eraseNestedAndFlat(m_data, key);
  assignValue(m_data, keySegments(key), stringListToJson(values));
}

void AppSettings::setObject(std::string_view key, const JsonObj &value) {
  eraseNestedAndFlat(m_data, key);
  assignValue(m_data, keySegments(key), value);
}

} // namespace CyberSnapper
