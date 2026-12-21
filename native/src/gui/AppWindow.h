#pragma once

#include "gui/AgentClient.h"
#include "gui/AppState.h"
#include "gui/Theme.h"
#include "gui/dialogs/Dialogs.h"
#include "gui/views/Views.h"

#include <nuski/core/event_loop.h>
#include <nuski/ui/app_chrome.h>
#include <nuski/ui/desktop_controls.h>
#include <nuski/ui/layout.h>
#include <nuski/ui/ui_context.h>
#include <nuski/window/input.h>

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace CyberSnapper::Gui {

// Top-level CyberSnapper desktop UI shell: root OverlayStack, MenuBar,
// customizable navigation bar with Project switcher & More menu, 8-tab StackBox
// (default index 1 = Capture), StatusBar, ToastHost, and modal coordinator.
class AppWindow final : public AppHost, public nuski::WeakAnchor {
public:
  static constexpr int kTabDashboard = 0;
  static constexpr int kTabCapture = 1;
  static constexpr int kTabReview = 2;
  static constexpr int kTabHistory = 3;
  static constexpr int kTabTargets = 4;
  static constexpr int kTabSchedules = 5;
  static constexpr int kTabSettings = 6;
  static constexpr int kTabHelp = 7;

  static constexpr unsigned kDefaultWidth = 1180;
  static constexpr unsigned kDefaultHeight = 780;
  static constexpr unsigned kMinWidth = 760;
  static constexpr unsigned kMinHeight = 600;

  AppWindow(nuski::EventLoop &loop, nuski::ui::UiContext &context,
            bool headlessScreenshotMode = false);
  ~AppWindow() override;

  AppWindow(const AppWindow &) = delete;
  AppWindow &operator=(const AppWindow &) = delete;

  nuski::ui::OverlayStack &root() noexcept { return *m_root; }
  const nuski::ui::OverlayStack &root() const noexcept { return *m_root; }

  void connectToAgent();
  void setCurrentTab(int index);
  int currentTab() const noexcept;
  bool prepareScreenshotScene(std::string_view requestedScene);

  // Intercepts window close requests. Returns true if the window may close now,
  // or false if a browser download confirmation modal was opened.
  bool handleCloseRequest();

  // Forwards top-level key events (e.g., Review A/I/U shortcuts) before/after UI dispatch.
  bool handleGlobalKey(const nuski::window::KeyEvent &e);

  void setRepaintCallback(std::function<void()> callback);
  void setQuitCallback(std::function<void()> callback);

  void saveUiState(unsigned windowWidth = 0, unsigned windowHeight = 0) const;
  void restoreUiState();
  std::pair<unsigned, unsigned> savedWindowSize() const;

  // AppHost interface
  nuski::EventLoop &loop() override { return m_loop; }
  nuski::ui::UiContext &uiContext() override { return m_context; }
  nuski::ui::OverlayStack &overlayStack() override { return *m_root; }
  AgentClient &agent() override { return m_agent; }
  AppState &state() override { return m_state; }
  bool headlessScreenshotMode() const noexcept override { return m_headlessScreenshotMode; }

  void requestRepaint() override;
  void showToast(const std::string &title, const std::string &body = {},
                 nuski::ui::ToastSeverity severity = nuski::ui::ToastSeverity::Info,
                 int durationMs = 3500) override;
  void setStatusMessage(const std::string &message, int durationMs = 4000) override;

  void navigateToTab(int tabIndex) override;
  void openReviewComparison(const std::string &comparisonId) override;
  void openTargetSet(const std::string &targetSetId) override;

  void refreshAll() override;
  void refreshProjects() override;
  void refreshProfiles() override;
  void refreshDashboard() override;
  void refreshTargetSets() override;
  void refreshJobs() override;
  void refreshComparisons() override;
  void refreshBaselines() override;
  void refreshSchedules() override;
  void refreshSettings() override;

  void requestBrowserInstall(const std::string &engine, bool force = false) override;
  void requestBrowserVerification(const std::string &engine) override;

  void applyToolbarPreferences() override;
  void resetSavedLayout() override;
  void openToolbarCustomizer() override;
  void openProfileManager(const JsonObj &profileDraft, std::string initialTab = {},
                          bool tightPresentationCapture = false) override;
  void openContentBlockingDialog(const JsonObj &settingsDraft,
                                 std::function<void(const JsonObj &)> onAccepted) override;
  void openScheduleEditor(const JsonObj &existingSchedule = {}) override;

  void showConfirm(const std::string &title, const std::string &message,
                   const std::string &confirmLabel, std::function<void()> onConfirm,
                   bool danger = false) override;
  void showMessage(const std::string &title, const std::string &message) override;
  void showTextInput(const std::string &title, const std::string &prompt,
                     const std::string &initial,
                     std::function<void(const std::string &)> onAccepted,
                     bool multiline = false) override;
  void promptForAutostart() override;

private:
  void registerActions();
  void buildUi();
  void bindAgentSignals();
  void scheduleRefresh();
  void scheduleReconnect(int delayMs);
  void updateConnectionStatus(const std::string &label, StyledLabel::Tone tone,
                              const std::string &tooltip = {});
  void showFirstRunIfNeeded();
  void showAbout();
  void openNewProjectFlow();
  void openExistingProjectFlow();
  void switchProjectTo(const std::string &projectId);
  void openMoreMenu();

  nuski::EventLoop &m_loop;
  nuski::ui::UiContext &m_context;
  bool m_headlessScreenshotMode = false;

  AgentClient m_agent;
  AppState m_state;
  nuski::ui::ActionRegistry m_actions;

  std::unique_ptr<nuski::ui::OverlayStack> m_root;
  nuski::ui::MenuBar *m_menuBar = nullptr;
  nuski::ui::FlexBox *m_navBar = nullptr;
  SelectBox *m_projectCombo = nullptr;
  nuski::ui::FlexBox *m_navActionsHost = nullptr;
  nuski::ui::Button *m_moreButton = nullptr;
  nuski::ui::StackBox *m_tabs = nullptr;
  nuski::ui::StatusBar *m_statusBar = nullptr;
  StyledLabel *m_connectionStatus = nullptr;
  nuski::ui::ToastHost *m_toasts = nullptr;

  DashboardView *m_dashboardView = nullptr;
  CaptureView *m_captureView = nullptr;
  ReviewView *m_reviewView = nullptr;
  HistoryView *m_historyView = nullptr;
  TargetsView *m_targetsView = nullptr;
  SchedulesView *m_schedulesView = nullptr;
  SettingsView *m_settingsView = nullptr;
  HelpView *m_helpView = nullptr;

  bool m_refreshPending = false;
  bool m_reconnectPending = false;
  bool m_repaintPending = false;
  bool m_closeAfterBrowserCancel = false;
  bool m_browserCloseApproved = false;
  bool m_screenshotModalOpened = false;
  bool m_firstRunScheduled = false;
  nuski::EventLoop::TimerId m_statusTimer = 0;

  std::function<void()> m_repaintCallback;
  std::function<void()> m_quitCallback;
  std::vector<nuski::ScopedConnection> m_connections;
};

} // namespace CyberSnapper::Gui
