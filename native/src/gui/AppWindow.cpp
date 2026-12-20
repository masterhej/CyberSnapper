#include "gui/AppWindow.h"

namespace CyberSnapper::Gui {

AppWindow::AppWindow(nuski::EventLoop &loop, nuski::ui::UiContext &context,
                     bool headlessScreenshotMode)
    : m_loop(loop), m_context(context), m_headlessScreenshotMode(headlessScreenshotMode),
      m_agent(loop), m_root(std::make_unique<nuski::ui::OverlayStack>()) {}
AppWindow::~AppWindow() = default;
void AppWindow::connectToAgent() {}
void AppWindow::setCurrentTab(int) {}
int AppWindow::currentTab() const noexcept { return kTabCapture; }
bool AppWindow::prepareScreenshotScene(std::string_view) { return false; }
bool AppWindow::handleCloseRequest() { return true; }
bool AppWindow::handleGlobalKey(const nuski::window::KeyEvent &) { return false; }
void AppWindow::setRepaintCallback(std::function<void()> callback) { m_repaintCallback = std::move(callback); }
void AppWindow::setQuitCallback(std::function<void()> callback) { m_quitCallback = std::move(callback); }
void AppWindow::saveUiState(unsigned, unsigned) const {}
void AppWindow::restoreUiState() {}
std::pair<unsigned, unsigned> AppWindow::savedWindowSize() const { return {kDefaultWidth, kDefaultHeight}; }
void AppWindow::requestRepaint() {}
void AppWindow::showToast(const std::string &, const std::string &, nuski::ui::ToastSeverity, int) {}
void AppWindow::setStatusMessage(const std::string &, int) {}
void AppWindow::navigateToTab(int) {}
void AppWindow::openReviewComparison(const std::string &) {}
void AppWindow::openTargetSet(const std::string &) {}
void AppWindow::refreshAll() {}
void AppWindow::refreshProjects() {}
void AppWindow::refreshProfiles() {}
void AppWindow::refreshDashboard() {}
void AppWindow::refreshTargetSets() {}
void AppWindow::refreshJobs() {}
void AppWindow::refreshComparisons() {}
void AppWindow::refreshBaselines() {}
void AppWindow::refreshSchedules() {}
void AppWindow::refreshSettings() {}
void AppWindow::requestBrowserInstall(const std::string &, bool) {}
void AppWindow::requestBrowserVerification(const std::string &) {}
void AppWindow::applyToolbarPreferences() {}
void AppWindow::resetSavedLayout() {}
void AppWindow::openToolbarCustomizer() {}
void AppWindow::openProfileManager(const JsonObj &, std::string, bool) {}
void AppWindow::openContentBlockingDialog(const JsonObj &, std::function<void(const JsonObj &)>) {}
void AppWindow::openScheduleEditor(const JsonObj &) {}
void AppWindow::showConfirm(const std::string &, const std::string &, const std::string &,
                            std::function<void()>, bool) {}
void AppWindow::showMessage(const std::string &, const std::string &) {}
void AppWindow::showTextInput(const std::string &, const std::string &, const std::string &,
                              std::function<void(const std::string &)>, bool) {}
void AppWindow::promptForAutostart() {}

} // namespace CyberSnapper::Gui
