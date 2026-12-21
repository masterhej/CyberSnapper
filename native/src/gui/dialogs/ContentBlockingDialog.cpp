#include "gui/dialogs/Dialogs.h"

#include "core/ContentRulesets.h"
#include "core/PlatformUtil.h"

#include <nuski/ui/scroll_area.h>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <regex>

namespace CyberSnapper::Gui {
using namespace nuski::ui;

namespace {
bool validDomain(const std::string &domain) {
  static const std::regex invalid(R"([^a-z0-9*_.\-])");
  return !domain.empty() && !std::regex_search(domain, invalid);
}

std::vector<std::string> domains(const std::string &text) {
  return parseCommaList(Platform::toLowerAscii(text));
}

constexpr auto kDomainError = "Enter valid comma-separated domains without paths or protocols.";

void requestFrame(UiContext *ctx) {
  if (ctx && ctx->window) ctx->window->requestFrame();
}

void retire(Widget &row, UiContext *ctx) {
  if (ctx) ctx->destroyLater(row);
  else row.parent()->take(row);
}

std::string listCaption(const std::string &id, const std::string &status) {
  for (const auto &list : subscriptionCatalog())
    if (list.id == id) return list.name + "  ·  " + status;
  return id;
}
} // namespace

ContentBlockingDialog::ContentBlockingDialog(const JsonObj &settings, RpcInvoker rpc)
    : ModalDialog("Configure Content Blocking"), m_rpc(std::move(rpc)),
      m_enabled(jsonBool(settings, "enabled", true)),
      m_initialSelectedRulesetIds(jsonStrList(settings, "customRulesetIds")) {
  semanticId = "contentBlockingDialog";
  // Keep keyboard focus on the controls. The base modal accepts Return
  // directly, bypassing the Save button's validation and pending writes.
  states.focusable = false;
  preferred = {880, 720};
  heading.flexShrink = buttonBar.flexShrink = 0;
  auto &scroll = body.emplace<ScrollArea>();
  scroll.flexGrow = 1;
  auto &content = scroll.emplace<FlexBox>(Direction::Column, 10.f, 2.f);
  auto &lists = content.emplace<CardBox>("Filter lists").body;
  const auto selected = jsonStrList(settings, "subscriptionIds");
  std::string previous;
  for (const auto &list : subscriptionCatalog()) {
    const std::string category = list.id.ends_with("-cookie") ? "Cookies"
        : list.id == "easylist-ads" ? "Ads" : list.id == "easyprivacy" ? "Trackers" : "Other annoyances";
    auto &row = lists.emplace<FlexBox>(Direction::Row, 8.f);
    row.align = Align::Center;
    row.emplace<Label>(category == previous ? "" : category, 13.f, true).preferred.width = 152;
    previous = category;
    std::error_code ec;
    const auto path = ContentRulesets::cachedListPath(list.id);
    const bool cached = std::filesystem::is_regular_file(std::u8string(path.begin(), path.end()), ec);
    const bool checked = jsonHas(settings, "subscriptionIds")
        ? std::ranges::find(selected, list.id) != selected.end() : list.defaultEnabled;
    auto &check = row.emplace<CheckBox>(listCaption(list.id, cached ? "Cached" : "Not downloaded"), checked);
    check.tooltip = list.sourceUrl + "\n" + list.license;
    check.flexGrow = 1;
    m_subscriptionIds.push_back(list.id);
    m_subscriptionChecks.push_back(&check);
  }

  auto &consent = content.emplace<CardBox>("Consent handling").body;
  auto strategy = std::make_unique<SelectBox>();
  m_consentStrategy = strategy.get();
  strategy->accessibleName = "Consent prompts";
  strategy->semanticId = "contentBlocking/strategy";
  strategy->addOption("Reject first, then dismiss", "rejectThenDismiss");
  strategy->addOption("Dismiss only", "dismiss");
  strategy->selectData(jsonStr(settings, "consentStrategy", "rejectThenDismiss"));
  addFormRow(consent, "Consent prompts", std::move(strategy));
  auto exceptions = std::make_unique<LineEdit>(joinCommaList(jsonArr(settings, "disabledDomains")));
  m_disabledDomains = exceptions.get();
  exceptions->accessibleName = "Disabled domains";
  exceptions->semanticId = "contentBlocking/disabledDomains";
  exceptions->placeholder = "example.org, shop.example.com";
  addFormRow(consent, "Disabled domains", std::move(exceptions));

  m_rulesetsSection = &content.emplace<CardBox>("Custom rulesets").body;
  m_rulesetsSection->states.enabled = bool(m_rpc);
  auto &columns = m_rulesetsSection->emplace<FlexBox>(Direction::Row, 14.f);
  auto &sidebar = columns.emplace<FlexBox>(Direction::Column, 6.f);
  sidebar.preferred.width = 210;
  m_addRulesetBtn = &sidebar.emplace<Button>("New ruleset");
  m_addRulesetBtn->semanticId = "contentBlocking/newRuleset";
  m_addRulesetBtn->states.enabled = false;
  m_addRulesetBtn->keep(m_addRulesetBtn->clicked.connect([this] { addNewRuleset(); }));
  m_rulesetListBox = &sidebar.emplace<FlexBox>(Direction::Column, 4.f);
  m_rulesetListBox->semanticId = "contentRulesetList";
  m_editorBox = &columns.emplace<FlexBox>(Direction::Column, 6.f);
  m_editorBox->semanticId = "contentBlocking/editor";
  m_editorBox->flexGrow = 1;
  m_editorBox->states.enabled = false;
  auto name = std::make_unique<LineEdit>();
  m_rulesetName = name.get();
  name->accessibleName = "Name";
  addFormRow(*m_editorBox, "Name", std::move(name), 64.f);
  m_editorBox->emplace<Label>("Filters", 13.f, true);
  m_rulesText = &m_editorBox->emplace<TextEdit>();
  m_rulesText->accessibleName = "Filters";
  m_rulesText->monospace = true;
  m_rulesText->preferred.height = 100;
  m_rulesText->placeholder = "example.org##.banner";
  for (auto *field : {m_rulesetName, static_cast<LineEdit *>(m_rulesText)})
    field->keep(field->changed.connect([this](const auto &) { markDirty(); }));
  m_editorBox->emplace<Label>("Structured actions", 13.f, true);
  m_actionsListBox = &m_editorBox->emplace<FlexBox>(Direction::Column, 5.f);
  auto &actions = m_editorBox->emplace<FlexBox>(Direction::Row, 6.f);
  auto &add = actions.emplace<Button>("Add action");
  add.keep(add.clicked.connect([this] {
    if (m_actionRows.size() >= 200) return showError("A ruleset can have up to 200 actions.");
    addActionRow();
    markDirty();
  }));
  auto &remove = actions.emplace<Button>("Remove last", ButtonVariant::Ghost);
  remove.keep(remove.clicked.connect([this] { removeLastActionRow(); }));

  m_errorLabel = &body.emplace<StyledLabel>("", 13.f, StyledLabel::Tone::Danger);
  m_errorLabel->semanticId = "contentBlocking/error";
  m_errorLabel->wordWrap = true;
  m_errorLabel->flexShrink = 0;
  m_errorLabel->visible = false;
  m_disabledDomains->keep(m_disabledDomains->changed.connect([this](const std::string &text) {
    if (m_filling) return;
    showError(std::ranges::all_of(domains(text), validDomain) ? "" : kDomainError);
  }));
  for (auto *field : {m_disabledDomains, m_rulesetName})
    field->keep(field->enterPressed.connect([this] { acceptDialog(); }));
  auto &cancel = buttonBar.emplace<Button>("Cancel", ButtonVariant::Ghost);
  cancel.keep(cancel.clicked.connect([this] { reject(); }));
  auto &save = buttonBar.emplace<Button>("Save", ButtonVariant::Primary);
  save.keep(save.clicked.connect([this] { acceptDialog(); }));
  if (m_rpc) {
    refreshSubscriptionStatus();
    loadRulesets();
  }
}

JsonObj ContentBlockingDialog::settings() const {
  std::vector<std::string> subscriptions;
  for (std::size_t i = 0; i < m_subscriptionIds.size(); ++i)
    if (m_subscriptionChecks[i]->states.checked) subscriptions.push_back(m_subscriptionIds[i]);

  // Keep selections even while the list is loading or the agent is unavailable.
  std::vector<std::string> ids;
  for (const auto &id : m_initialSelectedRulesetIds)
    if (!id.empty() && std::ranges::find(ids, id) == ids.end()) ids.push_back(id);
  for (const auto &entry : m_rulesets) {
    if (!entry.checked) std::erase(ids, entry.id);
    else if (std::ranges::find(ids, entry.id) == ids.end()) ids.push_back(entry.id);
  }
  return {{"enabled", m_enabled}, {"consentStrategy", m_consentStrategy->currentData()},
          {"subscriptionIds", stringListToJson(subscriptions)}, {"customRulesetIds", stringListToJson(ids)},
          {"disabledDomains", stringListToJson(domains(m_disabledDomains->text()))}, {"versionPolicy", "latest"}};
}

bool ContentBlockingDialog::isRulesetChecked(std::size_t index) const noexcept {
  return index < m_rulesets.size() && m_rulesets[index].checked;
}

bool ContentBlockingDialog::isEditorEnabled() const noexcept {
  return m_editorBox->states.enabled;
}

void ContentBlockingDialog::refreshSubscriptionStatus() {
  const nuski::WeakRef weak(*this);
  m_rpc("contentBlocking.status", {}, [weak](const JsonObj &result) {
    weak.invoke([&](ContentBlockingDialog &self) {
      for (const auto &item : jsonArr(result, "subscriptions")) {
        const auto sub = jsonValObj(item);
        const auto id = jsonStr(sub, "id");
        const auto it = std::ranges::find(self.m_subscriptionIds, id);
        if (it == self.m_subscriptionIds.end()) continue;
        auto &check = *self.m_subscriptionChecks[it - self.m_subscriptionIds.begin()];
        check.accessibleName = listCaption(id, jsonBool(sub, "downloaded")
            ? std::to_string(jsonInt64(sub, "ruleCount")) + " rules" : "Not downloaded");
      }
      requestFrame(self.contextPtr());
    });
  }, [weak](const std::string &error) {
    weak.invoke([&](ContentBlockingDialog &self) { self.showError(error); });
  });
}

void ContentBlockingDialog::loadRulesets() {
  const nuski::WeakRef weak(*this);
  m_rpc("contentRuleset.list", {}, [weak](const JsonObj &result) {
    weak.invoke([&](ContentBlockingDialog &self) {
      const auto &ids = self.m_initialSelectedRulesetIds;
      for (const auto &item : jsonArr(result, "contentRulesets")) {
        auto data = jsonValObj(item);
        const auto id = jsonStr(data, "id");
        if (id.empty() || jsonStr(data, "kind", "custom") != "custom") continue;
        self.m_rulesets.push_back({id, std::ranges::find(ids, id) != ids.end(), false, std::move(data)});
      }
      self.m_addRulesetBtn->states.enabled = true;
      self.rebuildRulesetList();
      if (!self.m_rulesets.empty()) self.showRulesetRow(0);
      requestFrame(self.contextPtr());
    });
  }, [weak](const std::string &error) {
    weak.invoke([&](ContentBlockingDialog &self) { self.showError(error); });
  });
}

void ContentBlockingDialog::rebuildRulesetList() {
  for (std::size_t i = 0; i < m_rulesets.size(); ++i) {
    auto &entry = m_rulesets[i];
    if (entry.check) continue;
    auto &row = m_rulesetListBox->emplace<FlexBox>(Direction::Row, 4.f);
    entry.check = &row.emplace<CheckBox>("Use " + jsonStr(entry.data, "name"), entry.checked);
    entry.check->showLabel = false;
    entry.check->flexShrink = 0;
    entry.check->keep(entry.check->toggled.connect([this, i](bool checked) {
      if (!m_filling) m_rulesets[i].checked = checked;
    }));
    entry.selectBtn = &row.emplace<Button>(jsonStr(entry.data, "name"), ButtonVariant::Ghost);
    entry.selectBtn->flexGrow = 1;
    entry.selectBtn->keep(entry.selectBtn->clicked.connect([this, i] { showRulesetRow(static_cast<int>(i)); }));
  }
}

void ContentBlockingDialog::showRulesetRow(int index) {
  if (index == m_currentRulesetIndex) return;
  if (m_currentRulesetIndex >= 0) {
    auto &old = m_rulesets[m_currentRulesetIndex];
    if (old.staged) old.data = editorRuleset();
    old.selectBtn->states.selected = false;
  }
  m_filling = true;
  m_currentRulesetIndex = index;
  auto &entry = m_rulesets[index];
  entry.selectBtn->states.selected = true;
  m_editorBox->states.enabled = true;
  m_rulesetName->setText(jsonStr(entry.data, "name"));
  m_rulesText->setText(jsonStr(entry.data, "rulesText"));
  while (!m_actionRows.empty()) removeLastActionRow();
  for (const auto &action : jsonArr(entry.data, "actions")) addActionRow(jsonValObj(action));
  m_filling = false;
}

void ContentBlockingDialog::addNewRuleset() {
  if (!m_rpc || !m_addRulesetBtn->states.enabled) return;
  const auto id = newId();
  m_rulesets.push_back({id, true, true, {{"id", id}, {"name", "New ruleset"}, {"kind", "custom"}}});
  rebuildRulesetList();
  showRulesetRow(static_cast<int>(m_rulesets.size() - 1));
}

void ContentBlockingDialog::addActionRow(const JsonObj &action) {
  auto &line = m_actionsListBox->emplace<FlexBox>(Direction::Row, 5.f);
  ActionRowWidgets row;
  row.domains = &line.emplace<LineEdit>(joinCommaList(jsonArr(action, "domains")));
  row.domains->accessibleName = row.domains->placeholder = "Domains";
  row.selector = &line.emplace<LineEdit>(jsonStr(action, "selector"));
  row.selector->accessibleName = row.selector->placeholder = "CSS selector";
  row.domains->flexGrow = row.selector->flexGrow = 1;
  row.action = &line.emplace<SelectBox>();
  row.action->accessibleName = "Action";
  row.action->addOption("Hide", "hide");
  row.action->addOption("Click", "click");
  row.action->selectData(jsonStr(action, "action", "hide"));
  row.action->preferred.width = 90;
  row.delayMs = &line.emplace<LineEdit>(std::to_string(jsonInt(action, "delayMs")));
  row.delayMs->accessibleName = "Delay (ms)";
  row.delayMs->preferred.width = 72;
  row.action->flexShrink = row.delayMs->flexShrink = 0;
  row.delayMs->tooltip = "Delay in milliseconds (0–5000)";
  for (auto *field : {row.domains, row.selector, row.delayMs}) {
    field->keep(field->changed.connect([this](const auto &) { markDirty(); }));
    field->keep(field->enterPressed.connect([this] { acceptDialog(); }));
  }
  row.action->keep(row.action->changed.connect([this](std::size_t) { markDirty(); }));
  m_actionRows.push_back(row);
}

void ContentBlockingDialog::removeLastActionRow() {
  if (m_actionRows.empty()) return;
  auto &row = *m_actionRows.back().domains->parent();
  m_actionRows.pop_back();
  retire(row, contextPtr());
  markDirty();
}

void ContentBlockingDialog::markDirty() {
  if (m_filling || m_currentRulesetIndex < 0) return;
  auto &entry = m_rulesets[m_currentRulesetIndex];
  entry.staged = true;
  const auto name = Platform::trim(m_rulesetName->text());
  entry.selectBtn->accessibleName = name.empty() ? "Untitled" : name;
  entry.check->accessibleName = "Use " + entry.selectBtn->accessibleName;
  showError({});
}

JsonObj ContentBlockingDialog::editorRuleset() const {
  JsonArr actions;
  for (const auto &row : m_actionRows) {
    const auto text = Platform::trim(row.delayMs->text());
    int delay = -1;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, delay);
    if (result.ec != std::errc{} || result.ptr != end) delay = -1;
    actions.emplace_back(JsonObj{{"domains", stringListToJson(domains(row.domains->text()))},
                                 {"selector", Platform::trim(row.selector->text())},
                                 {"action", row.action->currentData()}, {"delayMs", delay}});
  }
  const auto &entry = m_rulesets[m_currentRulesetIndex];
  auto data = entry.data;
  data["id"] = entry.id;
  data["name"] = Platform::trim(m_rulesetName->text());
  data["rulesText"] = m_rulesText->text();
  data["actions"] = std::move(actions);
  return data;
}

std::string ContentBlockingDialog::validateRuleset(const JsonObj &ruleset) const {
  if (jsonStr(ruleset, "name").empty()) return "Enter a ruleset name.";
  const auto filters = jsonStr(ruleset, "rulesText");
  if (filters.size() > 10 * 1024 * 1024) return "Filters must be at most 10 MiB.";
  const auto actions = jsonArr(ruleset, "actions");
  if (actions.size() > 200) return "A ruleset can have up to 200 actions.";
  if (actions.empty() && Platform::trim(filters).empty()) return "Add filters or a structured action.";
  static const std::regex selectorPattern(R"(^[A-Za-z0-9_\-.>#\[\]=|^$:*~\s,"']+$)");
  for (const auto &item : actions) {
    const auto action = jsonValObj(item);
    const auto names = jsonStrList(action, "domains");
    if (names.empty() || names.size() > 8 || !std::ranges::all_of(names, validDomain))
      return "Each action needs 1–8 valid domains.";
    const auto selector = jsonStr(action, "selector");
    if (selector.size() > 200 || selector.find("..") != std::string::npos ||
        !std::regex_match(selector, selectorPattern)) return "Enter a valid selector of up to 200 characters.";
    const auto kind = jsonStr(action, "action");
    if (kind != "hide" && kind != "click") return "Choose Hide or Click for each action.";
    const auto delay = jsonInt(action, "delayMs", -1);
    if (delay < 0 || delay > 5000) return "Delay must be a whole number from 0 to 5000 ms.";
  }
  return {};
}

void ContentBlockingDialog::showError(const std::string &msg) {
  m_errorLabel->setText(msg);
  m_errorLabel->visible = !msg.empty();
  requestFrame(contextPtr());
}

void ContentBlockingDialog::acceptDialog() {
  if (!states.enabled || !visible) return;
  if (!std::ranges::all_of(domains(m_disabledDomains->text()), validDomain))
    return showError(kDomainError);
  if (jsonArr(settings(), "customRulesetIds").size() > 64)
    return showError("Select up to 64 custom rulesets per profile.");
  if (m_currentRulesetIndex >= 0 && m_rulesets[m_currentRulesetIndex].staged)
    m_rulesets[m_currentRulesetIndex].data = editorRuleset();

  // Validate the entire draft before making the first project change.
  for (std::size_t i = 0; i < m_rulesets.size(); ++i) {
    if (!m_rulesets[i].staged) continue;
    if (auto error = validateRuleset(m_rulesets[i].data); !error.empty()) {
      showRulesetRow(static_cast<int>(i));
      return showError(error);
    }
  }
  // Send one write at a time. On retry, skip entries the agent already saved.
  showError({});
  const auto saveNext = [](auto next, ContentBlockingDialog &dialog, std::size_t i) -> void {
    while (i < dialog.m_rulesets.size() && !dialog.m_rulesets[i].staged) ++i;
    const nuski::WeakRef weak(dialog);
    if (i == dialog.m_rulesets.size()) {
      dialog.settingsAccepted.emit(dialog.settings());
      weak.invoke([](ContentBlockingDialog &self) { self.accept(); });
      return;
    }
    dialog.states.enabled = false;
    dialog.m_rpc("contentRuleset.save", {{"ruleset", dialog.m_rulesets[i].data}},
        [weak, next, i](const JsonObj &result) {
      weak.invoke([&](ContentBlockingDialog &self) {
        if (!self.visible) return;
        auto &entry = self.m_rulesets[i];
        const auto id = jsonStr(jsonObj(result, "ruleset"), "id", entry.id);
        if (entry.id != id) {
          std::erase(self.m_initialSelectedRulesetIds, entry.id);
          entry.id = id;
          entry.data["id"] = id;
        }
        entry.staged = false;
        requestFrame(self.contextPtr());
        next(next, self, i + 1);
      });
    }, [weak](const std::string &error) {
      weak.invoke([&](ContentBlockingDialog &self) {
        self.states.enabled = true;
        self.showError(error);
      });
    });
  };
  saveNext(saveNext, *this, 0);
}

bool ContentBlockingDialog::onKey(const nuski::ui::KeyEvent &e, nuski::ui::UiContext &c) {
  if (e.key == nuski::window::Key::Return) {
    acceptDialog();
    return true;
  }
  return ModalDialog::onKey(e, c);
}

} // namespace CyberSnapper::Gui
