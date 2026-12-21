#include "core/TimeUtil.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <vector>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace CyberSnapper {

namespace {

using SysSeconds = std::chrono::sys_time<std::chrono::seconds>;
using LocalSeconds = std::chrono::local_time<std::chrono::seconds>;

SysTime fromSeconds(std::int64_t seconds) {
  return SysTime(std::chrono::duration_cast<SysTime::duration>(std::chrono::seconds(seconds)));
}

SysSeconds floorSeconds(SysTime tp) {
  return std::chrono::floor<std::chrono::seconds>(tp);
}

std::optional<std::chrono::year_month_day> civilDate(int year, int month, int day) {
  if (month < 1 || month > 12 || day < 1 || day > 31) return std::nullopt;
  const std::chrono::year_month_day date{std::chrono::year(year), std::chrono::month(static_cast<unsigned>(month)),
                                         std::chrono::day(static_cast<unsigned>(day))};
  if (!date.ok()) return std::nullopt;
  return date;
}

bool validCivil(const CivilDateTime &value) {
  if (value.hour < 0 || value.hour > 23 || value.minute < 0 || value.minute > 59 || value.second < 0 ||
      value.second > 59) {
    return false;
  }
  return civilDate(value.year, value.month, value.day).has_value();
}

std::optional<std::int64_t> civilSeconds(const CivilDateTime &value) {
  if (!validCivil(value)) return std::nullopt;
  const std::optional<std::chrono::year_month_day> date = civilDate(value.year, value.month, value.day);
  if (!date) return std::nullopt;
  const auto days = std::chrono::sys_days(*date).time_since_epoch();
  const std::int64_t seconds = std::chrono::duration_cast<std::chrono::seconds>(days).count() +
                               static_cast<std::int64_t>(value.hour) * 3600 +
                               static_cast<std::int64_t>(value.minute) * 60 + value.second;
  return seconds;
}

CivilDateTime civilFromSeconds(std::int64_t secondsValue) {
  const SysSeconds tp{std::chrono::seconds(secondsValue)};
  const std::chrono::sys_days day = std::chrono::floor<std::chrono::days>(tp);
  const std::chrono::year_month_day date(day);
  const std::chrono::hh_mm_ss time(tp - day);
  return {static_cast<int>(date.year()), static_cast<int>(static_cast<unsigned>(date.month())),
          static_cast<int>(static_cast<unsigned>(date.day())), static_cast<int>(time.hours().count()),
          static_cast<int>(time.minutes().count()), static_cast<int>(time.seconds().count())};
}

std::string formatCivil(const CivilDateTime &value, char separator) {
  std::array<char, 64> out{};
  std::snprintf(out.data(), out.size(), "%04d-%02d-%02d%c%02d:%02d:%02d", value.year, value.month,
                value.day, separator, value.hour, value.minute, value.second);
  return out.data();
}

bool fixedDigits(std::string_view text, std::size_t &pos, unsigned count, int &value) {
  if (pos + count > text.size()) return false;
  int result = 0;
  for (unsigned i = 0; i < count; ++i) {
    const char c = text[pos + i];
    if (c < '0' || c > '9') return false;
    result = result * 10 + (c - '0');
  }
  pos += count;
  value = result;
  return true;
}

bool consumeChar(std::string_view text, std::size_t &pos, char expected) {
  if (pos >= text.size() || text[pos] != expected) return false;
  ++pos;
  return true;
}

bool isUtcZone(std::string_view id) { return id.empty() || id == "UTC"; }

#ifdef __APPLE__

constexpr double kCfEpochOffset = 978307200.0;

std::string cfStringUtf8(CFStringRef value) {
  if (!value) return {};
  if (const char *fast = CFStringGetCStringPtr(value, kCFStringEncodingUTF8)) return fast;
  const CFIndex length = CFStringGetLength(value);
  const CFIndex capacity = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
  std::vector<char> bytes(static_cast<std::size_t>(capacity));
  if (!CFStringGetCString(value, bytes.data(), capacity, kCFStringEncodingUTF8)) return {};
  return bytes.data();
}

CFTimeZoneRef createZone(std::string_view id) {
  const std::string copy(id);
  CFStringRef name = CFStringCreateWithCString(kCFAllocatorDefault, copy.c_str(), kCFStringEncodingUTF8);
  if (!name) return nullptr;
  CFTimeZoneRef zone = CFTimeZoneCreateWithName(kCFAllocatorDefault, name, false);
  CFRelease(name);
  return zone;
}

std::optional<std::int64_t> cfOffset(CFTimeZoneRef zone, std::int64_t unixSeconds) {
  if (!zone) return std::nullopt;
  const CFAbsoluteTime at = static_cast<CFAbsoluteTime>(unixSeconds) - kCfEpochOffset;
  return static_cast<std::int64_t>(CFTimeZoneGetSecondsFromGMT(zone, at));
}

std::optional<CivilDateTime> cfUtcToLocal(CFTimeZoneRef zone, std::int64_t unixSeconds) {
  const std::optional<std::int64_t> offset = cfOffset(zone, unixSeconds);
  if (!offset) return std::nullopt;
  return civilFromSeconds(unixSeconds + *offset);
}

std::optional<SysTime> cfResolveLocal(CFTimeZoneRef zone, std::int64_t localSeconds,
                                      const CivilDateTime &wanted) {
  constexpr std::int64_t window = 2 * 24 * 3600;
  constexpr std::int64_t sampleStep = 5 * 60;
  std::vector<std::int64_t> offsets;
  for (std::int64_t sample = localSeconds - window; sample <= localSeconds + window; sample += sampleStep) {
    const std::optional<std::int64_t> offset = cfOffset(zone, sample);
    if (offset && std::find(offsets.begin(), offsets.end(), *offset) == offsets.end()) {
      offsets.push_back(*offset);
    }
  }
  std::vector<std::int64_t> candidates;
  for (const std::int64_t offset : offsets) {
    const std::int64_t candidate = localSeconds - offset;
    const std::optional<CivilDateTime> roundTrip = cfUtcToLocal(zone, candidate);
    if (!roundTrip || roundTrip->year != wanted.year || roundTrip->month != wanted.month ||
        roundTrip->day != wanted.day || roundTrip->hour != wanted.hour ||
        roundTrip->minute != wanted.minute || roundTrip->second != wanted.second) {
      continue;
    }
    if (std::find(candidates.begin(), candidates.end(), candidate) == candidates.end()) {
      candidates.push_back(candidate);
    }
  }
  if (candidates.empty()) return std::nullopt;
  return fromSeconds(*std::min_element(candidates.begin(), candidates.end()));
}

#else

const std::chrono::time_zone *locateZone(std::string_view id) {
  try {
    return std::chrono::locate_zone(std::string(id));
  } catch (const std::runtime_error &) {
    return nullptr;
  }
}

#endif

} // namespace

std::string formatIsoUtc(SysTime tp, bool withMillis) {
  const SysSeconds seconds = floorSeconds(tp);
  const std::int64_t unixSeconds = seconds.time_since_epoch().count();
  std::string out = formatCivil(civilFromSeconds(unixSeconds), 'T') + 'Z';
  if (!withMillis) return out;
  const auto milliseconds = std::chrono::floor<std::chrono::milliseconds>(tp) - seconds;
  std::array<char, 8> fraction{};
  std::snprintf(fraction.data(), fraction.size(), ".%03d", static_cast<int>(milliseconds.count()));
  out.insert(out.size() - 1, fraction.data());
  return out;
}

std::optional<SysTime> parseIsoUtc(std::string_view iso) {
  std::size_t pos = 0;
  int year = 0;
  int month = 0;
  int day = 0;
  if (!fixedDigits(iso, pos, 4, year) || !consumeChar(iso, pos, '-') ||
      !fixedDigits(iso, pos, 2, month) || !consumeChar(iso, pos, '-') ||
      !fixedDigits(iso, pos, 2, day)) {
    return std::nullopt;
  }

  int hour = 0;
  int minute = 0;
  int second = 0;
  int millisecond = 0;
  bool hasTime = false;
  if (pos < iso.size() && (iso[pos] == 'T' || iso[pos] == 't' || iso[pos] == ' ')) {
    hasTime = true;
    ++pos;
    if (!fixedDigits(iso, pos, 2, hour) || !consumeChar(iso, pos, ':') ||
        !fixedDigits(iso, pos, 2, minute)) {
      return std::nullopt;
    }
    if (consumeChar(iso, pos, ':') && !fixedDigits(iso, pos, 2, second)) return std::nullopt;
    if (pos < iso.size() && (iso[pos] == '.' || iso[pos] == ',')) {
      ++pos;
      if (pos >= iso.size() || iso[pos] < '0' || iso[pos] > '9') return std::nullopt;
      int scale = 100;
      while (pos < iso.size() && iso[pos] >= '0' && iso[pos] <= '9') {
        if (scale > 0) {
          millisecond += (iso[pos] - '0') * scale;
          scale /= 10;
        }
        ++pos;
      }
    }
  }

  int offsetSeconds = 0;
  if (hasTime && pos < iso.size()) {
    if (iso[pos] == 'Z' || iso[pos] == 'z') {
      ++pos;
    } else if (iso[pos] == '+' || iso[pos] == '-') {
      const bool negative = iso[pos] == '-';
      ++pos;
      int offsetHour = 0;
      if (!fixedDigits(iso, pos, 2, offsetHour)) return std::nullopt;
      int offsetMinute = 0;
      if (consumeChar(iso, pos, ':')) {
        if (!fixedDigits(iso, pos, 2, offsetMinute)) return std::nullopt;
      } else if (pos + 2 <= iso.size() && iso[pos] >= '0' && iso[pos] <= '9') {
        if (!fixedDigits(iso, pos, 2, offsetMinute)) return std::nullopt;
      }
      if (offsetHour > 23 || offsetMinute > 59) return std::nullopt;
      offsetSeconds = offsetHour * 3600 + offsetMinute * 60;
      if (negative) offsetSeconds = -offsetSeconds;
    }
  }
  if (pos != iso.size()) return std::nullopt;

  const std::optional<std::int64_t> local = civilSeconds({year, month, day, hour, minute, second});
  if (!local) return std::nullopt;
  SysTime result = fromSeconds(*local - offsetSeconds);
  result += std::chrono::milliseconds(millisecond);
  return result;
}

std::string formatLocalDisplay(SysTime tp) {
  const std::optional<CivilDateTime> local = TimeZone::utcToLocal(tp, TimeZone::systemTimeZoneId());
  if (!local) return formatCivil(civilFromSeconds(floorSeconds(tp).time_since_epoch().count()), ' ');
  return formatCivil(*local, ' ');
}

std::string formatLocalDisplay(std::string_view isoUtc) {
  const std::optional<SysTime> parsed = parseIsoUtc(isoUtc);
  if (!parsed) return std::string(isoUtc);
  return formatLocalDisplay(*parsed);
}

std::int64_t steadyNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::int64_t systemNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

int daysInMonth(int year, int month) {
  if (month < 1 || month > 12) return 0;
  const std::chrono::year_month_day_last last{std::chrono::year(year),
                                              std::chrono::month(static_cast<unsigned>(month)) /
                                                  std::chrono::last};
  return static_cast<unsigned>(last.day());
}

int isoDayOfWeek(int year, int month, int day) {
  const std::optional<std::chrono::year_month_day> date = civilDate(year, month, day);
  if (!date) return 0;
  return static_cast<int>(std::chrono::weekday(std::chrono::sys_days(*date)).iso_encoding());
}

namespace TimeZone {

#ifdef __APPLE__

std::string systemTimeZoneId() {
  CFTimeZoneRef zone = CFTimeZoneCopySystem();
  if (!zone) return "UTC";
  const std::string name = cfStringUtf8(CFTimeZoneGetName(zone));
  CFRelease(zone);
  return name.empty() ? "UTC" : name;
}

bool isValidTimeZone(std::string_view ianaId) {
  if (ianaId.empty()) return false;
  if (ianaId == "UTC") return true;
  CFTimeZoneRef zone = createZone(ianaId);
  if (!zone) return false;
  CFRelease(zone);
  return true;
}

std::vector<std::string> availableTimeZones() {
  std::vector<std::string> zones;
  CFArrayRef names = CFTimeZoneCopyKnownNames();
  if (names) {
    const CFIndex count = CFArrayGetCount(names);
    zones.reserve(static_cast<std::size_t>(count) + 1);
    for (CFIndex i = 0; i < count; ++i) {
      const auto name = static_cast<CFStringRef>(CFArrayGetValueAtIndex(names, i));
      const std::string utf8 = cfStringUtf8(name);
      if (!utf8.empty()) zones.push_back(utf8);
    }
    CFRelease(names);
  }
  zones.push_back("UTC");
  std::sort(zones.begin(), zones.end());
  zones.erase(std::unique(zones.begin(), zones.end()), zones.end());
  return zones;
}

#else

std::string systemTimeZoneId() {
  try {
    return std::string(std::chrono::current_zone()->name());
  } catch (const std::runtime_error &) {
    return "UTC";
  }
}

bool isValidTimeZone(std::string_view ianaId) {
  if (ianaId.empty()) return false;
  if (ianaId == "UTC") return true;
  return locateZone(ianaId) != nullptr;
}

std::vector<std::string> availableTimeZones() {
  std::vector<std::string> zones;
  try {
    const auto &database = std::chrono::get_tzdb();
    zones.reserve(database.zones.size() + 1);
    for (const std::chrono::time_zone &zone : database.zones) zones.emplace_back(zone.name());
  } catch (const std::runtime_error &) {
  }
  zones.push_back("UTC");
  std::sort(zones.begin(), zones.end());
  zones.erase(std::unique(zones.begin(), zones.end()), zones.end());
  return zones;
}

#endif

std::optional<CivilDateTime> utcToLocal(SysTime utc, std::string_view ianaId) {
  const SysSeconds seconds = floorSeconds(utc);
  const std::int64_t unixSeconds = seconds.time_since_epoch().count();
  if (isUtcZone(ianaId)) return civilFromSeconds(unixSeconds);
#ifdef __APPLE__
  CFTimeZoneRef zone = createZone(ianaId);
  if (!zone) return std::nullopt;
  const std::optional<CivilDateTime> result = cfUtcToLocal(zone, unixSeconds);
  CFRelease(zone);
  return result;
#else
  const std::chrono::time_zone *zone = locateZone(ianaId);
  if (!zone) return std::nullopt;
  const std::chrono::zoned_time<std::chrono::seconds> zoned(zone, seconds);
  const LocalSeconds local = zoned.get_local_time();
  const std::chrono::local_days day = std::chrono::floor<std::chrono::days>(local);
  const std::chrono::year_month_day date(day);
  const std::chrono::hh_mm_ss time(local - day);
  return CivilDateTime{static_cast<int>(date.year()), static_cast<int>(static_cast<unsigned>(date.month())),
                       static_cast<int>(static_cast<unsigned>(date.day())), static_cast<int>(time.hours().count()),
                       static_cast<int>(time.minutes().count()), static_cast<int>(time.seconds().count())};
#endif
}

std::optional<SysTime> localToUtc(const CivilDateTime &local, std::string_view ianaId,
                                  std::string *error) {
  if (error) error->clear();
  const std::optional<std::int64_t> originalSeconds = civilSeconds(local);
  if (!originalSeconds) {
    if (error) *error = "The local date and time are invalid";
    return std::nullopt;
  }
  if (isUtcZone(ianaId)) return fromSeconds(*originalSeconds);

#ifdef __APPLE__
  CFTimeZoneRef zone = createZone(ianaId);
  if (!zone) {
    if (error) *error = "The schedule time zone is invalid";
    return std::nullopt;
  }
  std::optional<CivilDateTime> wanted = local;
  for (int minute = 0; minute <= 180; ++minute) {
    const std::int64_t shifted = *originalSeconds + minute * 60;
    if (minute != 0) wanted = civilFromSeconds(shifted);
    if (std::optional<SysTime> resolved = cfResolveLocal(zone, shifted, *wanted)) {
      CFRelease(zone);
      return resolved;
    }
  }
  CFRelease(zone);
  if (error) *error = "The local time does not exist in the selected time zone";
  return std::nullopt;
#else
  const std::chrono::time_zone *zone = locateZone(ianaId);
  if (!zone) {
    if (error) *error = "The schedule time zone is invalid";
    return std::nullopt;
  }
  for (int minute = 0; minute <= 180; ++minute) {
    const std::int64_t shifted = *originalSeconds + minute * 60;
    const LocalSeconds localTime{std::chrono::seconds(shifted)};
    const std::chrono::local_info info = zone->get_info(localTime);
    if (info.result == std::chrono::local_info::nonexistent) continue;
    return zone->to_sys(localTime, std::chrono::choose::earliest);
  }
  if (error) *error = "The local time does not exist in the selected time zone";
  return std::nullopt;
#endif
}

} // namespace TimeZone

} // namespace CyberSnapper
