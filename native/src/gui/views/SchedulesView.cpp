#include "gui/views/Views.h"

namespace CyberSnapper::Gui {

struct SchedulesView::Impl {};
SchedulesView::SchedulesView(AppHost &) : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f), m_impl(std::make_unique<Impl>()) {}
SchedulesView::~SchedulesView() = default;
void SchedulesView::refreshSchedules() {}
bool SchedulesView::prepareScreenshotScene() { return false; }

} // namespace CyberSnapper::Gui
