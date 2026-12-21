#include "gui/dialogs/Dialogs.h"

#include "core/PlatformUtil.h"
#include "core/TimeUtil.h"

#include <nuski/ui/rich_controls.h>
#include <nuski/ui/scroll_area.h>
#include <nuski/ui/text_controls.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace CyberSnapper::Gui {

namespace {

bool digitsAt(const std::string &text, std::size_t pos, std::size_t count) {
  if (pos + count > text.size()) return false;
  for (std::size_t i = pos; i < pos + count; ++i) {
    if (text[i] < '0' || text[i] > '9') return false;
  }
  return true;
}

int numberAt(const std::string &text, std::size_t pos, std::size_t count) {
  int value = 0;
  for (std::size_t i = pos; i < pos + count; ++i) value = value * 10 + (text[i] - '0');
  return value;
}

bool parseClockTime(const std::string &text, int &hour, int &minute) {
  if (text.size() != 5 || !digitsAt(text, 0, 2) || text[2] != ':' || !digitsAt(text, 3, 2)) return false;
  hour = numberAt(text, 0, 2);
  minute = numberAt(text, 3, 2);
  return hour <= 23 && minute <= 59;
}

bool parseCivilDateTime(const std::string &text, CivilDateTime &out) {
  if (text.size() != 16 || !digitsAt(text, 0, 4) || text[4] != '-' || !digitsAt(text, 5, 2) ||
      text[7] != '-' || !digitsAt(text, 8, 2) || text[10] != ' ' || !digitsAt(text, 11, 2) ||
      text[13] != ':' || !digitsAt(text, 14, 2)) {
    return false;
  }
  out = CivilDateTime{numberAt(text, 0, 4), numberAt(text, 5, 2), numberAt(text, 8, 2),
                      numberAt(text, 11, 2), numberAt(text, 14, 2), 0};
  return out.month >= 1 && out.month <= 12 && out.day >= 1 && out.day <= daysInMonth(out.year, out.month) &&
         out.hour <= 23 && out.minute <= 59;
}

std::string civilText(const CivilDateTime &value, bool withDate) {
  char buffer[32]{};
  if (withDate) {
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d", value.year, value.month, value.day,
                  value.hour, value.minute);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d", value.hour, value.minute);
  }
  return buffer;
}


template <typename Control, typename... Args>
Control &addScheduleControl(nuski::ui::FlexBox &parent, std::string label, Args &&...args) {
  auto control = std::make_unique<Control>(std::forward<Args>(args)...);
  Control &reference = *control;
  addFormRow(parent, std::move(label), std::move(control));
  return reference;
}

std::vector<std::string> scheduleUrlLines(std::string_view text) {
  std::vector<std::string> out;
  for (std::string line : Platform::splitLines(text)) {
    line = Platform::trim(line);
    if (!line.empty()) out.push_back(std::move(line));
  }
  return out;
}

class ScheduleEditorDialog final : public nuski::ui::ModalDialog {
public:
  ScheduleEditorDialog(AppHost &host, JsonObj existing, std::function<void()> onSaved)
      : nuski::ui::ModalDialog(existing.empty() ? "New Schedule" : "Edit Schedule"),
        m_host(host), m_existing(std::move(existing)), m_onSaved(std::move(onSaved)) {
    build();
  }

private:
  AppHost &m_host;
  JsonObj m_existing;
  std::function<void()> m_onSaved;
  nuski::ui::LineEdit *m_name = nullptr;
  nuski::ui::CheckBox *m_enabled = nullptr;
  SelectBox *m_profile = nullptr;
  SelectBox *m_targetSource = nullptr;
  SelectBox *m_targetSet = nullptr;
  nuski::ui::TextEdit *m_urls = nullptr;
  SelectBox *m_type = nullptr;
  nuski::ui::LineEdit *m_once = nullptr;
  nuski::ui::LineEdit *m_time = nullptr;
  std::vector<nuski::ui::CheckBox *> m_weekdays;
  SelectBox *m_monthDay = nullptr;
  nuski::ui::SpinBox *m_interval = nullptr;
  SelectBox *m_zone = nullptr;
  StyledLabel *m_error = nullptr;
  nuski::ui::Button *m_save = nullptr;
  bool m_saving = false;

  void build() {
    semanticId = "scheduleEditorDialog";
    preferred.width = 640.f;
    preferred.height = 560.f;
    auto &scroll = body.emplace<nuski::ui::ScrollArea>();
    scroll.semanticId = "scheduleEditor/scroll";
    scroll.flexGrow = 1.f;
    auto &form = scroll.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Column, 8.f);
    form.semanticId = "scheduleEditor/form";
    form.flexGrow = 1.f;

    const JsonObj recurrence = jsonObj(m_existing, "recurrence");
    const std::string oldZone = jsonStr(recurrence, "timeZone", TimeZone::systemTimeZoneId());
    m_name = &addScheduleControl<nuski::ui::LineEdit>(form, "Name", jsonStr(m_existing, "name", "Daily capture"));
    m_name->semanticId = "scheduleEditor/name";
    initialFocus = nuski::WeakRef<nuski::ui::Widget>(*m_name);
    m_enabled = &form.emplace<nuski::ui::CheckBox>("Enabled", jsonBool(m_existing, "enabled", true));
    m_enabled->semanticId = "scheduleEditor/enabled";
    m_enabled->flexShrink = 0.f;

    std::vector<SelectBox::Option> profiles;
    for (const Json &value : m_host.state().profiles) {
      const JsonObj profile = jsonValObj(value);
      if (!jsonStr(profile, "id").empty()) profiles.push_back({jsonStr(profile, "name"), jsonStr(profile, "id")});
    }
    if (profiles.empty()) profiles.push_back({"Default", "default"});
    m_profile = &addScheduleControl<SelectBox>(form, "Profile", std::move(profiles));
    m_profile->semanticId = "scheduleEditor/profile";
    m_profile->selectData(jsonStr(m_existing, "profileId", "default"));

    m_targetSource = &addScheduleControl<SelectBox>(form, "Target source",
        std::vector<SelectBox::Option>{{"One-time URLs", "urls"}, {"Saved target set", "targetSet"}});
    m_targetSource->semanticId = "scheduleEditor/targetSource";

    std::vector<SelectBox::Option> targetSets;
    for (const Json &value : m_host.state().targetSets) {
      const JsonObj targetSet = jsonValObj(value);
      if (!jsonStr(targetSet, "id").empty()) targetSets.push_back({jsonStr(targetSet, "name"), jsonStr(targetSet, "id")});
    }
    m_targetSet = &addScheduleControl<SelectBox>(form, "Target set", std::move(targetSets));
    m_targetSet->semanticId = "scheduleEditor/targetSet";

    std::vector<std::string> existingUrls = jsonStrList(m_existing, "urls");
    m_urls = &addScheduleControl<nuski::ui::TextEdit>(form, "URLs", Platform::join(existingUrls, "\n"));
    m_urls->semanticId = "scheduleEditor/urls";
    m_urls->placeholder = "https://example.com\nhttps://example.com/about";
    m_urls->preferred.height = 96.f;

    m_type = &addScheduleControl<SelectBox>(form, "Recurrence",
        std::vector<SelectBox::Option>{{"Once", "once"}, {"Daily", "daily"}, {"Weekly", "weekly"},
                                      {"Monthly", "monthly"}, {"Interval", "interval"}});
    m_type->semanticId = "scheduleEditor/recurrence";
    m_type->selectData(jsonStr(recurrence, "type", "daily"));

    std::string onceText;
    if (const auto at = parseIsoUtc(jsonStr(recurrence, "at"))) {
      if (const auto local = TimeZone::utcToLocal(*at, oldZone)) onceText = civilText(*local, true);
    }
    if (onceText.empty()) {
      const auto tomorrow = std::chrono::system_clock::now() + std::chrono::hours(24);
      if (const auto local = TimeZone::utcToLocal(tomorrow, oldZone)) onceText = civilText(*local, true);
    }
    m_once = &addScheduleControl<nuski::ui::LineEdit>(form, "Run once at", onceText);
    m_once->semanticId = "scheduleEditor/runAt";
    m_once->placeholder = "YYYY-MM-DD HH:MM";

    m_time = &addScheduleControl<nuski::ui::LineEdit>(form, "Time", jsonStr(recurrence, "time", "09:00"));
    m_time->semanticId = "scheduleEditor/time";
    m_time->placeholder = "HH:MM";

    auto &weekdayRow = form.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 7.f);
    weekdayRow.semanticId = "scheduleEditor/weekdays";
    weekdayRow.align = nuski::ui::Align::Center;
    weekdayRow.flexShrink = 0.f;
    auto &daysLabel = weekdayRow.emplace<nuski::ui::Label>("Days", 13.f, true);
    daysLabel.preferred.width = 150.f;
    daysLabel.flexShrink = 0.f;
    const char *names[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    std::vector<int> oldDays;
    for (const Json &value : jsonArr(recurrence, "daysOfWeek")) oldDays.push_back(static_cast<int>(jsonValInt64(value)));
    for (int day = 1; day <= 7; ++day) {
      const bool checked = oldDays.empty() ? day == 1 : std::ranges::find(oldDays, day) != oldDays.end();
      auto &box = weekdayRow.emplace<nuski::ui::CheckBox>(names[day - 1], checked);
      box.semanticId = "scheduleEditor/weekday/" + std::to_string(day);
      box.flexShrink = 0.f;
      m_weekdays.push_back(&box);
    }

    std::vector<SelectBox::Option> monthDays;
    for (int day = 1; day <= 31; ++day) monthDays.push_back({std::to_string(day), std::to_string(day)});
    monthDays.push_back({"Last day", "last"});
    m_monthDay = &addScheduleControl<SelectBox>(form, "Day of month", std::move(monthDays));
    m_monthDay->semanticId = "scheduleEditor/dayOfMonth";
    if (const Json *dayValue = jsonFind(recurrence, "day")) {
      if (!jsonValStr(*dayValue).empty()) m_monthDay->selectData(jsonValStr(*dayValue));
      else m_monthDay->selectData(std::to_string(jsonValInt64(*dayValue, 1)));
    }

    m_interval = &addScheduleControl<nuski::ui::SpinBox>(form, "Interval", 15.0, 525600.0,
        static_cast<double>(jsonInt(recurrence, "minutes", 60)), 15.0, 0);
    m_interval->semanticId = "scheduleEditor/interval";
    m_interval->tooltip = "Minutes";

    std::vector<SelectBox::Option> zones;
    for (const std::string &zone : TimeZone::availableTimeZones()) zones.push_back({zone, zone});
    if (zones.empty()) zones.push_back({"UTC", "UTC"});
    m_zone = &addScheduleControl<SelectBox>(form, "Time zone", std::move(zones));
    m_zone->semanticId = "scheduleEditor/timeZone";
    if (!m_zone->selectData(oldZone)) m_zone->selectData(TimeZone::systemTimeZoneId());

    auto &note = form.emplace<HelperBanner>(
        "Weekly supports any combination of days. Monthly dates beyond a shorter month's end run on that month's final day. Once schedules disable themselves after running.");
    note.semanticId = "scheduleEditor/help";
    note.flexShrink = 0.f;
    m_error = &form.emplace<StyledLabel>("", 13.f, StyledLabel::Tone::Danger);
    m_error->semanticId = "scheduleEditor/error";
    m_error->visible = false;
    m_error->flexShrink = 0.f;

    auto &save = buttonBar.emplace<nuski::ui::Button>("Save", nuski::ui::ButtonVariant::Primary);
    save.semanticId = "scheduleEditor/save";
    m_save = &save;
    auto &cancel = buttonBar.emplace<nuski::ui::Button>("Cancel");
    cancel.semanticId = "scheduleEditor/cancel";

    const nuski::WeakRef<ScheduleEditorDialog> weak(*this);
    save.keep(save.clicked.connect(weak, [weak](ScheduleEditorDialog &self) { self.submit(); }));
    cancel.keep(cancel.clicked.connect(weak, [weak](ScheduleEditorDialog &self) { self.reject(); }));
    m_type->keep(m_type->changed.connect(weak, [weak](ScheduleEditorDialog &self, std::size_t) { self.updateFields(); }));
    m_targetSource->keep(m_targetSource->changed.connect(weak, [weak](ScheduleEditorDialog &self, std::size_t) { self.updateFields(); }));
    if (!jsonStr(m_existing, "targetSetId").empty()) {
      m_targetSource->selectData("targetSet");
      m_targetSet->selectData(jsonStr(m_existing, "targetSetId"));
    }
    updateFields();
  }

  void updateFields() {
    const std::string type = m_type->currentData();
    m_once->states.enabled = type == "once";
    m_time->states.enabled = type == "daily" || type == "weekly" || type == "monthly";
    for (nuski::ui::CheckBox *box : m_weekdays) box->states.enabled = type == "weekly";
    m_monthDay->states.enabled = type == "monthly";
    m_interval->states.enabled = type == "interval";
    m_zone->states.enabled = type != "interval";
    const bool setMode = m_targetSource->currentData() == "targetSet";
    m_targetSet->states.enabled = setMode;
    m_urls->states.enabled = !setMode;
  }

  bool buildRecurrence(JsonObj &recurrence, std::string &error) const {
    const std::string type = m_type->currentData();
    const std::string zone = m_zone->currentData().empty() ? TimeZone::systemTimeZoneId() : m_zone->currentData();
    if (type == "once") {
      CivilDateTime local;
      if (!parseCivilDateTime(Platform::trim(m_once->text()), local)) {
        error = "Enter the one-time run date and time as YYYY-MM-DD HH:MM.";
        return false;
      }
      std::string zoneError;
      const auto utc = TimeZone::localToUtc(local, zone, &zoneError);
      if (!utc) {
        error = zoneError.empty() ? "The selected time zone is not valid." : zoneError;
        return false;
      }
      recurrence = JsonObj{{"type", "once"}, {"at", formatIsoUtc(*utc, true)}, {"timeZone", zone}};
      return true;
    }
    if (type == "interval") {
      recurrence = JsonObj{{"type", "interval"}, {"minutes", static_cast<std::int64_t>(std::llround(m_interval->value()))}};
      return true;
    }
    int hour = 0;
    int minute = 0;
    if (!parseClockTime(Platform::trim(m_time->text()), hour, minute)) {
      error = "Enter the time of day as HH:MM.";
      return false;
    }
    const std::string time = civilText(CivilDateTime{1970, 1, 1, hour, minute, 0}, false);
    if (type == "daily") recurrence = JsonObj{{"type", "daily"}, {"time", time}};
    else if (type == "weekly") {
      JsonArr days;
      for (std::size_t i = 0; i < m_weekdays.size(); ++i) {
        if (m_weekdays[i]->states.checked) days.emplace_back(static_cast<std::int64_t>(i + 1));
      }
      if (days.empty()) {
        error = "Select at least one weekday.";
        return false;
      }
      recurrence = JsonObj{{"type", "weekly"}, {"time", time}, {"daysOfWeek", std::move(days)}};
    } else if (type == "monthly") {
      const std::string day = m_monthDay->currentData();
      recurrence = JsonObj{{"type", "monthly"}, {"time", time}};
      if (day == "last") recurrence["day"] = "last";
      else recurrence["day"] = static_cast<std::int64_t>(std::stoi(day.empty() ? "1" : day));
    } else {
      error = "Choose a recurrence type.";
      return false;
    }
    recurrence["timeZone"] = zone;
    return true;
  }

  void showError(const std::string &message) {
    m_error->setText(message);
    m_error->visible = !message.empty();
    m_host.requestRepaint();
  }

  void submit() {
    if (m_saving) return;
    const std::string name = Platform::trim(m_name->text());
    const bool setMode = m_targetSource->currentData() == "targetSet";
    const std::vector<std::string> urls = scheduleUrlLines(m_urls->text());
    if (name.empty() || (setMode ? m_targetSet->currentData().empty() : urls.empty())) {
      showError("Enter a schedule name and choose a target set or at least one URL.");
      return;
    }
    JsonObj recurrence;
    std::string error;
    if (!buildRecurrence(recurrence, error)) {
      showError(error);
      return;
    }
    showError({});
    JsonObj schedule = m_existing;
    schedule["name"] = name;
    schedule["enabled"] = m_enabled->states.checked;
    schedule["profileId"] = m_profile->currentData().empty() ? "default" : m_profile->currentData();
    schedule["targetSetId"] = setMode ? m_targetSet->currentData() : std::string{};
    schedule["urls"] = setMode ? JsonArr{} : stringListToJson(urls);
    schedule["recurrence"] = std::move(recurrence);

    const nuski::WeakRef<ScheduleEditorDialog> weak(*this);
    const bool enabled = m_enabled->states.checked;
    m_saving = true;
    if (m_save) m_save->states.enabled = false;
    m_host.requestRepaint();
    m_host.agent().call("schedule.upsert",
        {{"projectId", m_host.state().projectId}, {"schedule", schedule}},
        [weak, enabled](const JsonObj &) {
          weak.invoke([enabled](ScheduleEditorDialog &self) {
            self.m_saving = false;
            if (self.m_save) self.m_save->states.enabled = true;
            self.m_host.refreshSchedules();
            if (enabled) self.m_host.promptForAutostart();
            if (self.m_onSaved) self.m_onSaved();
            self.accept();
          });
        },
        [weak](const std::string &message) {
          weak.invoke([&](ScheduleEditorDialog &self) {
            self.m_saving = false;
            if (self.m_save) self.m_save->states.enabled = true;
            self.showError(message);
            self.m_host.showToast("Could not save schedule", message, nuski::ui::ToastSeverity::Error);
          });
        });
  }
};

} // namespace

std::unique_ptr<nuski::ui::ModalDialog> createScheduleEditorDialog(
    AppHost &host, const JsonObj &existingSchedule, std::function<void()> onSaved) {
  return std::make_unique<ScheduleEditorDialog>(host, existingSchedule, std::move(onSaved));
}

} // namespace CyberSnapper::Gui
