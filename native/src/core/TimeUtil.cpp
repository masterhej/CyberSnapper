#include "core/TimeUtil.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <vector>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#elif !defined(_WIN32)
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <system_error>
#include <unordered_map>
#include <utility>
#endif

namespace CyberSnapper {

namespace {

using SysSeconds = std::chrono::sys_time<std::chrono::seconds>;
#ifdef _WIN32
using LocalSeconds = std::chrono::local_time<std::chrono::seconds>;
#endif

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

#elif defined(_WIN32)

const std::chrono::time_zone *locateZone(std::string_view id) {
  try {
    return std::chrono::locate_zone(std::string(id));
  } catch (const std::runtime_error &) {
    return nullptr;
  }
}

#else

// TZif footers describe recurring transitions in wall time using the offset
// in effect just before the change. Sunday is weekday zero in an M rule.
struct PosixRule {
  enum class Kind : std::uint8_t { MonthWeekDay, Julian, DayOfYear };
  Kind kind = Kind::MonthWeekDay;
  int month = 1;
  int week = 1;
  int day = 0;
  int seconds = 2 * 3600;

  std::int64_t transition(int year, int priorOffset) const {
    const std::chrono::year y{year};
    std::chrono::sys_days date = y / std::chrono::January / 1;
    if (kind == Kind::MonthWeekDay) {
      const auto ym = y / std::chrono::month{static_cast<unsigned>(month)};
      const std::chrono::weekday weekday{static_cast<unsigned>(day)};
      if (week == 5) {
        date = ym / weekday[std::chrono::last];
      } else {
        date = ym / weekday[static_cast<unsigned>(week)];
      }
    } else if (kind == Kind::Julian) {
      // J1..J365 omit February 29, while day numbers 0..365 include it.
      date += std::chrono::days{day - 1 + (y.is_leap() && day >= 60)};
    } else {
      date += std::chrono::days{day};
    }
    const auto midnight = std::chrono::duration_cast<std::chrono::seconds>(date.time_since_epoch());
    return midnight.count() + seconds - priorOffset;
  }
};

struct PosixZone {
  int standard = 0;
  int daylight = 0;
  // Use modern US rules for a DST name without explicit transition dates.
  PosixRule start{PosixRule::Kind::MonthWeekDay, 3, 2};
  PosixRule end{PosixRule::Kind::MonthWeekDay, 11, 1};

  int offsetAt(std::int64_t utc) const {
    if (standard == daylight) return standard;
    const int year = civilFromSeconds(utc).year;
    // Extended hours can move a change across New Year. Comparing the most
    // recent changes also handles seasons spanning two years in the south.
    const auto latest = [&](const PosixRule &rule, int priorOffset) {
      for (int y = year + 1; y >= year - 1; --y) {
        const auto at = rule.transition(y, priorOffset);
        if (at <= utc) return at;
      }
      return rule.transition(year - 2, priorOffset);
    };
    return latest(start, standard) >= latest(end, daylight) ? daylight : standard;
  }
};

class PosixParser {
public:
  explicit PosixParser(std::string_view text) : m_text(text) {}

  std::optional<PosixZone> parse() {
    PosixZone zone;
    if (!name() || !clockValue(24, zone.standard)) return std::nullopt;
    // POSIX offsets are added to local time to get UTC, opposite to ttinfo.
    zone.standard = -zone.standard;
    zone.daylight = zone.standard;
    if (m_pos == m_text.size()) return zone;
    if (!name()) return std::nullopt;
    zone.daylight += 3600;
    if (m_pos < m_text.size() && m_text[m_pos] != ',') {
      if (!clockValue(24, zone.daylight)) return std::nullopt;
      zone.daylight = -zone.daylight;
    }
    if (m_pos == m_text.size()) return zone;
    if (!take(',') || !rule(zone.start) || !take(',') || !rule(zone.end) || m_pos != m_text.size()) {
      return std::nullopt;
    }
    return zone;
  }

private:
  bool take(char c) { return consumeChar(m_text, m_pos, c); }

  bool name() {
    const bool quoted = take('<');
    const auto begin = m_pos;
    while (m_pos < m_text.size()) {
      const char c = m_text[m_pos];
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (quoted && ((c >= '0' && c <= '9') || c == '+' || c == '-'))) {
        ++m_pos;
      } else {
        break;
      }
    }
    return m_pos - begin >= 3 && (!quoted || take('>'));
  }

  bool number(int &value, int maximum) {
    const auto begin = m_pos;
    value = 0;
    while (m_pos < m_text.size() && m_text[m_pos] >= '0' && m_text[m_pos] <= '9') {
      value = value * 10 + (m_text[m_pos++] - '0');
      if (value > maximum) return false;
    }
    return m_pos != begin;
  }

  bool clockValue(int maxHour, int &value) {
    const bool negative = take('-');
    if (!negative) take('+');
    int hour = 0, minute = 0, second = 0;
    if (!number(hour, maxHour)) return false;
    if (take(':')) {
      if (!number(minute, 59)) return false;
      if (take(':') && !number(second, 59)) return false;
    }
    value = (negative ? -1 : 1) * (hour * 3600 + minute * 60 + second);
    return true;
  }

  bool rule(PosixRule &value) {
    if (take('M')) {
      if (!number(value.month, 12) || value.month == 0 || !take('.') || !number(value.week, 5) ||
          value.week == 0 || !take('.') || !number(value.day, 6)) {
        return false;
      }
    } else {
      const bool julian = take('J');
      value.kind = julian ? PosixRule::Kind::Julian : PosixRule::Kind::DayOfYear;
      if (!number(value.day, 365) || (julian && value.day == 0)) return false;
    }
    return !take('/') || clockValue(167, value.seconds);
  }

  std::string_view m_text;
  std::size_t m_pos = 0;
};

struct TzifData {
  std::vector<std::int64_t> transitions;
  // First the pre-transition offset, then the offset after each transition.
  std::vector<int> offsets;
  std::optional<PosixZone> footer;

  int offsetAt(std::int64_t utc) const {
    if (footer && (transitions.empty() || utc >= transitions.back())) return footer->offsetAt(utc);
    const auto next = std::upper_bound(transitions.begin(), transitions.end(), utc);
    return offsets[static_cast<std::size_t>(next - transitions.begin())];
  }

  std::optional<SysTime> resolveLocal(std::int64_t local) const {
    constexpr std::int64_t kDay = 86400;
    std::vector<int> candidates{offsetAt(local - kDay), offsetAt(local), offsetAt(local + kDay)};
    auto it = std::lower_bound(transitions.begin(), transitions.end(), local - 2 * kDay);
    for (; it != transitions.end() && *it <= local + 2 * kDay; ++it) {
      const auto index = static_cast<std::size_t>(it - transitions.begin());
      candidates.push_back(offsets[index]);
      candidates.push_back(offsets[index + 1]);
    }
    if (footer) {
      candidates.push_back(footer->standard);
      candidates.push_back(footer->daylight);
    }
    // Larger offsets yield earlier UTC instants in a fold. Reuse the same
    // surrounding transitions throughout the three-hour gap search.
    std::sort(candidates.begin(), candidates.end(), std::greater<int>());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    for (int minute = 0; minute <= 180; ++minute) {
      const auto shifted = local + minute * 60;
      for (const int offset : candidates) {
        const auto utc = shifted - offset;
        if (utc + offsetAt(utc) != shifted) continue;
        if (utc < std::chrono::ceil<std::chrono::seconds>(SysTime::min()).time_since_epoch().count() ||
            utc > floorSeconds(SysTime::max()).time_since_epoch().count()) {
          return std::nullopt;
        }
        return fromSeconds(utc);
      }
    }
    return std::nullopt;
  }
};

std::uint64_t bigEndian(std::string_view bytes) {
  std::uint64_t result = 0;
  for (const unsigned char byte : bytes) result = (result << 8) | byte;
  return result;
}

struct TzifBlock {
  std::string_view bytes;
  std::size_t timeCount;
  std::size_t typeCount;
  std::size_t charCount;
};

std::optional<TzifBlock> takeBlock(std::string_view &input, char version, std::size_t width) {
  if (input.size() < 44 || !input.starts_with("TZif") || input[4] != version) return std::nullopt;
  const auto utcCount = bigEndian(input.substr(20, 4));
  const auto stdCount = bigEndian(input.substr(24, 4));
  const auto leapCount = bigEndian(input.substr(28, 4));
  const auto timeCount = bigEndian(input.substr(32, 4));
  const auto typeCount = bigEndian(input.substr(36, 4));
  const auto charCount = bigEndian(input.substr(40, 4));
  input.remove_prefix(44);

  // Calculate in 64 bits and check the entire block before indexing or
  // allocating from file counts. Unix timestamps exclude leap corrections.
  const auto length =
      timeCount * (width + 1) + typeCount * 6 + charCount + leapCount * (width + 4) + stdCount + utcCount;
  if (length > input.size() || typeCount == 0 || typeCount > 256 || charCount == 0 ||
      (stdCount != 0 && stdCount != typeCount) || (utcCount != 0 && utcCount != typeCount)) {
    return std::nullopt;
  }
  const auto bytes = input.substr(0, static_cast<std::size_t>(length));
  input.remove_prefix(bytes.size());
  return TzifBlock{bytes, static_cast<std::size_t>(timeCount), static_cast<std::size_t>(typeCount),
                   static_cast<std::size_t>(charCount)};
}

std::optional<TzifData> parseTzif(std::string_view input) {
  if (input.size() < 44) return std::nullopt;
  const char version = input[4];
  if (version != '\0' && version != '2' && version != '3' && version != '4') return std::nullopt;
  auto block = takeBlock(input, version, 4);
  if (!block) return std::nullopt;
  const std::size_t width = version == '\0' ? 4 : 8;
  if (width == 8) {
    block = takeBlock(input, version, width);
    if (!block) return std::nullopt;
  }

  const auto indices = block->bytes.substr(block->timeCount * width, block->timeCount);
  const auto types = block->bytes.substr(block->timeCount * (width + 1), block->typeCount * 6);
  std::array<int, 256> offsets{};
  std::optional<int> firstStandard;
  for (std::size_t i = 0; i < block->typeCount; ++i) {
    const auto info = types.substr(i * 6, 6);
    offsets[i] = static_cast<std::int32_t>(bigEndian(info.substr(0, 4)));
    if ((info[4] != 0 && info[4] != 1) || static_cast<unsigned char>(info[5]) >= block->charCount) {
      return std::nullopt;
    }
    if (!firstStandard && info[4] == 0) firstStandard = offsets[i];
  }

  TzifData zone;
  zone.transitions.reserve(block->timeCount);
  zone.offsets.reserve(block->timeCount + 1);
  zone.offsets.push_back(firstStandard.value_or(offsets[0]));
  for (std::size_t i = 0; i < block->timeCount; ++i) {
    const auto stamp = bigEndian(block->bytes.substr(i * width, width));
    const auto utc = width == 4 ? static_cast<std::int32_t>(stamp) : static_cast<std::int64_t>(stamp);
    const auto type = static_cast<unsigned char>(indices[i]);
    if (type >= block->typeCount || (!zone.transitions.empty() && utc <= zone.transitions.back())) {
      return std::nullopt;
    }
    zone.transitions.push_back(utc);
    zone.offsets.push_back(offsets[type]);
  }
  if (width == 8) {
    if (input.size() < 2 || input.front() != '\n' || input.back() != '\n') return std::nullopt;
    const auto footer = input.substr(1, input.size() - 2);
    if (!footer.empty()) {
      zone.footer = PosixParser(footer).parse();
      if (!zone.footer) return std::nullopt;
    }
  }
  return zone;
}

namespace fs = std::filesystem;

fs::path zoneRoot() {
  const char *dir = std::getenv("TZDIR");
  std::error_code error;
  return fs::canonical(dir && *dir ? dir : "/usr/share/zoneinfo", error);
}

bool validZoneName(std::string_view id) {
  for (const unsigned char c : id) {
    if (c < 32 || c >= 127 || c == '\\') return false;
  }
  for (;;) {
    const auto slash = id.find('/');
    const auto part = id.substr(0, slash);
    if (part.empty() || part == "." || part == "..") return false;
    if (slash == std::string_view::npos) return true;
    id.remove_prefix(slash + 1);
  }
}

fs::path zonePath(const fs::path &root, std::string_view id) {
  if (root.empty() || !validZoneName(id)) return {};
  std::error_code error;
  auto file = fs::canonical(root / id, error);
  if (error) return {};
  const auto relative = file.lexically_relative(root);
  if (relative.empty() || *relative.begin() == ".." || !fs::is_regular_file(file, error)) return {};
  return file;
}

const TzifData *locateZone(std::string_view id) {
  const auto file = zonePath(zoneRoot(), id);
  if (file.empty()) return nullptr;

  // Canonical paths share aliases without conflating different TZDIR roots.
  // Entries are immutable and never erased, so pointers survive rehashing.
  static std::mutex mutex;
  static std::unordered_map<std::string, TzifData> zones;
  {
    const std::lock_guard lock(mutex);
    const auto found = zones.find(file.native());
    if (found != zones.end()) return &found->second;
  }

  std::ifstream stream(file, std::ios::binary | std::ios::ate);
  const std::streamoff length = stream.tellg();
  constexpr std::streamoff kMaxZoneBytes = 1024 * 1024;
  if (length < 44 || length > kMaxZoneBytes) return nullptr;
  std::string bytes(static_cast<std::size_t>(length), '\0');
  if (!stream.seekg(0).read(bytes.data(), static_cast<std::streamsize>(length))) return nullptr;
  auto zone = parseTzif(bytes);
  if (!zone) return nullptr;
  const std::lock_guard lock(mutex);
  return &zones.try_emplace(file.native(), std::move(*zone)).first->second;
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

#elif defined(_WIN32)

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

#else

std::string systemTimeZoneId() {
  const auto checked = [](std::string_view id) -> std::string {
    if (id == "UTC" || id == "Etc/UTC" || id == "GMT") return "UTC";
    return isValidTimeZone(id) ? std::string(id) : std::string();
  };
  if (const char *tz = std::getenv("TZ"); tz && *tz) {
    if (*tz == ':') ++tz;
    if (auto id = checked(tz); !id.empty()) return id;
  }

  std::error_code error;
  const auto link = fs::read_symlink("/etc/localtime", error);
  if (!error) {
    constexpr std::string_view kMarker = "zoneinfo/";
    for (const auto &path : {link, fs::canonical("/etc/localtime", error)}) {
      const std::string_view target = path.native();
      const auto pos = target.rfind(kMarker);
      if (pos == std::string_view::npos || (pos > 0 && target[pos - 1] != '/')) continue;
      if (auto id = checked(target.substr(pos + kMarker.size())); !id.empty()) return id;
    }
  }

  std::ifstream file("/etc/timezone");
  std::string line;
  if (std::getline(file, line)) {
    constexpr std::string_view kSpace = " \t\r\n\f\v";
    const auto first = line.find_first_not_of(kSpace);
    if (first != std::string::npos) {
      const auto name = line.substr(first, line.find_last_not_of(kSpace) - first + 1);
      if (auto id = checked(name); !id.empty()) return id;
    }
  }
  return "UTC";
}

bool isValidTimeZone(std::string_view ianaId) {
  return ianaId == "UTC" || locateZone(ianaId) != nullptr;
}

std::vector<std::string> availableTimeZones() {
  std::vector<std::string> zones{"UTC"};
  const auto root = zoneRoot();
  if (root.empty()) return zones;
  std::error_code error;
  fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, error);
  for (; !error && it != fs::recursive_directory_iterator(); it.increment(error)) {
    const auto id = it->path().lexically_relative(root).generic_string();
    if (id == "posix" || id == "right") {
      it.disable_recursion_pending();
      continue;
    }
    const auto path = zonePath(root, id);
    if (path.empty()) continue;
    std::ifstream file(path, std::ios::binary);
    std::array<char, 4> magic{};
    if (file.read(magic.data(), magic.size()) && std::string_view(magic.data(), magic.size()) == "TZif") {
      zones.push_back(id);
    }
  }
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
#elif defined(_WIN32)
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
#else
  const TzifData *zone = locateZone(ianaId);
  if (!zone) return std::nullopt;
  return civilFromSeconds(unixSeconds + zone->offsetAt(unixSeconds));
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
#else
  const auto *zone = locateZone(ianaId);
#endif
  if (!zone) {
    if (error) *error = "The schedule time zone is invalid";
    return std::nullopt;
  }
#ifdef __APPLE__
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
#elif defined(_WIN32)
  for (int minute = 0; minute <= 180; ++minute) {
    const std::int64_t shifted = *originalSeconds + minute * 60;
    const LocalSeconds localTime{std::chrono::seconds(shifted)};
    const std::chrono::local_info info = zone->get_info(localTime);
    if (info.result == std::chrono::local_info::nonexistent) continue;
    return zone->to_sys(localTime, std::chrono::choose::earliest);
  }
#else
  if (auto resolved = zone->resolveLocal(*originalSeconds)) return resolved;
#endif
  if (error) *error = "The local time does not exist in the selected time zone";
  return std::nullopt;
}

} // namespace TimeZone

} // namespace CyberSnapper
