#include "gui/views/Views.h"

#include "core/PlatformUtil.h"

#include <nuski/ui/overlays.h>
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

std::string displayEngine(const std::string &engine) {
  if (engine == "webkit") return "WebKit";
  if (engine.empty()) return "Browser";
  std::string out = engine;
  out[0] = static_cast<char>(out[0] >= 'a' && out[0] <= 'z' ? out[0] - 'a' + 'A' : out[0]);
  return out;
}

bool browserActiveState(const std::string &state) {
  return state == "queued" || state == "preparing" || state == "installing" || state == "downloading" ||
         state == "extracting" || state == "verifying" || state == "cancelling";
}

std::vector<std::string> browserLogLines(const JsonObj &state) {
  std::vector<std::string> lines;
  for (const Json &value : jsonArr(state, "logs")) {
    const std::string line = jsonValStr(value);
    if (!line.empty() && !Platform::startsWith(line, "{")) lines.push_back(line);
  }
  return lines;
}

struct BrowserCardWidgets {
  CardBox *card = nullptr;
  StyledLabel *status = nullptr;
  StyledLabel *message = nullptr;
  nuski::ui::ProgressBar *progress = nullptr;
  nuski::ui::Button *install = nullptr;
  nuski::ui::Button *verify = nullptr;
  nuski::ui::Button *cancel = nullptr;
  nuski::ui::Button *details = nullptr;
  nuski::ui::TextEdit *log = nullptr;
  nuski::ui::Button *copy = nullptr;
  bool detailsOpen = false;
};

} // namespace

struct SettingsView::Impl {
  explicit Impl(AppHost &host) : host(&host) {}

  AppHost *host;
  SettingsView *view = nullptr;
  nuski::ui::CheckBox *allowLocalhost = nullptr;
  nuski::ui::CheckBox *launchAtLogin = nullptr;
  nuski::ui::CheckBox *apiEnabled = nullptr;
  StyledLabel *apiStatus = nullptr;
  nuski::ui::Button *regenerate = nullptr;
  StyledLabel *workerStatus = nullptr;
  nuski::ui::SpinBox *maximumJobs = nullptr;
  std::vector<BrowserCardWidgets> cards;
  bool filling = false;

  BrowserCardWidgets *card(const std::string &engine) {
    for (BrowserCardWidgets &entry : cards) {
      if (entry.card && entry.card->value == engine) return &entry;
    }
    return nullptr;
  }

  void showBrowserStatusError(const std::string &message) {
    const std::string detail = message.empty() ? "The agent did not return browser engine status." : message;
    for (BrowserCardWidgets &widgets : cards) {
      if (!widgets.card) continue;
      widgets.status->setText("Status unavailable");
      widgets.status->setTone(StyledLabel::Tone::Warning);
      widgets.message->setText("Could not check " + displayEngine(widgets.card->value) + ": " + detail);
      widgets.message->visible = true;
      widgets.progress->visible = false;
      widgets.install->states.enabled = true;
      widgets.verify->states.enabled = false;
      widgets.cancel->visible = false;
    }
    host->requestRepaint();
  }

  void saveLocalhost(bool enabled) {
    host->agent().call("project.settings.set",
        {{"projectId", host->state().projectId}, {"allowLocalhost", enabled}},
        [weak = nuski::WeakRef<SettingsView>(*view)](const JsonObj &) {
          weak.invoke([](SettingsView &self) { self.m_impl->host->setStatusMessage("Project network policy saved", 3000); });
        },
        [weak = nuski::WeakRef<SettingsView>(*view)](const std::string &message) {
          weak.invoke([&](SettingsView &self) {
            self.m_impl->host->showToast("Could not save network policy", message, nuski::ui::ToastSeverity::Error);
            self.refreshSettings();
          });
        });
  }
};

SettingsView::SettingsView(AppHost &host)
    : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f),
      m_impl(std::make_unique<Impl>(host)) {
  m_impl->view = this;
  semanticId = "settingsPage";
  accessibleName = "Settings";
  padding = 0.f;

  auto &scroll = emplace<nuski::ui::ScrollArea>();
  scroll.semanticId = "settings/scroll";
  scroll.flexGrow = 1.f;
  auto &content = scroll.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Column, 10.f, 10.f);
  content.semanticId = "settings/content";
  content.flexGrow = 1.f;

  auto &network = content.emplace<CardBox>("Project network access");
  network.semanticId = "settings/network";
  auto &networkHelp = network.body.emplace<HelperBanner>(
      "Public HTTP and HTTPS sites are allowed by default. Enable this only when the active project must capture a development server running on this computer.");
  networkHelp.flexShrink = 0.f;
  m_impl->allowLocalhost = &network.body.emplace<nuski::ui::CheckBox>("Allow this project to capture localhost");
  m_impl->allowLocalhost->semanticId = "settings/allowLocalhost";
  m_impl->allowLocalhost->tooltip = "Allows loopback addresses such as localhost and 127.0.0.1 for this project only. Private LAN addresses remain blocked.";
  m_impl->allowLocalhost->flexShrink = 0.f;

  auto &schedules = content.emplace<CardBox>("Background schedules");
  schedules.semanticId = "settings/schedules";
  auto &schedulesHelp = schedules.body.emplace<HelperBanner>("Scheduled captures only run while the background agent is running.");
  schedulesHelp.flexShrink = 0.f;
  m_impl->launchAtLogin = &schedules.body.emplace<nuski::ui::CheckBox>("Start the CyberSnapper agent when I sign in");
  m_impl->launchAtLogin->semanticId = "settings/launchAtLogin";
  m_impl->launchAtLogin->tooltip = "Keeps scheduled captures available after login even when the main window is closed.";
  m_impl->launchAtLogin->flexShrink = 0.f;

  auto &api = content.emplace<CardBox>("Local REST API");
  api.semanticId = "settings/api";
  auto &apiHelp = api.body.emplace<HelperBanner>(
      "Optional automation interface for tools on this computer. It binds only to 127.0.0.1 and requires a bearer token.");
  apiHelp.flexShrink = 0.f;
  m_impl->apiEnabled = &api.body.emplace<nuski::ui::CheckBox>("Enable localhost API");
  m_impl->apiEnabled->semanticId = "settings/apiEnabled";
  m_impl->apiEnabled->tooltip = "Allow automation tools on this computer to submit and inspect captures through an authenticated API. It never listens on the network.";
  m_impl->apiEnabled->flexShrink = 0.f;
  auto &apiRow = api.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
  apiRow.align = nuski::ui::Align::Center;
  apiRow.flexShrink = 0.f;
  auto &apiCaption = apiRow.emplace<nuski::ui::Label>("Status", 13.f, true);
  apiCaption.flexShrink = 0.f;
  m_impl->apiStatus = &apiRow.emplace<StyledLabel>("Checking…", 13.f, StyledLabel::Tone::Secondary);
  m_impl->apiStatus->semanticId = "settings/apiStatus";
  m_impl->apiStatus->flexGrow = 1.f;
  m_impl->regenerate = &apiRow.emplace<nuski::ui::Button>("Generate New Token…");
  m_impl->regenerate->semanticId = "settings/regenerateToken";
  m_impl->regenerate->tooltip = "Replace the current bearer token immediately. Existing integrations will stop authenticating.";
  m_impl->regenerate->flexShrink = 0.f;

  auto &runtime = content.emplace<CardBox>("Capture runtime");
  runtime.semanticId = "settings/runtime";
  auto &runtimeHelp = runtime.body.emplace<HelperBanner>(
      "CyberSnapper downloads one browser at a time and queues any others. Each engine is launched once after download so you know it can actually capture pages.");
  runtimeHelp.flexShrink = 0.f;
  auto &workerRow = runtime.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
  workerRow.align = nuski::ui::Align::Center;
  workerRow.flexShrink = 0.f;
  auto &workerCaption = workerRow.emplace<nuski::ui::Label>("Engine status", 13.f, true);
  workerCaption.preferred.width = 130.f;
  workerCaption.flexShrink = 0.f;
  m_impl->workerStatus = &workerRow.emplace<StyledLabel>("Checking…", 13.f, StyledLabel::Tone::Secondary);
  m_impl->workerStatus->semanticId = "settings/workerStatus";
  m_impl->workerStatus->flexGrow = 1.f;

  auto &browserColumn = runtime.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Column, 10.f);
  browserColumn.semanticId = "settings/browserEngines";
  browserColumn.flexShrink = 0.f;
  const char *engines[] = {"chromium", "firefox", "webkit"};
  const nuski::WeakRef<SettingsView> weak(*this);
  for (const char *engineText : engines) {
    const std::string engine(engineText);
    BrowserCardWidgets widgets;
    auto &card = browserColumn.emplace<CardBox>(displayEngine(engine));
    card.semanticId = "browserCard_" + engine;
    card.value = engine;
    card.flexShrink = 0.f;
    widgets.card = &card;
    auto &actions = card.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 7.f);
    actions.align = nuski::ui::Align::Center;
    actions.wrap = true;
    actions.flexShrink = 0.f;
    widgets.status = &actions.emplace<StyledLabel>("Checking…", 13.f, StyledLabel::Tone::Secondary);
    widgets.status->semanticId = "browserStatus_" + engine;
    widgets.status->flexGrow = 1.f;
    widgets.install = &actions.emplace<nuski::ui::Button>("Install");
    widgets.install->semanticId = "browserInstall_" + engine;
    widgets.verify = &actions.emplace<nuski::ui::Button>("Check Again");
    widgets.verify->semanticId = "browserVerify_" + engine;
    widgets.cancel = &actions.emplace<nuski::ui::Button>("Cancel");
    widgets.cancel->semanticId = "browserCancel_" + engine;
    widgets.details = &actions.emplace<nuski::ui::Button>("Details", nuski::ui::ButtonVariant::Ghost);
    widgets.details->semanticId = "browserDetails_" + engine;
    for (nuski::ui::Button *button : {widgets.install, widgets.verify, widgets.cancel, widgets.details}) button->flexShrink = 0.f;
    widgets.install->tooltip = "Download or repair CyberSnapper's managed " + displayEngine(engine) + " browser engine.";
    widgets.verify->tooltip = "Launch " + displayEngine(engine) + " briefly to confirm it works on this computer.";
    widgets.cancel->tooltip = "Cancel this download or remove it from the installation queue.";
    widgets.details->tooltip = "Show download output, missing system libraries, and recovery guidance.";

    widgets.progress = &card.body.emplace<nuski::ui::ProgressBar>();
    widgets.progress->semanticId = "browserProgress_" + engine;
    widgets.progress->visible = false;
    widgets.progress->flexShrink = 0.f;
    widgets.message = &card.body.emplace<StyledLabel>("", 13.f, StyledLabel::Tone::Secondary);
    widgets.message->semanticId = "browserMessage_" + engine;
    widgets.message->wordWrap = true;
    widgets.message->visible = false;
    widgets.message->flexShrink = 0.f;
    widgets.log = &card.body.emplace<nuski::ui::TextEdit>();
    widgets.log->semanticId = "browserLog_" + engine;
    widgets.log->readOnly = true;
    widgets.log->monospace = true;
    widgets.log->placeholder = "Installation and launch diagnostics will appear here.";
    widgets.log->preferred.height = 145.f;
    widgets.log->visible = false;
    widgets.log->flexShrink = 0.f;
    auto &copyRow = card.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 6.f);
    copyRow.justify = nuski::ui::Justify::End;
    copyRow.flexShrink = 0.f;
    widgets.copy = &copyRow.emplace<nuski::ui::Button>("Copy Details");
    widgets.copy->semanticId = "browserCopy_" + engine;
    widgets.copy->visible = false;
    widgets.copy->flexShrink = 0.f;

    widgets.install->keep(widgets.install->clicked.connect(weak, [engine](SettingsView &self) {
      const JsonObj state = self.m_impl->host->state().browserStates.count(engine)
                                ? self.m_impl->host->state().browserStates.at(engine)
                                : JsonObj{};
      self.m_impl->host->requestBrowserInstall(engine, jsonBool(state, "downloaded", jsonBool(state, "installed")));
    }));
    widgets.verify->keep(widgets.verify->clicked.connect(weak, [engine](SettingsView &self) {
      self.m_impl->host->requestBrowserVerification(engine);
    }));
    widgets.cancel->keep(widgets.cancel->clicked.connect(weak, [engine](SettingsView &self) {
      const auto it = self.m_impl->host->state().browserStates.find(engine);
      const std::string installId = it == self.m_impl->host->state().browserStates.end() ? std::string{} : jsonStr(it->second, "installId");
      if (!installId.empty()) self.m_impl->host->agent().call("browser.install.cancel", {{"installId", installId}});
    }));
    widgets.details->keep(widgets.details->clicked.connect(weak, [engine](SettingsView &self) {
      if (BrowserCardWidgets *cardWidgets = self.m_impl->card(engine)) {
        cardWidgets->detailsOpen = !cardWidgets->detailsOpen;
        cardWidgets->log->visible = cardWidgets->detailsOpen;
        cardWidgets->copy->visible = cardWidgets->detailsOpen;
        cardWidgets->details->states.checked = cardWidgets->detailsOpen;
        self.m_impl->host->requestRepaint();
      }
    }));
    widgets.copy->keep(widgets.copy->clicked.connect(weak, [engine](SettingsView &self) {
      if (BrowserCardWidgets *cardWidgets = self.m_impl->card(engine)) {
        self.m_impl->host->uiContext().copy(cardWidgets->log->text());
        self.m_impl->host->setStatusMessage("Browser details copied", 2500);
      }
    }));
    m_impl->cards.push_back(widgets);
  }

  auto &jobsRow = runtime.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
  jobsRow.align = nuski::ui::Align::Center;
  jobsRow.flexShrink = 0.f;
  auto &jobsCaption = jobsRow.emplace<nuski::ui::Label>("Simultaneous jobs", 13.f, true);
  jobsCaption.preferred.width = 130.f;
  jobsCaption.flexShrink = 0.f;
  m_impl->maximumJobs = &jobsRow.emplace<nuski::ui::SpinBox>(1.0, 2.0, 1.0, 1.0, 0);
  m_impl->maximumJobs->semanticId = "settings/maximumJobs";
  m_impl->maximumJobs->tooltip = "Separate capture jobs allowed to run simultaneously. Each profile's Parallel pages setting controls concurrency inside one job.";
  auto &saveRuntime = jobsRow.emplace<nuski::ui::Button>("Save Runtime Settings", nuski::ui::ButtonVariant::Primary);
  saveRuntime.semanticId = "settings/saveRuntime";
  saveRuntime.tooltip = "Apply the simultaneous-job limit to the background capture service.";
  saveRuntime.flexShrink = 0.f;

  auto &interfaceCard = content.emplace<CardBox>("Interface");
  interfaceCard.semanticId = "settings/interface";
  auto &interfaceHelp = interfaceCard.body.emplace<HelperBanner>(
      "Choose the order of actions in the adaptive top bar and which actions always stay in More. Items that do not fit also move into More automatically.");
  interfaceHelp.flexShrink = 0.f;
  auto &interfaceActions = interfaceCard.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
  interfaceActions.flexShrink = 0.f;
  auto &customize = interfaceActions.emplace<nuski::ui::Button>("Customize Toolbar…");
  customize.semanticId = "settings/customizeToolbar";
  auto &resetLayout = interfaceActions.emplace<nuski::ui::Button>("Reset Saved Layout");
  resetLayout.semanticId = "settings/resetLayout";
  customize.flexShrink = 0.f;
  resetLayout.flexShrink = 0.f;

  m_impl->allowLocalhost->keep(m_impl->allowLocalhost->toggled.connect(weak, [weak](SettingsView &self, bool allowed) {
    Impl &impl = *self.m_impl;
    if (impl.filling) return;
    if (!allowed) {
      impl.saveLocalhost(false);
      return;
    }
    impl.filling = true;
    impl.allowLocalhost->setChecked(false);
    impl.filling = false;
    auto dialog = std::make_unique<nuski::ui::ConfirmDialog>("Allow localhost capture",
        "This project will be allowed to load services on this computer through localhost. Private LAN addresses remain blocked. Continue?",
        "Allow localhost");
    auto *raw = dialog.get();
    raw->keep(raw->finished.connect(weak, [weak](SettingsView &view, bool accepted) {
      if (!accepted) return;
      view.m_impl->filling = true;
      view.m_impl->allowLocalhost->setChecked(true);
      view.m_impl->filling = false;
      view.m_impl->saveLocalhost(true);
    }));
    impl.host->overlayStack().push(std::move(dialog), impl.host->uiContext());
  }));
  m_impl->launchAtLogin->keep(m_impl->launchAtLogin->toggled.connect(weak, [weak](SettingsView &self, bool enabled) {
    if (self.m_impl->filling) return;
    self.m_impl->host->agent().call("autostart.set", {{"enabled", enabled}},
        [weak](const JsonObj &) { weak.invoke([](SettingsView &view) { view.m_impl->host->setStatusMessage("Login startup setting saved", 3000); }); },
        [weak](const std::string &message) {
          weak.invoke([&](SettingsView &view) {
            view.m_impl->host->showToast("Could not save login startup", message, nuski::ui::ToastSeverity::Error);
            view.refreshSettings();
          });
        });
  }));
  m_impl->apiEnabled->keep(m_impl->apiEnabled->toggled.connect(weak, [weak](SettingsView &self, bool enabled) {
    if (self.m_impl->filling) return;
    self.m_impl->host->agent().call("api.setEnabled", {{"enabled", enabled}},
        [weak](const JsonObj &result) {
          weak.invoke([&](SettingsView &view) {
            const std::string token = jsonStr(result, "token");
            if (!token.empty()) view.m_impl->host->showMessage("API token — copy it now", "This token is only shown once:\n\n" + token);
            view.refreshSettings();
          });
        },
        [weak](const std::string &message) {
          weak.invoke([&](SettingsView &view) {
            view.m_impl->host->showToast("Could not update API", message, nuski::ui::ToastSeverity::Error);
            view.refreshSettings();
          });
        });
  }));
  m_impl->regenerate->keep(m_impl->regenerate->clicked.connect(weak, [weak](SettingsView &self) {
    self.m_impl->host->showConfirm("Generate new token", "Existing API clients will stop authenticating. Continue?", "Generate New Token",
        [weak]() {
          weak.invoke([weak](SettingsView &view) {
            view.m_impl->host->agent().call("api.regenerateToken", {},
                [weak](const JsonObj &result) {
                  weak.invoke([&](SettingsView &inner) {
                    inner.m_impl->host->showMessage("API token — copy it now", "This token is only shown once:\n\n" + jsonStr(result, "token"));
                    inner.refreshSettings();
                  });
                },
                [weak](const std::string &message) {
                  weak.invoke([message](SettingsView &inner) {
                    inner.m_impl->host->showToast("Could not generate token", message, nuski::ui::ToastSeverity::Error);
                  });
                });
          });
        });
  }));
  saveRuntime.keep(saveRuntime.clicked.connect(weak, [weak](SettingsView &self) {
    self.m_impl->host->agent().call("settings.set", {{"maximumActiveJobs", static_cast<int>(self.m_impl->maximumJobs->value())}},
        [weak](const JsonObj &) { weak.invoke([](SettingsView &view) { view.m_impl->host->setStatusMessage("Runtime settings saved", 3000); }); },
        [weak](const std::string &message) {
          weak.invoke([message](SettingsView &view) {
            view.m_impl->host->showToast("Could not save runtime settings", message, nuski::ui::ToastSeverity::Error);
          });
        });
  }));
  customize.keep(customize.clicked.connect(weak, [weak](SettingsView &self) { self.m_impl->host->openToolbarCustomizer(); }));
  resetLayout.keep(resetLayout.clicked.connect(weak, [weak](SettingsView &self) {
    self.m_impl->host->resetSavedLayout();
    self.m_impl->host->setStatusMessage("Layout reset", 3000);
  }));

  refreshSettings();
}

SettingsView::~SettingsView() = default;

void SettingsView::refreshSettings() {
  const nuski::WeakRef<SettingsView> weak(*this);
  const auto projectId = m_impl->host->state().projectId;
  if (!projectId.empty()) {
    m_impl->host->agent().call("project.settings.get", {{"projectId", projectId}},
        [weak, projectId](const JsonObj &result) {
          weak.invoke([&](SettingsView &self) {
            if (self.m_impl->host->state().projectId != projectId) return;
            self.m_impl->filling = true;
            self.m_impl->allowLocalhost->setChecked(jsonBool(result, "allowLocalhost"));
            self.m_impl->filling = false;
            self.m_impl->host->requestRepaint();
          });
        });
  }
  m_impl->host->agent().call("settings.get", {},
      [weak](const JsonObj &result) {
        weak.invoke([&](SettingsView &self) {
          const std::string worker = jsonStr(result, "workerEntry");
          self.m_impl->workerStatus->setText(worker.empty() ? "Not ready — build the capture worker" : "Ready");
          self.m_impl->workerStatus->tooltip = worker.empty() ? "Run npm run build:worker from a source checkout." : "Worker: " + worker;
          self.m_impl->filling = true;
          self.m_impl->maximumJobs->setValue(jsonInt(result, "maximumActiveJobs", 1));
          self.m_impl->filling = false;
          self.m_impl->host->requestRepaint();
        });
      });
  m_impl->host->agent().call("api.status", {},
      [weak](const JsonObj &result) {
        weak.invoke([&](SettingsView &self) {
          const bool enabled = jsonBool(result, "enabled");
          self.m_impl->filling = true;
          self.m_impl->apiEnabled->setChecked(enabled);
          self.m_impl->filling = false;
          self.m_impl->apiStatus->setText(enabled ? "Listening on http://127.0.0.1:" + std::to_string(jsonInt(result, "port")) + "/api/v1" : "Disabled");
          self.m_impl->host->requestRepaint();
        });
      });
  m_impl->host->agent().call("autostart.get", {},
      [weak](const JsonObj &result) {
        weak.invoke([&](SettingsView &self) {
          self.m_impl->filling = true;
          self.m_impl->launchAtLogin->setChecked(jsonBool(result, "enabled"));
          self.m_impl->filling = false;
          self.m_impl->host->requestRepaint();
        });
      });
  m_impl->host->agent().call("browser.status", {},
      [weak](const JsonObj &result) {
        weak.invoke([&](SettingsView &self) {
          const JsonObj browsers = jsonObj(result, "browsers");
          for (const char *engineText : {"chromium", "firefox", "webkit"}) {
            const std::string engine(engineText);
            JsonObj state = jsonObj(browsers, engine);
            if (!jsonHas(state, "state")) state["state"] = jsonBool(state, "installed") ? "ready" : "not_downloaded";
            self.m_impl->host->state().applyBrowserState(engine, state);
            self.updateBrowserCard(engine);
          }
          for (const Json &value : jsonArr(result, "installations")) {
            const JsonObj state = jsonValObj(value);
            const std::string engine = jsonStr(state, "engine");
            if (!engine.empty()) {
              self.m_impl->host->state().applyBrowserState(engine, state);
              self.updateBrowserCard(engine);
            }
          }
          self.m_impl->host->requestRepaint();
        });
      },
      [weak](const std::string &message) {
        weak.invoke([&](SettingsView &self) { self.m_impl->showBrowserStatusError(message); });
      });
}

void SettingsView::updateBrowserCard(const std::string &engine) {
  BrowserCardWidgets *widgets = m_impl->card(engine);
  if (!widgets) return;
  const auto it = m_impl->host->state().browserStates.find(engine);
  const JsonObj state = it == m_impl->host->state().browserStates.end() ? JsonObj{} : it->second;
  const std::string stateName = jsonStr(state, "state", "not_downloaded");
  const bool downloaded = jsonBool(state, "downloaded", jsonBool(state, "installed"));
  const bool ready = jsonBool(state, "ready", stateName == "ready");
  const bool active = browserActiveState(stateName);

  std::string statusText;
  StyledLabel::Tone tone = StyledLabel::Tone::Secondary;
  if (ready) {
    statusText = "Installed · Ready";
    tone = StyledLabel::Tone::Accent;
  } else if (stateName == "not_downloaded") statusText = "Not installed";
  else if (stateName == "downloaded") statusText = "Downloaded · Checking required";
  else if (stateName == "queued") {
    const int position = jsonInt(state, "queuePosition");
    statusText = position > 0 ? "Queued · Position " + std::to_string(position) : "Queued";
  } else if (stateName == "verifying") statusText = "Checking browser…";
  else if (stateName == "cancelling") statusText = "Cancelling…";
  else if (active) statusText = "Installing…";
  else if (stateName == "downloaded_unavailable") statusText = "Downloaded · Cannot launch";
  else if (stateName == "failed") statusText = "Installation failed";
  else if (stateName == "cancelled") statusText = "Cancelled";
  else statusText = stateName;
  if (active) tone = StyledLabel::Tone::Accent;
  if (stateName == "failed" || stateName == "downloaded_unavailable") tone = StyledLabel::Tone::Danger;
  widgets->status->setText(statusText);
  widgets->status->setTone(tone);

  const std::string display = displayEngine(engine);
  std::string message = jsonStr(state, "message");
  if (Platform::startsWith(message, "{")) message.clear();
  if (ready) message = display + " is installed and ready.";
  else if (stateName == "failed" && message.empty()) message = display + " could not be installed. Open Details for diagnostic output.";
  else if (stateName == "cancelled" && message.empty()) message = display + " installation was cancelled.";
  const JsonObj diagnostics = jsonObj(state, "diagnostics");
  std::vector<std::string> missingLibraries;
  for (const Json &value : jsonArr(diagnostics, "missingLibraries")) {
    const std::string library = jsonValStr(value);
    if (!library.empty()) missingLibraries.push_back(library);
  }
  if (stateName == "downloaded_unavailable") {
    if (!missingLibraries.empty()) message += " Missing system libraries: " + Platform::join(missingLibraries, ", ") + ".";
    if (!jsonStr(diagnostics, "dependencyCommand").empty()) message += " Open Details for a dependency command you can review and run yourself.";
    else if (!jsonStr(diagnostics, "distribution").empty()) message += " Use your distribution’s package manager to provide the listed libraries.";
  }
  if (active && jsonDouble(state, "elapsedMs") >= 1000.0) {
    const int seconds = static_cast<int>(std::lround(jsonDouble(state, "elapsedMs") / 1000.0));
    char buffer[40]{};
    std::snprintf(buffer, sizeof(buffer), " · Elapsed %d:%02d", seconds / 60, seconds % 60);
    message += buffer;
  }
  widgets->message->setText(message);
  widgets->message->visible = !message.empty();

  widgets->progress->visible = active;
  if (active && jsonHas(state, "percent")) {
    widgets->progress->setIndeterminate(false);
    widgets->progress->setProgress(static_cast<float>(std::clamp(jsonInt(state, "percent"), 0, 100)) / 100.f);
    const std::string component = jsonStr(state, "component");
    widgets->progress->accessibleName = component.empty() ? std::to_string(jsonInt(state, "percent")) + "%" : component + " · " + std::to_string(jsonInt(state, "percent")) + "%";
  } else if (active) {
    widgets->progress->setIndeterminate(true);
  }

  std::vector<std::string> details;
  if (!jsonStr(state, "executablePath").empty()) details.push_back("Executable: " + jsonStr(state, "executablePath"));
  if (!jsonStr(diagnostics, "distribution").empty()) details.push_back("System: " + jsonStr(diagnostics, "distribution"));
  if (!missingLibraries.empty()) details.push_back("Missing libraries: " + Platform::join(missingLibraries, " "));
  if (!jsonStr(diagnostics, "dependencyCommand").empty()) details.push_back("Dependency command (review before running):\n" + jsonStr(diagnostics, "dependencyCommand"));
  if (!jsonStr(diagnostics, "message").empty()) details.push_back("Launch diagnostics:\n" + jsonStr(diagnostics, "message"));
  const std::vector<std::string> logs = browserLogLines(state);
  if (!logs.empty()) details.push_back("Installer output:\n" + Platform::join(logs, "\n"));
  widgets->log->setText(Platform::join(details, "\n\n"));
  widgets->details->states.enabled = !details.empty();

  widgets->install->states.enabled = !active;
  widgets->install->accessibleName = downloaded ? (ready ? "Repair" : "Reinstall") : "Install";
  widgets->verify->states.enabled = downloaded && !active;
  widgets->cancel->visible = active;
  widgets->cancel->states.enabled = stateName != "cancelling";
  m_impl->host->requestRepaint();
}

} // namespace CyberSnapper::Gui
