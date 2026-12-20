#include "gui/views/Views.h"

namespace CyberSnapper::Gui {

struct HistoryView::Impl {};
HistoryView::HistoryView(AppHost &) : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f), m_impl(std::make_unique<Impl>()) {}
HistoryView::~HistoryView() = default;
void HistoryView::refreshJobs() {}
bool HistoryView::prepareScreenshotScene() { return false; }
void HistoryView::saveLayoutState(AppSettings &) const {}
void HistoryView::restoreLayoutState(const AppSettings &) {}
void HistoryView::resetLayoutState() {}

} // namespace CyberSnapper::Gui
