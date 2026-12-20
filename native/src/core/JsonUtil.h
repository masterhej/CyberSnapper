#pragma once

#include <nuski/core/json.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace CyberSnapper {

using Json = nuski::core::JsonValue;
using JsonObj = nuski::core::JsonValue::Object;
using JsonArr = nuski::core::JsonValue::Array;

// Type-safe accessors over nuski::core::JsonValue.
// IMPORTANT: Always use these numeric accessors instead of raw getIf<double>()
// or getIf<int64_t>() because JsonValue stores integers and doubles distinctly.
const Json *jsonFind(const JsonObj &obj, std::string_view key);
bool jsonHas(const JsonObj &obj, std::string_view key);
bool jsonIsNull(const JsonObj &obj, std::string_view key);

std::string jsonStr(const JsonObj &obj, std::string_view key, const std::string &fallback = {});
bool jsonBool(const JsonObj &obj, std::string_view key, bool fallback = false);
int jsonInt(const JsonObj &obj, std::string_view key, int fallback = 0);
std::int64_t jsonInt64(const JsonObj &obj, std::string_view key, std::int64_t fallback = 0);
double jsonDouble(const JsonObj &obj, std::string_view key, double fallback = 0.0);
JsonObj jsonObj(const JsonObj &obj, std::string_view key);
JsonArr jsonArr(const JsonObj &obj, std::string_view key);

std::string jsonValStr(const Json &val, const std::string &fallback = {});
bool jsonValBool(const Json &val, bool fallback = false);
std::int64_t jsonValInt64(const Json &val, std::int64_t fallback = 0);
double jsonValDouble(const Json &val, double fallback = 0.0);
JsonObj jsonValObj(const Json &val);
JsonArr jsonValArr(const Json &val);

JsonArr stringListToJson(const std::vector<std::string> &items);
std::vector<std::string> jsonToStringList(const JsonArr &arr);
std::vector<std::string> jsonStrList(const JsonObj &obj, std::string_view key);

std::string jsonCompact(const Json &value);
std::string jsonCompact(const JsonObj &obj);
std::string jsonCompact(const JsonArr &arr);
std::string jsonIndented(const Json &value, unsigned indent = 2);
std::string jsonIndented(const JsonObj &obj, unsigned indent = 2);

std::optional<JsonObj> jsonParseObj(std::string_view text, std::string *error = nullptr);
std::optional<JsonArr> jsonParseArr(std::string_view text, std::string *error = nullptr);
std::optional<Json> jsonParse(std::string_view text, std::string *error = nullptr);

} // namespace CyberSnapper
