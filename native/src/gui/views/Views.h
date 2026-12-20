#pragma once

#include "core/AppSettings.h"
#include "core/JsonUtil.h"
#include "gui/dialogs/Dialogs.h"

#include <nuski/ui/layout.h>
#include <nuski/window/input.h>

#include <memory>
#include <string>

namespace CyberSnapper::Gui {

// Tab 0 — Dashboard
class DashboardView final : public nuski::ui::FlexBox {
public:
  explicit DashboardView(AppHost &host);
  ~DashboardView() override;
  void refreshFromState();

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

// Tab 1 — Capture (default landing view)
class CaptureView final : public nuski::ui::FlexBox {
public:
  explicit CaptureView(AppHost &host);
  ~CaptureView() override;

  void refreshProfiles();
  void refreshTargetSets();
  void refreshJobs();
  void refreshBrowserStates();
  void applyCaptureEventUi(const std::string &jobId);
  void resetForProjectChange();

  void seedUrlsIfEmpty(const std::string &urls);
  bool hasProfilesAndViewports() const;
  bool isReadyForScreenshot() const;
  JsonObj currentProfileDraft() const;
  JsonObj currentContentBlockingDraft() const;
  void setContentBlockingDraft(const JsonObj &settings);

  void saveLayoutState(AppSettings &settings) const;
  void restoreLayoutState(const AppSettings &settings);
  void resetLayoutState();

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

// Tab 2 — Review
class ReviewView final : public nuski::ui::FlexBox {
public:
  explicit ReviewView(AppHost &host);
  ~ReviewView() override;

  void refreshComparisons();
  void refreshBaselines();
  void selectComparisonById(const std::string &comparisonId);
  bool prepareScreenshotScene();
  bool handleShortcutKey(const nuski::window::KeyEvent &e, nuski::ui::UiContext &ctx);

  void saveLayoutState(AppSettings &settings) const;
  void restoreLayoutState(const AppSettings &settings);
  void resetLayoutState();

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

// Tab 3 — History
class HistoryView final : public nuski::ui::FlexBox {
public:
  explicit HistoryView(AppHost &host);
  ~HistoryView() override;

  void refreshJobs();
  bool prepareScreenshotScene();

  void saveLayoutState(AppSettings &settings) const;
  void restoreLayoutState(const AppSettings &settings);
  void resetLayoutState();

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

// Tab 4 — Targets
class TargetsView final : public nuski::ui::FlexBox {
public:
  explicit TargetsView(AppHost &host);
  ~TargetsView() override;

  void refreshTargetSets();
  void selectTargetSetById(const std::string &targetSetId);

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

// Tab 5 — Schedules
class SchedulesView final : public nuski::ui::FlexBox {
public:
  explicit SchedulesView(AppHost &host);
  ~SchedulesView() override;

  void refreshSchedules();
  bool prepareScreenshotScene();

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

// Tab 6 — Settings
class SettingsView final : public nuski::ui::FlexBox {
public:
  explicit SettingsView(AppHost &host);
  ~SettingsView() override;

  void refreshSettings();
  void updateBrowserCard(const std::string &engine);

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

// Tab 7 — Help
class HelpView final : public nuski::ui::FlexBox {
public:
  explicit HelpView(AppHost &host);
  ~HelpView() override;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

} // namespace CyberSnapper::Gui
