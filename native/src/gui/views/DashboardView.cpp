#include "gui/views/Views.h"

namespace CyberSnapper::Gui {

struct DashboardView::Impl {};
DashboardView::DashboardView(AppHost &) : nuski::ui::FlexBox(nuski::ui::Direction::Column, 10.f, 12.f), m_impl(std::make_unique<Impl>()) {}
DashboardView::~DashboardView() = default;
void DashboardView::refreshFromState() {}

} // namespace CyberSnapper::Gui
