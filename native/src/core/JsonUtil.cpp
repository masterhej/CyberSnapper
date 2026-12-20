#include "core/JsonUtil.h"

#include <cmath>
#include <limits>

namespace CyberSnapper {

namespace {

std::optional<std::int64_t> integerValue(const Json &value) {
  if (const auto *integer = value.getIf<std::int64_t>()) return *integer;
  const auto *real = value.getIf<double>();
  if (!real || !std::isfinite(*real)) return std::nullopt;
  const double truncated = std::trunc(*real);
  constexpr double minimum = -9223372036854775808.0;
  constexpr double maximumExclusive = 9223372036854775808.0;
  if (truncated < minimum || truncated >= maximumExclusive) return std::nullopt;
  return static_cast<std::int64_t>(truncated);
}

std::optional<double> realValue(const Json &value) {
  if (const auto *real = value.getIf<double>()) return *real;
  if (const auto *integer = value.getIf<std::int64_t>()) return static_cast<double>(*integer);
  return std::nullopt;
}

void assignParseError(const nuski::core::ParseError &failure, std::string *error) {
  if (!error) return;
  *error = failure.message + " at line " + std::to_string(failure.line) + ", column " +
           std::to_string(failure.column);
}

} // namespace

const Json *jsonFind(const JsonObj &obj, std::string_view key) {
  const auto it = obj.find(std::string(key));
  return it == obj.end() ? nullptr : &it->second;
}

bool jsonHas(const JsonObj &obj, std::string_view key) { return jsonFind(obj, key) != nullptr; }

bool jsonIsNull(const JsonObj &obj, std::string_view key) {
  const Json *value = jsonFind(obj, key);
  return value && value->type() == Json::Type::Null;
}

std::string jsonStr(const JsonObj &obj, std::string_view key, const std::string &fallback) {
  const Json *value = jsonFind(obj, key);
  return value ? jsonValStr(*value, fallback) : fallback;
}

bool jsonBool(const JsonObj &obj, std::string_view key, bool fallback) {
  const Json *value = jsonFind(obj, key);
  return value ? jsonValBool(*value, fallback) : fallback;
}

int jsonInt(const JsonObj &obj, std::string_view key, int fallback) {
  const Json *value = jsonFind(obj, key);
  if (!value) return fallback;
  const std::optional<std::int64_t> integer = integerValue(*value);
  if (!integer || *integer < std::numeric_limits<int>::min() ||
      *integer > std::numeric_limits<int>::max()) {
    return fallback;
  }
  return static_cast<int>(*integer);
}

std::int64_t jsonInt64(const JsonObj &obj, std::string_view key, std::int64_t fallback) {
  const Json *value = jsonFind(obj, key);
  if (!value) return fallback;
  return integerValue(*value).value_or(fallback);
}

double jsonDouble(const JsonObj &obj, std::string_view key, double fallback) {
  const Json *value = jsonFind(obj, key);
  if (!value) return fallback;
  return realValue(*value).value_or(fallback);
}

JsonObj jsonObj(const JsonObj &obj, std::string_view key) {
  const Json *value = jsonFind(obj, key);
  return value ? jsonValObj(*value) : JsonObj{};
}

JsonArr jsonArr(const JsonObj &obj, std::string_view key) {
  const Json *value = jsonFind(obj, key);
  return value ? jsonValArr(*value) : JsonArr{};
}

std::string jsonValStr(const Json &val, const std::string &fallback) {
  if (const auto *text = val.getIf<std::string>()) return *text;
  return fallback;
}

bool jsonValBool(const Json &val, bool fallback) {
  if (const auto *boolean = val.getIf<bool>()) return *boolean;
  return fallback;
}

std::int64_t jsonValInt64(const Json &val, std::int64_t fallback) {
  return integerValue(val).value_or(fallback);
}

double jsonValDouble(const Json &val, double fallback) { return realValue(val).value_or(fallback); }

JsonObj jsonValObj(const Json &val) {
  if (const auto *object = val.getIf<JsonObj>()) return *object;
  return {};
}

JsonArr jsonValArr(const Json &val) {
  if (const auto *array = val.getIf<JsonArr>()) return *array;
  return {};
}

JsonArr stringListToJson(const std::vector<std::string> &items) {
  JsonArr out;
  out.reserve(items.size());
  for (const std::string &item : items) out.emplace_back(item);
  return out;
}

std::vector<std::string> jsonToStringList(const JsonArr &arr) {
  std::vector<std::string> out;
  out.reserve(arr.size());
  for (const Json &entry : arr) {
    if (const auto *text = entry.getIf<std::string>()) out.push_back(*text);
  }
  return out;
}

std::vector<std::string> jsonStrList(const JsonObj &obj, std::string_view key) {
  return jsonToStringList(jsonArr(obj, key));
}

std::string jsonCompact(const Json &value) { return value.serialize(0); }
std::string jsonCompact(const JsonObj &obj) { return Json(obj).serialize(0); }
std::string jsonCompact(const JsonArr &arr) { return Json(arr).serialize(0); }
std::string jsonIndented(const Json &value, unsigned indent) { return value.serialize(indent); }
std::string jsonIndented(const JsonObj &obj, unsigned indent) { return Json(obj).serialize(indent); }

std::optional<Json> jsonParse(std::string_view text, std::string *error) {
  if (error) error->clear();
  nuski::core::ParseError failure;
  std::optional<Json> parsed = Json::parse(text, &failure);
  if (!parsed) assignParseError(failure, error);
  return parsed;
}

std::optional<JsonObj> jsonParseObj(std::string_view text, std::string *error) {
  std::optional<Json> parsed = jsonParse(text, error);
  if (!parsed) return std::nullopt;
  if (const auto *object = parsed->getIf<JsonObj>()) return *object;
  if (error) *error = "Expected a JSON object";
  return std::nullopt;
}

std::optional<JsonArr> jsonParseArr(std::string_view text, std::string *error) {
  std::optional<Json> parsed = jsonParse(text, error);
  if (!parsed) return std::nullopt;
  if (const auto *array = parsed->getIf<JsonArr>()) return *array;
  if (error) *error = "Expected a JSON array";
  return std::nullopt;
}

} // namespace CyberSnapper
