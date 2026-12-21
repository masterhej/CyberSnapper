#include "gui/AppWindow.h"

#include "core/PlatformUtil.h"

#include <nuski/window/window.h>

#include <algorithm>
#include <array>
#include <utility>

namespace CyberSnapper::Gui {
using namespace nuski::ui;
namespace {
using Tone = StyledLabel::Tone;
constexpr std::array kPages{"dashboard", "capture", "review", "history", "targets", "schedules",
                            "settings", "help"};

template<class Fn>
auto guarded(AppWindow &window, Fn fn) {
  return [weak = nuski::WeakRef(window), fn = std::move(fn)](const auto &...args) {
    weak.invoke([&](AppWindow &app) { std::invoke(fn, app, args...); });
  };
}

// A project switch can complete while an older page request is still in flight.
template<class Fn>
void queryProject(AppWindow &app, const std::string &method, Fn update, JsonObj params = {}) {
  const auto project = app.state().projectId;
  if (project.empty()) return;
  params["projectId"] = project;
  app.agent().call(method, params, guarded(app, [project, update](AppWindow &window, const JsonObj &result) {
    if (window.state().projectId == project) update(window, result);
  }));
}

void loadList(AppWindow &app, const std::string &method, const std::string &key,
              JsonArr AppState::*cache, nuski::Signal<> AppState::*signal) {
  queryProject(app, method, [key, cache, signal](AppWindow &window, const JsonObj &result) {
    auto &state = window.state();
    state.*cache = jsonArr(result, key);
    (state.*signal).emit();
  });
}

void requestBrowserOperation(AppWindow &app, const std::string &engine, bool verify, bool force) {
  JsonObj params{{"engine", engine}};
  if (!verify) params["force"] = force;
  app.agent().call(verify ? "browser.verify" : "browser.install", params,
    guarded(app, [engine](AppWindow &window, const JsonObj &result) {
      // The queue broadcasts progress before sending its acknowledgement.
      auto &state = window.state();
      if (jsonHas(result, "state") && (!state.browserStates.contains(engine) ||
          jsonStr(state.browserStates.at(engine), "installId") != jsonStr(result, "installId")))
        state.applyBrowserState(engine, result);
    }),
    guarded(app, [engine](AppWindow &window, const std::string &error) {
      window.showToast(humanizeToken(engine), error, ToastSeverity::Error);
    }));
}
} // namespace

AppWindow::AppWindow(nuski::EventLoop &loop, UiContext &context, bool headlessScreenshotMode)
    : m_loop(loop), m_context(context), m_headlessScreenshotMode(headlessScreenshotMode),
      m_agent(loop), m_root(std::make_unique<OverlayStack>()) {
  registerActions();
  buildUi();
  bindAgentSignals();
  if (!headlessScreenshotMode) restoreUiState();
}

AppWindow::~AppWindow() {
  detachLifetime();
  if (m_statusTimer) m_loop.cancelTimer(m_statusTimer);
}

void AppWindow::registerActions() {
  auto add = [&](std::string key, std::string label, std::function<void()> fn,
                 Key shortcut = Key::Unknown, std::string hint = {}, bool page = false) {
    Action action;
    action.id = std::move(key);
    action.label = std::move(label);
    action.trigger = std::move(fn);
    action.checkable = page;
    action.key = shortcut;
    action.shortcutHint = std::move(hint);
    if (action.shortcutHint.starts_with("Ctrl+")) action.mods = nuski::window::ModCtrl;
    m_actions.registerAction(std::move(action));
  };
  for (int i = 0; i <= kTabHelp; ++i) {
    add(kPages[i], humanizeToken(kPages[i]), [this, i] { setCurrentTab(i); },
        i == kTabHelp ? Key::F1 : Key::Unknown, i == kTabHelp ? "F1" : "", true);
  }
  add("newProject", "New Project…", [this] { openNewProjectFlow(); }, Key::N, "Ctrl+N");
  add("openProject", "Open Project…", [this] { openExistingProjectFlow(); }, Key::O, "Ctrl+O");
  add("refresh", "Refresh", [this] { refreshAll(); }, Key::F5, "F5");
  add("quit", "Quit", [this] {
    if (handleCloseRequest() && m_quitCallback) m_quitCallback();
  }, Key::Q, "Ctrl+Q");
  add("customize", "Customize Toolbar…", [this] { openToolbarCustomizer(); });
  add("about", "About CyberSnapper", [this] { showAbout(); });
  m_actions.bindShortcuts(m_context);
}

void AppWindow::buildUi() {
  m_root->semanticId = "app/root";
  m_root->accessibleName = "CyberSnapper";
  auto &shell = m_root->emplace<FlexBox>(Direction::Column);
  m_menuBar = &shell.emplace<MenuBar>(&m_actions);
  m_menuBar->flexShrink = 0;
  m_menuBar->addMenu("file", "File", {"newProject", "openProject", "refresh", "", "quit"});
  std::vector<std::string> viewItems(kPages.begin(), kPages.end());
  viewItems.insert(viewItems.end(), {"", "customize"});
  m_menuBar->addMenu("view", "View", std::move(viewItems));
  m_menuBar->addMenu("help", "Help", {"help", "about"});

  m_navBar = &shell.emplace<FlexBox>(Direction::Row, 6, 6);
  m_navBar->semanticId = "mainNavigation";
  m_navBar->role = SemanticRole::ToolBar;
  m_navBar->align = Align::Center;
  m_navBar->flexShrink = 0;
  m_navBar->emplace<Label>("Project:", 13, true).flexShrink = 0;
  m_projectCombo = &m_navBar->emplace<SelectBox>();
  m_projectCombo->semanticId = "projectCombo";
  m_projectCombo->accessibleName = "Project";
  m_projectCombo->preferred.width = 216;
  m_projectCombo->minSize.width = 96;
  m_projectCombo->keep(m_projectCombo->changed.connect([this](std::size_t) {
    switchProjectTo(m_projectCombo->currentData());
  }));
  m_navActionsHost = &m_navBar->emplace<FlexBox>(Direction::Row, 3);
  m_navActionsHost->align = Align::Center;
  m_navBar->emplace<Widget>().flexGrow = 1;
  m_moreButton = &m_navBar->emplace<Button>("More…");
  m_moreButton->semanticId = "moreButton";
  m_moreButton->flexShrink = 0;
  m_moreButton->keep(m_moreButton->clicked.connect([this] { openMoreMenu(); }));

  m_tabs = &shell.emplace<StackBox>();
  m_tabs->semanticId = "mainTabs";
  m_tabs->flexGrow = 1;
  m_dashboardView = &m_tabs->emplace<DashboardView>(*this);
  m_captureView = &m_tabs->emplace<CaptureView>(*this);
  m_reviewView = &m_tabs->emplace<ReviewView>(*this);
  m_historyView = &m_tabs->emplace<HistoryView>(*this);
  m_targetsView = &m_tabs->emplace<TargetsView>(*this);
  m_schedulesView = &m_tabs->emplace<SchedulesView>(*this);
  m_settingsView = &m_tabs->emplace<SettingsView>(*this);
  m_helpView = &m_tabs->emplace<HelpView>(*this);
  for (std::size_t i = 0; i < kPages.size(); ++i)
    m_tabs->children()[i]->accessibleName = humanizeToken(kPages[i]);

  m_statusBar = &shell.emplace<StatusBar>();
  m_statusBar->flexShrink = 0;
  m_statusBar->setSegment("message", "");
  // Both the leading group and its label default to a fixed width.
  auto &leading = *m_statusBar->children().front();
  leading.flexShrink = 1;
  auto &message = *leading.children().front();
  message.flexShrink = 1;
  message.allowElide = true;
  m_connectionStatus = &m_statusBar->emplace<StyledLabel>(m_state.connectionLabel, 13, Tone::Muted);
  m_connectionStatus->semanticId = "connectionStatus";
  m_connectionStatus->flexShrink = 0;
  m_toasts = &m_root->emplace<ToastHost>();
  m_tabs->active = kTabCapture;
  applyToolbarPreferences();
}

void AppWindow::applyToolbarPreferences() {
  for (auto &child : m_navActionsHost->children()) {
    if (!child->visible) continue;
    child->semanticId.clear();
    m_context.destroyLater(*child);
  }
  const auto pinned = m_state.toolbarPinned();
  for (const auto &key : m_state.toolbarOrder()) {
    if (std::ranges::find(pinned, key) == pinned.end()) continue;
    const auto *action = m_actions.find(key);
    if (!action) continue;
    auto &button = m_navActionsHost->emplace<Button>(action->label, ButtonVariant::Ghost);
    button.semanticId = key;
    button.tooltip = action->label;
    button.keep(button.clicked.connect([this, key] { m_actions.trigger(key); }));
  }
  setCurrentTab(currentTab());
}

void AppWindow::openMoreMenu() {
  auto menu = std::make_unique<PopupMenu>();
  menu->semanticId = "moreMenu";
  const auto pinned = m_state.toolbarPinned();
  for (const auto &key : m_state.toolbarOrder()) {
    if (std::ranges::find(pinned, key) != pinned.end()) continue;
    if (auto *action = m_actions.find(key))
      menu->addItem(key, action->label, action->checkable, action->checked, action->shortcutHint);
  }
  if (!menu->children().empty()) menu->addSeparator();
  menu->addItem("customize", m_actions.find("customize")->label);
  menu->keep(menu->triggered.connect(nuski::WeakRef(m_actions),
      [](ActionRegistry &registry, std::string id) { registry.trigger(id); }));
  m_root->push(std::move(menu), m_context, m_moreButton->bounds);
  requestRepaint();
}

void AppWindow::setCurrentTab(int index) {
  if (index < 0 || index > kTabHelp) return;
  m_tabs->active = index;
  for (int i = 0; i <= kTabHelp; ++i) {
    m_actions.setChecked(kPages[i], i == index);
    m_tabs->children()[i]->visible = i == index;
  }
  for (auto &button : m_navActionsHost->children()) {
    if (!button->visible) continue;
    button->states.selected = button->semanticId == kPages[index];
    button->states.checked = button->states.selected;
  }
  requestRepaint();
}

int AppWindow::currentTab() const noexcept { return static_cast<int>(m_tabs->active); }
void AppWindow::navigateToTab(int tabIndex) { setCurrentTab(tabIndex); }
void AppWindow::openReviewComparison(const std::string &id) {
  setCurrentTab(kTabReview);
  m_reviewView->selectComparisonById(id);
}
void AppWindow::openTargetSet(const std::string &id) {
  setCurrentTab(kTabTargets);
  m_targetsView->selectTargetSetById(id);
}

bool AppWindow::handleGlobalKey(const KeyEvent &e) {
  return e.pressed && !m_root->top() && currentTab() == kTabReview &&
         m_reviewView->handleShortcutKey(e, m_context);
}

void AppWindow::setRepaintCallback(std::function<void()> callback) { m_repaintCallback = std::move(callback); }
void AppWindow::setQuitCallback(std::function<void()> callback) { m_quitCallback = std::move(callback); }

void AppWindow::requestRepaint() {
  if (!m_repaintCallback || m_repaintPending) return;
  m_repaintPending = true;
  m_loop.post(nuski::WeakRef(*this), [](AppWindow &app) {
    app.m_repaintPending = false;
    if (app.m_repaintCallback) app.m_repaintCallback();
  });
}

void AppWindow::showToast(const std::string &title, const std::string &body,
                          ToastSeverity severity, int durationMs) {
  if (m_headlessScreenshotMode) return;
  m_toasts->show(title, body, durationMs, severity);
  requestRepaint();
}

void AppWindow::setStatusMessage(const std::string &message, int durationMs) {
  if (m_headlessScreenshotMode) return;
  if (m_statusTimer) m_loop.cancelTimer(std::exchange(m_statusTimer, 0));
  m_statusBar->setSegment("message", message);
  if (durationMs > 0 && !message.empty()) {
    m_statusTimer = m_loop.addTimer(durationMs, false, guarded(*this, [](AppWindow &app) {
      app.m_statusTimer = 0;
      app.setStatusMessage("", 0);
    }));
  }
  requestRepaint();
}

void AppWindow::updateConnectionStatus(const std::string &label, Tone tone, const std::string &tooltip) {
  m_state.connectionLabel = label;
  m_state.connectionTooltip = tooltip;
  m_connectionStatus->setText(label);
  m_connectionStatus->setTone(tone);
  m_connectionStatus->tooltip = tooltip;
  m_state.connectionChanged.emit();
  requestRepaint();
}

void AppWindow::bindAgentSignals() {
  const auto weak = nuski::WeakRef(*this);
  auto observe = [this, weak](auto &signal, auto fn) {
    m_connections.push_back(signal.connect(weak, [fn](AppWindow &app, const auto &...args) {
      fn(app, args...);
      app.requestRepaint();
    }));
  };
  observe(m_state.profilesChanged, [](AppWindow &app) { app.m_captureView->refreshProfiles(); });
  observe(m_state.dashboardChanged, [](AppWindow &app) { app.m_dashboardView->refreshFromState(); });
  observe(m_state.targetSetsChanged, [](AppWindow &app) {
    app.m_targetsView->refreshTargetSets();
    app.m_captureView->refreshTargetSets();
  });
  observe(m_state.jobsChanged, [](AppWindow &app) {
    app.m_historyView->refreshJobs();
    app.m_captureView->refreshJobs();
  });
  observe(m_state.captureEventUpdated, [](AppWindow &app, const std::string &id) {
    app.m_captureView->applyCaptureEventUi(id);
  });
  observe(m_state.comparisonsChanged, [](AppWindow &app) { app.m_reviewView->refreshComparisons(); });
  observe(m_state.baselinesChanged, [](AppWindow &app) { app.m_reviewView->refreshBaselines(); });
  observe(m_state.schedulesChanged, [](AppWindow &app) { app.m_schedulesView->refreshSchedules(); });
  observe(m_state.settingsChanged, [](AppWindow &app) {
    app.m_settingsView->refreshSettings();
    app.m_captureView->refreshBrowserStates();
  });
  observe(m_state.browsersChanged, [](AppWindow &app, const std::string &engine) {
    app.m_settingsView->updateBrowserCard(engine);
    app.m_captureView->refreshBrowserStates();
  });

  observe(m_agent.connected, [](AppWindow &app) {
    app.m_state.connected = true;
    app.m_state.versionMismatch = false;
    app.updateConnectionStatus("Connected", Tone::Accent);
    app.m_agent.call("agent.ping", {}, guarded(app, [](AppWindow &window, const JsonObj &result) {
      auto version = jsonStr(result, "version");
      if (!version.empty() && version != CYBERSNAPPER_VERSION) {
        window.m_state.versionMismatch = true;
        window.updateConnectionStatus("Version mismatch", Tone::Warning,
            "CyberSnapper " CYBERSNAPPER_VERSION " is connected to agent " + version +
            ". Restart the agent when its work is finished.");
      }
    }));
    app.refreshAll();
    app.showFirstRunIfNeeded();
  });
  observe(m_agent.disconnected, [](AppWindow &app) {
    auto &state = app.m_state;
    state.connected = false;
    state.browserVerificationRequested.clear();
    // Observers can change browserStates synchronously during notification.
    std::vector<std::string> activeEngines;
    for (const auto &[engine, browser] : state.browserStates) {
      if (isActiveBrowserState(jsonStr(browser, "state"))) activeEngines.push_back(engine);
    }
    for (const auto &engine : activeEngines)
      state.applyBrowserState(engine, {{"state", "interrupted"}, {"message", "Agent disconnected"}});
    if (auto *modal = app.m_root->top(); modal && modal->semanticId == "browserClose")
      app.m_root->close(app.m_context);
    app.updateConnectionStatus("Disconnected", Tone::Warning);
    if (std::exchange(app.m_closeAfterBrowserCancel, false) && app.m_quitCallback) {
      app.m_quitCallback();
      return;
    }
    app.scheduleReconnect(1000);
  });
  observe(m_agent.connectionError, [](AppWindow &app, const std::string &message) {
    if (app.m_agent.isConnected()) {
      app.setStatusMessage(message);
      return;
    }
    app.m_state.connected = false;
    app.updateConnectionStatus("Reconnecting…", Tone::Warning, message);
    app.scheduleReconnect(1500);
  });
  observe(m_agent.eventReceived, [](AppWindow &app, const std::string &name, const JsonObj &data) {
    auto &state = app.m_state;
    const auto project = jsonStr(data, "projectId");
    if (name == "project.changed") {
      app.refreshProjects();
    } else if (!project.empty() && project != state.projectId) {
      return;
    } else if (name == "job.event") {
      if (!state.applyCaptureEvent(data)) return;
      const auto type = jsonStr(data, "type");
      if (type == "job_queued" || type == "job_started" || type == "job_cancelling" ||
          type == "comparison_completed" || (type.starts_with("job_") && isTerminalJobStatus(type.substr(4))))
        app.scheduleRefresh();
    } else if (name == "browser.install.progress" || name == "browser.install.finished") {
      const auto engine = jsonStr(data, "engine");
      state.applyBrowserState(engine, data);
      if (name == "browser.install.finished") {
        if (app.m_closeAfterBrowserCancel && !state.browserOperationsPending()) {
          app.m_closeAfterBrowserCancel = false;
          app.m_browserCloseApproved = true;
          if (app.m_quitCallback) app.m_quitCallback();
          return;
        }
        app.showToast(humanizeToken(engine), jsonStr(data, "message"),
                      state.installedBrowsers.contains(engine) ? ToastSeverity::Success : ToastSeverity::Warning);
      }
    } else if (name == "api.error" || name == "subscriptions.warning") {
      app.showToast(name == "api.error" ? "Local API" : "Content blocking",
                    jsonStr(data, "message"), ToastSeverity::Warning);
    } else if (name == "subscriptions.changed" || name == "project.contentRulesets.changed") {
      app.setStatusMessage("Content blocking rules updated");
    } else if (name == "project.settings.changed") {
      app.refreshSettings();
    } else if (name == "targetSet.changed") {
      app.refreshTargetSets();
      app.scheduleRefresh();
    } else if (name == "queue.changed" || name == "schedule.changed" || name == "schedule.event" ||
               name == "comparison.review.changed" || name == "baseline.changed") {
      app.scheduleRefresh();
    }
  });
}

void AppWindow::connectToAgent() {
  if (m_agent.isConnected()) return;
  updateConnectionStatus("Connecting…", Tone::Muted);
  m_agent.connectToAgent();
}

void AppWindow::scheduleReconnect(int delayMs) {
  if (m_reconnectPending) return;
  m_reconnectPending = true;
  m_loop.addTimer(delayMs, false, guarded(*this, [](AppWindow &app) {
    app.m_reconnectPending = false;
    app.connectToAgent();
  }));
}

void AppWindow::scheduleRefresh() {
  if (m_refreshPending) return;
  m_refreshPending = true;
  m_loop.addTimer(150, false, guarded(*this, [](AppWindow &app) {
    app.m_refreshPending = false;
    if (!app.m_state.connected) return;
    // Browser discovery launches a separate process. Keep it out of queue refreshes.
    app.refreshJobs();
    app.refreshDashboard();
    app.refreshComparisons();
    app.refreshBaselines();
    app.refreshSchedules();
  }));
}

void AppWindow::refreshAll() {
  if (!m_agent.isConnected()) return connectToAgent();
  refreshProjects();
}

void AppWindow::refreshProjects() {
  m_agent.call("project.list", {}, guarded(*this, [](AppWindow &app, const JsonObj &result) {
    auto &state = app.m_state;
    state.projects = jsonArr(result, "projects");
    auto active = jsonStr(result, "activeProjectId");
    std::vector<SelectBox::Option> options;
    for (const auto &entry : state.projects) {
      const auto project = jsonValObj(entry);
      auto id = jsonStr(project, "id");
      if (active.empty() && jsonBool(project, "active")) active = id;
      options.push_back({jsonStr(project, "name", id), id, std::nullopt});
    }
    app.m_projectCombo->setOptions(std::move(options));
    if (!app.m_projectCombo->selectData(active)) active = app.m_projectCombo->currentData();
    app.m_projectCombo->states.enabled = app.m_projectCombo->count() > 0;
    const bool switched = state.projectId != active;
    if (switched) {
      state.projectId = active;
      state.loadedProfileId.clear();
      state.profileDirty = false;
      state.profiles.clear();
      state.jobs.clear();
      state.targetSets.clear();
      state.comparisons.clear();
      state.baselines.clear();
      state.schedules.clear();
      state.dashboard.clear();
      state.captureEvents.clear();
      state.latestCaptureJobId.clear();
      app.m_captureView->resetForProjectChange();
    }
    state.allowLocalhost = jsonBool(state.findProject(active), "allowLocalhost");
    state.projectsChanged.emit();
    if (switched && active.empty()) {
      // No project-scoped replies will arrive to clear the previous views.
      state.profilesChanged.emit();
      state.targetSetsChanged.emit();
      state.dashboardChanged.emit();
      state.jobsChanged.emit();
      state.comparisonsChanged.emit();
      state.baselinesChanged.emit();
      state.schedulesChanged.emit();
      state.settingsChanged.emit();
    }
    app.refreshProfiles();
    app.refreshTargetSets();
    app.refreshDashboard();
    app.refreshJobs();
    app.refreshComparisons();
    app.refreshBaselines();
    app.refreshSchedules();
    app.refreshSettings();
    app.requestRepaint();
  }));
}

void AppWindow::refreshProfiles() {
  loadList(*this, "profile.list", "profiles", &AppState::profiles, &AppState::profilesChanged);
}
void AppWindow::refreshTargetSets() {
  loadList(*this, "targetSet.list", "targetSets", &AppState::targetSets, &AppState::targetSetsChanged);
}
void AppWindow::refreshComparisons() {
  loadList(*this, "comparison.list", "comparisons", &AppState::comparisons, &AppState::comparisonsChanged);
}
void AppWindow::refreshBaselines() {
  loadList(*this, "baseline.list", "baselines", &AppState::baselines, &AppState::baselinesChanged);
}
void AppWindow::refreshSchedules() {
  loadList(*this, "schedule.list", "schedules", &AppState::schedules, &AppState::schedulesChanged);
}
void AppWindow::refreshDashboard() {
  queryProject(*this, "dashboard.get", [](AppWindow &app, const JsonObj &result) {
    app.m_state.dashboard = jsonObj(result, "dashboard");
    app.m_state.dashboardChanged.emit();
  });
}

void AppWindow::refreshJobs() {
  queryProject(*this, "job.list", [](AppWindow &app, const JsonObj &result) {
    auto &state = app.m_state;
    state.jobs = jsonArr(result, "jobs");
    state.jobsChanged.emit();
    for (const auto &entry : state.jobs) {
      const auto &job = jsonValObj(entry);
      auto id = jsonStr(job, "id");
      if (id.empty()) continue;
      auto it = state.captureEvents.find(id);
      if (isTerminalJobStatus(jsonStr(job, "status")) &&
          (it == state.captureEvents.end() || isTerminalJobStatus(jsonStr(it->second, "status")))) continue;
      auto sequence = it == state.captureEvents.end() ? 0 : jsonInt64(it->second, "sequence");
      queryProject(app, "job.events", [](AppWindow &window, const JsonObj &replay) {
        for (const auto &event : jsonArr(replay, "events"))
          window.m_state.applyCaptureEvent(jsonValObj(event));
      }, {{"jobId", id}, {"afterSequence", sequence}});
    }
  });
}

void AppWindow::refreshSettings() {
  m_agent.call("settings.get", {}, guarded(*this, [](AppWindow &app, const JsonObj &result) {
    app.m_state.workerEntry = jsonStr(result, "workerEntry");
    app.m_state.maximumActiveJobs = jsonInt(result, "maximumActiveJobs", 1);
    app.m_state.settingsChanged.emit();
  }));
  queryProject(*this, "project.settings.get", [](AppWindow &app, const JsonObj &result) {
    app.m_state.allowLocalhost = jsonBool(result, "allowLocalhost");
    app.m_state.settingsChanged.emit();
  });
  m_agent.call("api.status", {}, guarded(*this, [](AppWindow &app, const JsonObj &result) {
    app.m_state.apiEnabled = jsonBool(result, "enabled");
    app.m_state.apiPort = jsonInt(result, "port");
    app.m_state.settingsChanged.emit();
  }));
  m_agent.call("autostart.get", {}, guarded(*this, [](AppWindow &app, const JsonObj &result) {
    app.m_state.launchAtLogin = jsonBool(result, "enabled");
    app.m_state.settingsChanged.emit();
  }));
  m_agent.call("browser.status", {}, guarded(*this, [](AppWindow &app, const JsonObj &result) {
    auto &state = app.m_state;
    auto browsers = jsonObj(result, "browsers");
    for (const auto &item : jsonArr(result, "installations")) {
      auto operation = jsonValObj(item);
      browsers[jsonStr(operation, "engine")] = operation;
    }
    for (const auto &[engine, item] : browsers) {
      const auto browser = jsonValObj(item);
      state.applyBrowserState(engine, browser);
      if (jsonBool(browser, "downloaded", jsonBool(browser, "installed")) &&
          jsonStr(browser, "state", "downloaded") == "downloaded" &&
          !state.installedBrowsers.contains(engine) &&
          !state.browserVerificationRequested.contains(engine))
        app.requestBrowserVerification(engine);
    }
  }));
}

void AppWindow::requestBrowserInstall(const std::string &engine, bool force) {
  requestBrowserOperation(*this, engine, false, force);
}
void AppWindow::requestBrowserVerification(const std::string &engine) {
  m_state.browserVerificationRequested.insert(engine);
  requestBrowserOperation(*this, engine, true, false);
}

void AppWindow::openNewProjectFlow() {
  if (m_headlessScreenshotMode) return;
  nuski::window::FileDialogOptions options;
  options.title = "Choose a folder for the new project";
  auto root = nuski::window::selectFolderDialog(m_context.window, options);
  if (!root || root->empty()) return;
  std::filesystem::path path(std::u8string(root->begin(), root->end()));
  if (!path.has_filename() && path.has_relative_path()) path = path.parent_path();
  const auto name = Platform::toGenericUtf8(path.filename());
  showTextInput("New Project", "Project name", name,
      guarded(*this, [root = *root](AppWindow &app, const std::string &text) {
        if (Platform::trim(text).empty()) return app.showMessage("New Project", "Enter a project name.");
        app.m_agent.call("project.create", {{"root", root}, {"name", Platform::trim(text)}},
            guarded(app, [](AppWindow &window, const JsonObj &) { window.refreshAll(); }),
            guarded(app, [](AppWindow &window, const std::string &error) {
              window.showMessage("Could not create project", error);
            }));
      }));
}

void AppWindow::openExistingProjectFlow() {
  if (m_headlessScreenshotMode) return;
  nuski::window::FileDialogOptions options;
  options.title = "Open Project Folder";
  auto root = nuski::window::selectFolderDialog(m_context.window, options);
  if (!root || root->empty()) return;
  m_agent.call("project.open", {{"root", *root}},
      guarded(*this, [](AppWindow &app, const JsonObj &) { app.refreshAll(); }),
      guarded(*this, [](AppWindow &app, const std::string &error) {
        app.showMessage("Could not open project", error);
      }));
}

void AppWindow::switchProjectTo(const std::string &id) {
  if (id.empty() || id == m_state.projectId) return;
  m_agent.call("project.setActive", {{"projectId", id}},
      guarded(*this, [](AppWindow &app, const JsonObj &) { app.refreshAll(); }),
      guarded(*this, [](AppWindow &app, const std::string &error) {
        app.m_projectCombo->selectData(app.m_state.projectId);
        app.showMessage("Could not switch project", error);
      }));
}

void AppWindow::showFirstRunIfNeeded() {
  if (m_headlessScreenshotMode || m_firstRunScheduled ||
      m_state.settings.getBool("onboarding/completed")) return;
  m_firstRunScheduled = true;
  m_loop.post(nuski::WeakRef(*this), [](AppWindow &app) {
    app.m_root->push(createFirstRunDialog(app), app.m_context);
    app.requestRepaint();
  });
}

void AppWindow::showAbout() {
  m_root->push(createAboutDialog(*this), m_context);
  requestRepaint();
}
void AppWindow::openToolbarCustomizer() {
  m_root->push(createToolbarCustomizerDialog(*this), m_context);
  requestRepaint();
}
void AppWindow::openProfileManager(const JsonObj &draft, std::string initialTab, bool tight) {
  auto dialog = createProfileManagerDialog(*this, draft, std::move(initialTab), tight,
      guarded(*this, [](AppWindow &app) {
        app.m_state.profileDirty = false;
        app.refreshProfiles();
      }));
  m_root->push(std::move(dialog), m_context);
  requestRepaint();
}
void AppWindow::openContentBlockingDialog(const JsonObj &draft, std::function<void(const JsonObj &)> fn) {
  auto dialog = std::make_unique<ContentBlockingDialog>(draft, m_agent.makeInvoker());
  if (fn) dialog->keep(dialog->settingsAccepted.connect(std::move(fn)));
  m_root->push(std::move(dialog), m_context);
  requestRepaint();
}
void AppWindow::openScheduleEditor(const JsonObj &existing) {
  auto dialog = createScheduleEditorDialog(*this, existing,
      guarded(*this, [](AppWindow &app) {
        app.refreshSchedules();
        app.refreshDashboard();
        app.promptForAutostart();
      }));
  m_root->push(std::move(dialog), m_context);
  requestRepaint();
}

void AppWindow::showConfirm(const std::string &title, const std::string &message,
                            const std::string &confirmLabel, std::function<void()> fn, bool danger) {
  auto dialog = std::make_unique<ConfirmDialog>(title, message, confirmLabel);
  dialog->preferred.width = 460;
  for (const auto &child : dialog->body.children())
    if (auto *label = dynamic_cast<Label *>(child.get())) label->wordWrap = true;
  if (danger) {
    for (const auto &child : dialog->buttonBar.children())
      if (auto *button = dynamic_cast<Button *>(child.get()); button && button->accessibleName == confirmLabel)
        button->variant = ButtonVariant::Danger;
  }
  dialog->keep(dialog->finished.connect(nuski::WeakRef(*this),
      [fn = std::move(fn)](AppWindow &, bool ok) { if (ok && fn) fn(); }));
  m_root->push(std::move(dialog), m_context);
  requestRepaint();
}
void AppWindow::showMessage(const std::string &title, const std::string &message) {
  m_root->push(createMessageDialog(title, message), m_context);
  requestRepaint();
}
void AppWindow::showTextInput(const std::string &title, const std::string &prompt,
                              const std::string &initial, std::function<void(const std::string &)> fn,
                              bool multiline) {
  m_root->push(createTextInputDialog(title, prompt, initial, multiline, std::move(fn)), m_context);
  requestRepaint();
}

void AppWindow::promptForAutostart() {
  if (m_headlessScreenshotMode || m_state.launchAtLogin) return;
  showConfirm("Run schedules at login", "Start the CyberSnapper agent when you sign in so scheduled captures can run while this window is closed?",
              "Enable", guarded(*this, [](AppWindow &app) {
    app.m_agent.call("autostart.set", {{"enabled", true}},
        guarded(app, [](AppWindow &window, const JsonObj &result) {
          window.m_state.launchAtLogin = jsonBool(result, "enabled");
          window.m_state.settingsChanged.emit();
        }));
  }));
}

bool AppWindow::handleCloseRequest() {
  if (!m_agent.isConnected() || !m_state.connected) return true;
  if (m_browserCloseApproved || !m_state.browserOperationsPending()) return true;
  if (m_closeAfterBrowserCancel || (m_root->top() && m_root->top()->semanticId == "browserClose"))
    return false;
  showConfirm("Browser operations in progress",
      "Cancel all browser installations and verification tasks and quit CyberSnapper?",
      "Cancel Tasks and Quit", guarded(*this, [](AppWindow &app) {
        app.m_closeAfterBrowserCancel = true;
        app.m_agent.call("browser.install.cancelAll", {},
            guarded(app, [](AppWindow &window, const JsonObj &result) {
              if (window.m_browserCloseApproved || (jsonBool(result, "cancelling") &&
                  window.m_state.browserOperationsPending())) return;
              window.m_closeAfterBrowserCancel = false;
              window.m_browserCloseApproved = true;
              if (window.m_quitCallback) window.m_quitCallback();
            }),
            guarded(app, [](AppWindow &window, const std::string &error) {
              // A transport failure resolves pending requests before emitting disconnected.
              if (!window.m_agent.isConnected()) return;
              window.m_closeAfterBrowserCancel = false;
              window.showMessage("Could not cancel browser operations", error);
            }));
      }), true);
  m_root->top()->semanticId = "browserClose";
  return false;
}

void AppWindow::saveUiState(unsigned width, unsigned height) const {
  if (m_headlessScreenshotMode) return;
  // The const save interface shares the live preferences store with the dialogs.
  auto &settings = const_cast<AppSettings &>(m_state.settings);
  if (width && height) {
    settings.setInt("window/width", static_cast<int>(std::max(kMinWidth, width)));
    settings.setInt("window/height", static_cast<int>(std::max(kMinHeight, height)));
  }
  m_captureView->saveLayoutState(settings);
  m_reviewView->saveLayoutState(settings);
  m_historyView->saveLayoutState(settings);
  settings.sync();
}

std::pair<unsigned, unsigned> AppWindow::savedWindowSize() const {
  const auto &settings = m_state.settings;
  return {std::max<int>(kMinWidth, settings.getInt("window/width", kDefaultWidth)),
          std::max<int>(kMinHeight, settings.getInt("window/height", kDefaultHeight))};
}

void AppWindow::restoreUiState() {
  m_captureView->restoreLayoutState(m_state.settings);
  m_reviewView->restoreLayoutState(m_state.settings);
  m_historyView->restoreLayoutState(m_state.settings);
  requestRepaint();
}

void AppWindow::resetSavedLayout() {
  m_state.settings.removeGroup("window");
  m_state.settings.removeGroup("layout");
  m_captureView->resetLayoutState();
  m_reviewView->resetLayoutState();
  m_historyView->resetLayoutState();
  if (!m_headlessScreenshotMode) m_state.settings.sync();
  requestRepaint();
}

bool AppWindow::prepareScreenshotScene(std::string_view requested) {
  if (!m_root->top()) m_screenshotModalOpened = false;
  auto scene = Platform::toLowerAscii(Platform::trim(requested));
  if (scene.empty()) scene = "capture";
  if (scene == "compare") scene = "review";
  const bool modal = scene == "presentation" || scene == "pagepreparation" || scene == "contentblocking";
  const auto page = std::ranges::find(kPages, modal ? "capture" : scene);
  if (page == kPages.end()) return false;
  const int tab = static_cast<int>(page - kPages.begin());
  if (tab != currentTab()) setCurrentTab(tab);
  if (!m_state.connected || m_agent.inFlightCount() || m_refreshPending) return false;
  switch (tab) {
    case kTabCapture:
      if (!m_captureView->hasProfilesAndViewports()) return false;
      m_captureView->seedUrlsIfEmpty("https://cyberbrand.net/\nhttps://cyberbrand.net/pricing");
      if (!m_captureView->isReadyForScreenshot()) return false;
      if (modal && !m_screenshotModalOpened) {
        m_screenshotModalOpened = true;
        if (scene == "contentblocking") {
          openContentBlockingDialog(m_captureView->currentContentBlockingDraft(),
              guarded(*this, [](AppWindow &app, const JsonObj &draft) {
                app.m_captureView->setContentBlockingDraft(draft);
              }));
        } else {
          openProfileManager(m_captureView->currentProfileDraft(),
                             scene == "presentation" ? "Presentation" : "Page Preparation",
                             scene == "presentation");
        }
      }
      return (!modal || m_root->top()) && !m_agent.inFlightCount();
    case kTabReview: return m_reviewView->prepareScreenshotScene();
    case kTabHistory: return m_historyView->prepareScreenshotScene();
    case kTabSchedules: return m_schedulesView->prepareScreenshotScene();
    case kTabDashboard: return !m_state.dashboard.empty();
    case kTabTargets: return !m_state.targetSets.empty();
    case kTabSettings: return !m_state.browserOperationsPending();
    case kTabHelp: return true;
    default: return false;
  }
}

} // namespace CyberSnapper::Gui
