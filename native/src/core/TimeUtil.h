#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace CyberSnapper {

using SysTime = std::chrono::system_clock::time_point;

std::string formatIsoUtc(SysTime tp, bool withMillis = false);
std::optional<SysTime> parseIsoUtc(std::string_view iso);
std::string formatLocalDisplay(std::string_view isoUtc);
std::string formatLocalDisplay(SysTime tp);
std::int64_t steadyNowMs();
std::int64_t systemNowMs();

struct CivilDateTime {
  int year = 1970;
  int month = 1;  // 1..12
  int day = 1;    // 1..31
  int hour = 0;   // 0..23
  int minute = 0; // 0..59
  int second = 0; // 0..59
};

int daysInMonth(int year, int month);
// ISO day of week: 1 = Monday .. 7 = Sunday.
int isoDayOfWeek(int year, int month, int day);

namespace TimeZone {

std::string systemTimeZoneId();
bool isValidTimeZone(std::string_view ianaId);
std::vector<std::string> availableTimeZones();

// Converts a UTC timestamp into local civil date/time in the given IANA zone
// (or UTC if ianaId is "UTC" / empty).
std::optional<CivilDateTime> utcToLocal(SysTime utc, std::string_view ianaId);

// Converts a local civil date/time in the given IANA zone into UTC.
// Handles DST spring-forward gaps (advances past the gap) and fall-back
// folds (chooses the earliest occurrence), matching legacy Scheduler semantics.
std::optional<SysTime> localToUtc(const CivilDateTime &local, std::string_view ianaId,
                                  std::string *error = nullptr);

} // namespace TimeZone

} // namespace CyberSnapper
