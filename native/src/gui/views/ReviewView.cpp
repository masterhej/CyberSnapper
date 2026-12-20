#include "gui/views/Views.h"

namespace CyberSnapper::Gui {

struct ReviewView::Impl {};
ReviewView::ReviewView(AppHost &) : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f), m_impl(std::make_unique<Impl>()) {}
ReviewView::~ReviewView() = default;
void ReviewView::refreshComparisons() {}
void ReviewView::refreshBaselines() {}
void ReviewView::selectComparisonById(const std::string &) {}
bool ReviewView::prepareScreenshotScene() { return false; }
bool ReviewView::handleShortcutKey(const nuski::window::KeyEvent &, nuski::ui::UiContext &) { return false; }
void ReviewView::saveLayoutState(AppSettings &) const {}
void ReviewView::restoreLayoutState(const AppSettings &) {}
void ReviewView::resetLayoutState() {}

} // namespace CyberSnapper::Gui
