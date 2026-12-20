#pragma once

#include "core/AppSettings.h"
#include "core/JsonUtil.h"
#include "core/Models.h"

#include <nuski/core/signal.h>

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace CyberSnapper::Gui {

struct CapturePlanResult {
  std::string summary;
  std::vector<std::string> errors;
  std::int64_t originals = 0;
  std::int64_t portfolioCopies = 0;
  std::int64_t totalFiles = 0;
  bool valid() const noexcept { return errors.empty(); }
};

// Pure helpers matching legacy GUI rules.
std::string normalizeCaptureUrl(std::string_view raw);
bool isTerminalJobStatus(std::string_view status);
bool isActiveBrowserState(std::string_view state);
std::string humanizeToken(std::string_view token);
std::vector<std::string> parseCommaList(std::string_view text);
std::string joinCommaList(const JsonArr &items);

// Shared UI-thread application state observed by all views and dialogs.
struct AppState final {
  explicit AppState(std::filesystem::path settingsPath = AppSettings::defaultUiSettingsPath());

  AppSettings settings;

  // Connection & agent status
  bool connected = false;
  bool versionMismatch = false;
  std::string connectionLabel{"Starting…"};
  std::string connectionTooltip;

  // Active project & profile state
  std::string projectId;
  std::string loadedProfileId;
  bool profileDirty = false;
  bool allowLocalhost = false;
  bool launchAtLogin = false;
  bool apiEnabled = false;
  int apiPort = 0;
  std::string workerEntry;
  int maximumActiveJobs = 1;

  // Caches synced from agent
  JsonArr projects;
  JsonArr profiles;
  JsonArr jobs;
  JsonArr schedules;
  JsonArr comparisons;
  JsonArr baselines;
  JsonArr targetSets;
  JsonObj dashboard;

  // Browser states keyed by engine ("chromium", "firefox", "webkit")
  std::map<std::string, JsonObj> browserStates;
  std::set<std::string> installedBrowsers;
  std::set<std::string> browserVerificationRequested;

  // Per-job capture progress state keyed by jobId (monotonic sequence guard)
  std::map<std::string, JsonObj> captureEvents;
  std::string latestCaptureJobId;

  // Observable change notifications
  nuski::Signal<> connectionChanged;
  nuski::Signal<> projectsChanged;
  nuski::Signal<> profilesChanged;
  nuski::Signal<> dashboardChanged;
  nuski::Signal<> targetSetsChanged;
  nuski::Signal<> jobsChanged;
  nuski::Signal<std::string> captureEventUpdated;
  nuski::Signal<> comparisonsChanged;
  nuski::Signal<> baselinesChanged;
  nuski::Signal<> schedulesChanged;
  nuski::Signal<> settingsChanged;
  nuski::Signal<std::string> browsersChanged;

  bool browserOperationsPending() const;
  std::string activeProjectRoot() const;
  JsonObj findProject(std::string_view id) const;
  JsonObj findProfile(std::string_view id) const;

  // Applies a job.event payload with strict monotonic sequence enforcement.
  // Returns true if state changed.
  bool applyCaptureEvent(const JsonObj &event);

  // Updates browserStates / installedBrowsers from a browser.status or install event.
  void applyBrowserState(const std::string &engine, const JsonObj &update);

  // Validates capture form inputs and computes the output file plan.
  CapturePlanResult computeCapturePlan(const JsonObj &profileDraft,
                                       bool targetSetMode,
                                       const std::string &targetSetId,
                                       const std::string &urlsText) const;

  // Toolbar customization persistence helpers.
  static std::vector<std::string> defaultToolbarOrder();
  static std::vector<std::string> defaultToolbarPinned();
  std::vector<std::string> toolbarOrder() const;
  std::vector<std::string> toolbarPinned() const;
  void setToolbarPreferences(const std::vector<std::string> &order,
                             const std::vector<std::string> &pinned);
};

} // namespace CyberSnapper::Gui
