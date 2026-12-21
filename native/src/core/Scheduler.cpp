#include "core/Scheduler.h"

#include "core/JobManager.h"
#include "core/ProjectStore.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <unordered_set>

namespace CyberSnapper {

namespace {

struct ScheduleTimeOfDay {
  int hour = 9;
  int minute = 0;
};

std::string scheduleZoneId(const JsonObj &recurrence) {
  std::string zone = jsonStr(recurrence, "timeZone");
  if (zone.empty()) zone = TimeZone::systemTimeZoneId();
  if (zone.empty()) zone = "UTC";
  return zone;
}

std::optional<ScheduleTimeOfDay> scheduleTime(const JsonObj &recurrence) {
  const std::string text = jsonStr(recurrence, "time", "09:00");
  if (text.size() != 5 || text[2] != ':' || !std::isdigit(static_cast<unsigned char>(text[0]))
      || !std::isdigit(static_cast<unsigned char>(text[1]))
      || !std::isdigit(static_cast<unsigned char>(text[3]))
      || !std::isdigit(static_cast<unsigned char>(text[4]))) {
    return std::nullopt;
  }
  const int hour = (text[0] - '0') * 10 + (text[1] - '0');
  const int minute = (text[3] - '0') * 10 + (text[4] - '0');
  if (hour > 23 || minute > 59) return std::nullopt;
  return ScheduleTimeOfDay{hour, minute};
}

std::optional<SysTime> localCandidate(int year, int month, int day, const ScheduleTimeOfDay &time,
                                      const std::string &zone) {
  CivilDateTime local;
  local.year = year;
  local.month = month;
  local.day = day;
  local.hour = time.hour;
  local.minute = time.minute;
  return TimeZone::localToUtc(local, zone);
}

CivilDateTime addDays(const CivilDateTime &date, int days) {
  const std::chrono::sys_days value = std::chrono::sys_days{
      std::chrono::year{date.year} / std::chrono::month{static_cast<unsigned>(date.month)}
      / std::chrono::day{static_cast<unsigned>(date.day)}} + std::chrono::days{days};
  const std::chrono::year_month_day civil(value);
  CivilDateTime result;
  result.year = static_cast<int>(civil.year());
  result.month = static_cast<unsigned>(civil.month());
  result.day = static_cast<unsigned>(civil.day());
  return result;
}

std::pair<int, int> addMonths(int year, int month, int count) {
  const int zeroBased = (year * 12 + (month - 1)) + count;
  return {zeroBased / 12, zeroBased % 12 + 1};
}

std::string formatRunTime(const std::optional<SysTime> &time) {
  return time ? formatIsoUtc(*time, true) : std::string();
}

bool isTerminalJobEvent(const std::string &type) {
  return type == "job_succeeded" || type == "job_partial" || type == "job_failed"
      || type == "job_cancelled" || type == "job_interrupted";
}

JsonObj scheduleSignalEvent(const std::string &type, const std::string &scheduleId,
                            const std::string &jobId = {}, const std::string &message = {}) {
  JsonObj event;
  event["type"] = type;
  event["scheduleId"] = scheduleId;
  if (!jobId.empty()) event["jobId"] = jobId;
  if (!message.empty()) event["message"] = message;
  return event;
}

} // namespace

Scheduler::Scheduler(nuski::EventLoop &loop, JobManager *jobs, StoreProvider stores, Submitter submitter)
    : m_loop(loop), m_jobs(jobs), m_stores(std::move(stores)), m_submitter(std::move(submitter)) {
  if (m_jobs) {
    const nuski::WeakRef<Scheduler> self(*this);
    m_jobConnection = m_jobs->eventPublished.connect(self,
        [](Scheduler &target, const std::string &projectId, const JsonObj &event) {
          target.handleJobEvent(projectId, event);
        });
  }
}

Scheduler::~Scheduler() {
  stop();
  detachLifetime();
}

void Scheduler::start() {
  if (m_timer) m_loop.cancelTimer(m_timer);
  const nuski::WeakRef<Scheduler> self(*this);
  m_timer = m_loop.addTimer(30000, true, [self] {
    self.invoke([](Scheduler &target) { target.checkNow(); });
  });
  m_loop.post(self, [](Scheduler &target) {
    if (target.m_timer) target.checkNow();
  });
}

void Scheduler::stop() {
  if (m_timer) {
    m_loop.cancelTimer(m_timer);
    m_timer = 0;
  }
}

std::optional<SysTime> Scheduler::nextOccurrence(const JsonObj &recurrence, SysTime afterUtc,
                                                 std::string *error) {
  const std::string type = jsonStr(recurrence, "type");
  if (type == "once") {
    const std::optional<SysTime> at = parseIsoUtc(jsonStr(recurrence, "at"));
    if (at && *at > afterUtc) return at;
    if (error) *error = "The one-time run must be a valid future date and time";
    return std::nullopt;
  }
  if (type == "interval") {
    const int minutes = std::clamp(jsonInt(recurrence, "minutes", 60), 15, 525600);
    return afterUtc + std::chrono::minutes(minutes);
  }

  const std::string zone = scheduleZoneId(recurrence);
  if (!TimeZone::isValidTimeZone(zone)) {
    if (error) *error = "The schedule time zone is invalid";
    return std::nullopt;
  }
  const std::optional<ScheduleTimeOfDay> time = scheduleTime(recurrence);
  if (!time) {
    if (error) *error = "Use a valid 24-hour time such as 09:00";
    return std::nullopt;
  }
  const std::optional<CivilDateTime> localAfter = TimeZone::utcToLocal(afterUtc, zone);
  if (!localAfter) {
    if (error) *error = "The schedule time zone is invalid";
    return std::nullopt;
  }

  if (type == "daily") {
    for (int add = 0; add <= 1; ++add) {
      const CivilDateTime date = addDays(*localAfter, add);
      const std::optional<SysTime> candidate = localCandidate(date.year, date.month, date.day, *time, zone);
      if (candidate && *candidate > afterUtc) return candidate;
    }
  } else if (type == "weekly") {
    std::unordered_set<int> days;
    for (const Json &entry : jsonArr(recurrence, "daysOfWeek")) {
      const int day = static_cast<int>(jsonValInt64(entry));
      if (day >= 1 && day <= 7) days.insert(day);
    }
    if (days.empty()) {
      if (error) *error = "A weekly schedule needs at least one weekday";
      return std::nullopt;
    }
    for (int add = 0; add <= 7; ++add) {
      const CivilDateTime date = addDays(*localAfter, add);
      if (!days.contains(isoDayOfWeek(date.year, date.month, date.day))) continue;
      const std::optional<SysTime> candidate = localCandidate(date.year, date.month, date.day, *time, zone);
      if (candidate && *candidate > afterUtc) return candidate;
    }
  } else if (type == "monthly") {
    const Json *dayValue = jsonFind(recurrence, "day");
    bool useLast = false;
    int requestedDay = 0;
    if (dayValue && dayValue->getIf<std::string>()) {
      if (*dayValue->getIf<std::string>() != "last") {
        if (error) *error = "Monthly day must be 1 through 31 or last";
        return std::nullopt;
      }
      useLast = true;
    } else {
      requestedDay = dayValue ? static_cast<int>(jsonValInt64(*dayValue)) : 0;
      if (requestedDay < 1 || requestedDay > 31) {
        if (error) *error = "Monthly day must be 1 through 31 or last";
        return std::nullopt;
      }
    }

    for (int addMonth = 0; addMonth <= 12; ++addMonth) {
      const auto [year, month] = addMonths(localAfter->year, localAfter->month, addMonth);
      const int monthDays = daysInMonth(year, month);
      const int day = useLast ? monthDays : std::clamp(requestedDay, 1, monthDays);
      const std::optional<SysTime> candidate = localCandidate(year, month, day, *time, zone);
      if (candidate && *candidate > afterUtc) return candidate;
    }
  }

  if (error) *error = "Unsupported or invalid recurrence";
  return std::nullopt;
}

void Scheduler::checkNow() {
  if (!m_stores) return;
  const auto now = std::chrono::system_clock::now();
  for (ProjectStore *store : m_stores()) {
    if (!store || !store->isOpen()) continue;
    for (const Json &value : store->schedules(true)) {
      const JsonObj schedule = jsonValObj(value);
      const std::string scheduleId = jsonStr(schedule, "id");
      if (scheduleId.empty()) continue;

      std::optional<SysTime> due = parseIsoUtc(jsonStr(schedule, "nextRun"));
      const JsonObj recurrence = jsonObj(schedule, "recurrence");
      if (!due) {
        std::string recurrenceError;
        due = nextOccurrence(recurrence, now - std::chrono::seconds(1), &recurrenceError);
        if (!due) {
          scheduleEvent.emit(store->projectId(),
                             scheduleSignalEvent("schedule_error", scheduleId, {}, recurrenceError));
          continue;
        }
        store->updateScheduleRun(scheduleId, jsonStr(schedule, "lastRun"), formatRunTime(due), "ready");
      }
      if (*due > now) continue;

      std::string recurrenceError;
      const std::optional<SysTime> next = nextOccurrence(recurrence, now, &recurrenceError);
      if (m_inFlightSchedules.contains(scheduleId)) {
        store->updateScheduleRun(scheduleId, jsonStr(schedule, "lastRun"), formatRunTime(next), "coalesced");
        scheduleEvent.emit(store->projectId(), scheduleSignalEvent("schedule_coalesced", scheduleId));
        continue;
      }

      JobRequest request;
      request.id = newId();
      request.projectId = store->projectId();
      request.projectRoot = store->root();
      request.profileId = jsonStr(schedule, "profileId", "default");
      request.profile = store->profile(request.profileId);
      request.source = "schedule:" + scheduleId;
      request.targetSetId = jsonStr(schedule, "targetSetId");
      request.urls = jsonStrList(schedule, "urls");

      std::string submitError;
      std::string jobId;
      if (m_submitter) jobId = m_submitter(store, request, &submitError);
      else if (m_jobs) jobId = m_jobs->submit(store, request, &submitError);
      else submitError = "Job manager unavailable";
      const std::string status = jobId.empty() ? "failed" : "queued";
      const std::string lastRun = formatIsoUtc(now, true);

      if (jsonStr(recurrence, "type") == "once") {
        JsonObj completedOnce = schedule;
        completedOnce["enabled"] = false;
        completedOnce["lastRun"] = lastRun;
        completedOnce["nextRun"] = std::string();
        completedOnce["lastStatus"] = status;
        store->upsertSchedule(completedOnce);
      } else {
        store->updateScheduleRun(scheduleId, lastRun, formatRunTime(next), status);
      }
      if (!jobId.empty()) {
        m_inFlightSchedules.insert(scheduleId);
        m_jobToSchedule.emplace(jobId, scheduleId);
      }
      JsonObj submitEvent = scheduleSignalEvent(jobId.empty() ? "schedule_error" : "schedule_started",
                                                scheduleId);
      submitEvent["jobId"] = jobId;
      submitEvent["message"] = submitError;
      scheduleEvent.emit(store->projectId(), std::move(submitEvent));
    }
  }
}

void Scheduler::handleJobEvent(const std::string &, const JsonObj &event) {
  if (!isTerminalJobEvent(jsonStr(event, "type"))) return;
  const std::string jobId = jsonStr(event, "jobId");
  const auto it = m_jobToSchedule.find(jobId);
  if (it == m_jobToSchedule.end()) return;
  m_inFlightSchedules.erase(it->second);
  m_jobToSchedule.erase(it);
}

} // namespace CyberSnapper
