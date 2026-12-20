#include "gui/views/Views.h"

#include "core/TimeUtil.h"

#include <nuski/ui/data_views.h>
#include <nuski/ui/desktop_controls.h>

#include <string>
#include <vector>

namespace CyberSnapper::Gui {

namespace {

std::string scheduleDisplayTime(const std::string &iso) {
  return iso.empty() ? std::string("—") : formatLocalDisplay(iso);
}

std::string recurrenceLabel(const JsonObj &recurrence) {
  const std::string type = jsonStr(recurrence, "type");
  if (type == "interval") return "Every " + std::to_string(jsonInt(recurrence, "minutes", 60)) + " min";
  if (type == "once") return "Once · " + scheduleDisplayTime(jsonStr(recurrence, "at"));
  if (type.empty()) return {};
  std::string label = type;
  label[0] = static_cast<char>(label[0] >= 'a' && label[0] <= 'z' ? label[0] - 'a' + 'A' : label[0]);
  return label + " · " + jsonStr(recurrence, "time");
}

} // namespace

struct SchedulesView::Impl {
  explicit Impl(AppHost &host) : host(&host) {}

  AppHost *host;
  nuski::ui::TableView *table = nullptr;
  nuski::ui::Button *newButton = nullptr;
  nuski::ui::Button *edit = nullptr;
  nuski::ui::Button *toggle = nullptr;
  nuski::ui::Button *runNow = nullptr;
  nuski::ui::Button *remove = nullptr;
  nuski::ui::Button *refresh = nullptr;
  std::vector<JsonObj> schedules;

  JsonObj selected() const {
    const std::size_t row = table ? table->selectedRow() : nuski::ui::TableView::kNone;
    return row < schedules.size() ? schedules[row] : JsonObj{};
  }

  void updateButtons() {
    const bool has = !selected().empty();
    if (edit) edit->states.enabled = has;
    if (toggle) toggle->states.enabled = has;
    if (runNow) runNow->states.enabled = has;
    if (remove) remove->states.enabled = has;
  }
};

SchedulesView::SchedulesView(AppHost &host)
    : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f),
      m_impl(std::make_unique<Impl>(host)) {
  semanticId = "schedulesPage";
  accessibleName = "Schedules";

  auto &helper = emplace<HelperBanner>(
      "Schedules capture in the background while the CyberSnapper agent is running. The agent starts missed daily, weekly, and monthly schedules when it next starts.");
  helper.semanticId = "schedules/helper";
  helper.flexShrink = 0.f;

  m_impl->table = &emplace<nuski::ui::TableView>();
  m_impl->table->semanticId = "schedules/table";
  m_impl->table->accessibleName = "Schedules";
  m_impl->table->flexGrow = 1.f;
  m_impl->table->setColumns({{"name", "Name", 240.f, 130.f, true, true},
                             {"enabled", "Enabled", 82.f, 64.f, true, true},
                             {"recurrence", "Recurrence", 190.f, 120.f, true, true},
                             {"nextRun", "Next run", 170.f, 115.f, true, true},
                             {"lastStatus", "Last status", 130.f, 90.f, true, true}});
  m_impl->table->setRowKeyProvider([impl = m_impl.get()](std::size_t row) {
    return row < impl->schedules.size() ? jsonStr(impl->schedules[row], "id") : std::string{};
  });

  auto &buttons = emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
  buttons.semanticId = "schedules/actions";
  buttons.wrap = true;
  buttons.flexShrink = 0.f;
  m_impl->newButton = &buttons.emplace<nuski::ui::Button>("New Schedule", nuski::ui::ButtonVariant::Primary);
  m_impl->edit = &buttons.emplace<nuski::ui::Button>("Edit");
  m_impl->toggle = &buttons.emplace<nuski::ui::Button>("Enable / Disable");
  m_impl->runNow = &buttons.emplace<nuski::ui::Button>("Run Now");
  m_impl->remove = &buttons.emplace<nuski::ui::Button>("Remove", nuski::ui::ButtonVariant::Danger);
  m_impl->refresh = &buttons.emplace<nuski::ui::Button>("Refresh");
  const std::pair<nuski::ui::Button *, const char *> ids[] = {
      {m_impl->newButton, "schedules/new"}, {m_impl->edit, "schedules/edit"},
      {m_impl->toggle, "schedules/toggle"}, {m_impl->runNow, "schedules/runNow"},
      {m_impl->remove, "schedules/remove"}, {m_impl->refresh, "schedules/refresh"}};
  for (const auto &[button, id] : ids) {
    button->semanticId = id;
    button->flexShrink = 0.f;
  }

  const nuski::WeakRef<SchedulesView> weak(*this);
  m_impl->table->keep(m_impl->table->selectionChanged.connect(weak, [weak](SchedulesView &self, std::size_t) {
    self.m_impl->updateButtons();
    self.m_impl->host->requestRepaint();
  }));
  m_impl->table->keep(m_impl->table->rowActivated.connect(weak, [weak](SchedulesView &self, std::size_t) {
    const JsonObj schedule = self.m_impl->selected();
    if (!schedule.empty()) self.m_impl->host->openScheduleEditor(schedule);
  }));
  m_impl->newButton->keep(m_impl->newButton->clicked.connect(weak, [weak](SchedulesView &self) {
    self.m_impl->host->openScheduleEditor();
  }));
  m_impl->edit->keep(m_impl->edit->clicked.connect(weak, [weak](SchedulesView &self) {
    const JsonObj schedule = self.m_impl->selected();
    if (!schedule.empty()) self.m_impl->host->openScheduleEditor(schedule);
  }));
  m_impl->toggle->keep(m_impl->toggle->clicked.connect(weak, [weak](SchedulesView &self) {
    JsonObj schedule = self.m_impl->selected();
    if (schedule.empty()) return;
    schedule["enabled"] = !jsonBool(schedule, "enabled", true);
    self.m_impl->host->agent().call("schedule.upsert",
        {{"projectId", self.m_impl->host->state().projectId}, {"schedule", schedule}},
        [weak](const JsonObj &) { weak.invoke([](SchedulesView &view) { view.m_impl->host->refreshSchedules(); }); },
        [weak](const std::string &message) {
          weak.invoke([&](SchedulesView &view) { view.m_impl->host->showToast("Could not update schedule", message, nuski::ui::ToastSeverity::Error); });
        });
  }));
  m_impl->runNow->keep(m_impl->runNow->clicked.connect(weak, [weak](SchedulesView &self) {
    const std::string id = jsonStr(self.m_impl->selected(), "id");
    if (id.empty()) return;
    self.m_impl->host->agent().call("schedule.runNow",
        {{"projectId", self.m_impl->host->state().projectId}, {"scheduleId", id}},
        [weak](const JsonObj &) {
          weak.invoke([](SchedulesView &view) {
            view.m_impl->host->setStatusMessage("Capture queued");
            view.m_impl->host->refreshJobs();
          });
        },
        [weak](const std::string &message) {
          weak.invoke([&](SchedulesView &view) { view.m_impl->host->showToast("Could not run schedule", message, nuski::ui::ToastSeverity::Error); });
        });
  }));
  m_impl->remove->keep(m_impl->remove->clicked.connect(weak, [weak](SchedulesView &self) {
    const JsonObj schedule = self.m_impl->selected();
    const std::string id = jsonStr(schedule, "id");
    if (id.empty()) return;
    self.m_impl->host->showConfirm("Remove schedule?", "The schedule will be removed permanently. Captures already queued by it are not affected.", "Remove",
        [weak, id]() {
          weak.invoke([&](SchedulesView &view) {
            view.m_impl->host->agent().call("schedule.remove",
                {{"projectId", view.m_impl->host->state().projectId}, {"scheduleId", id}},
                [weak](const JsonObj &) { weak.invoke([](SchedulesView &inner) { inner.m_impl->host->refreshSchedules(); }); },
                [weak](const std::string &message) {
                  weak.invoke([message](SchedulesView &inner) {
                    inner.m_impl->host->showToast("Could not remove schedule", message, nuski::ui::ToastSeverity::Error);
                  });
                });
          });
        }, true);
  }));
  m_impl->refresh->keep(m_impl->refresh->clicked.connect(weak, [weak](SchedulesView &self) { self.m_impl->host->refreshSchedules(); }));
  m_impl->updateButtons();
  refreshSchedules();
}

SchedulesView::~SchedulesView() = default;

void SchedulesView::refreshSchedules() {
  std::string selected;
  if (const JsonObj current = m_impl->selected(); !current.empty()) selected = jsonStr(current, "id");
  m_impl->schedules.clear();
  std::vector<std::vector<std::string>> rows;
  for (const Json &value : m_impl->host->state().schedules) {
    JsonObj schedule = jsonValObj(value);
    if (schedule.empty()) continue;
    rows.push_back({jsonStr(schedule, "name"), jsonBool(schedule, "enabled", true) ? "Yes" : "No",
                    recurrenceLabel(jsonObj(schedule, "recurrence")),
                    scheduleDisplayTime(jsonStr(schedule, "nextRun")), jsonStr(schedule, "lastStatus")});
    m_impl->schedules.push_back(std::move(schedule));
  }
  m_impl->table->setRows(std::move(rows));
  std::size_t select = nuski::ui::TableView::kNone;
  for (std::size_t i = 0; i < m_impl->schedules.size(); ++i) {
    if (jsonStr(m_impl->schedules[i], "id") == selected) select = i;
  }
  if (select == nuski::ui::TableView::kNone && !m_impl->schedules.empty()) select = 0;
  if (select != nuski::ui::TableView::kNone) m_impl->table->selectRow(select);
  else m_impl->table->clearSelection();
  m_impl->updateButtons();
  m_impl->host->requestRepaint();
}

bool SchedulesView::prepareScreenshotScene() {
  if (m_impl->schedules.empty()) refreshSchedules();
  if (m_impl->schedules.empty()) return false;
  m_impl->table->selectRow(0);
  m_impl->updateButtons();
  return true;
}

} // namespace CyberSnapper::Gui
