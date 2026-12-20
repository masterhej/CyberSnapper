#include "gui/AppState.h"

namespace CyberSnapper::Gui {

std::string normalizeCaptureUrl(std::string_view raw) { return std::string(raw); }
bool isTerminalJobStatus(std::string_view) { return false; }
bool isActiveBrowserState(std::string_view) { return false; }
std::string humanizeToken(std::string_view token) { return std::string(token); }
std::vector<std::string> parseCommaList(std::string_view) { return {}; }
std::string joinCommaList(const JsonArr &) { return {}; }

AppState::AppState(std::filesystem::path settingsPath) : settings(std::move(settingsPath)) {}
bool AppState::browserOperationsPending() const { return false; }
std::string AppState::activeProjectRoot() const { return {}; }
JsonObj AppState::findProject(std::string_view) const { return {}; }
JsonObj AppState::findProfile(std::string_view) const { return {}; }
bool AppState::applyCaptureEvent(const JsonObj &) { return false; }
void AppState::applyBrowserState(const std::string &, const JsonObj &) {}
CapturePlanResult AppState::computeCapturePlan(const JsonObj &, bool, const std::string &,
                                               const std::string &) const { return {}; }
std::vector<std::string> AppState::defaultToolbarOrder() { return {}; }
std::vector<std::string> AppState::defaultToolbarPinned() { return {}; }
std::vector<std::string> AppState::toolbarOrder() const { return {}; }
std::vector<std::string> AppState::toolbarPinned() const { return {}; }
void AppState::setToolbarPreferences(const std::vector<std::string> &,
                                     const std::vector<std::string> &) {}

} // namespace CyberSnapper::Gui
