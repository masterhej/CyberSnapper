#include "gui/views/Views.h"

namespace CyberSnapper::Gui {

struct TargetsView::Impl {};
TargetsView::TargetsView(AppHost &) : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f), m_impl(std::make_unique<Impl>()) {}
TargetsView::~TargetsView() = default;
void TargetsView::refreshTargetSets() {}
void TargetsView::selectTargetSetById(const std::string &) {}

} // namespace CyberSnapper::Gui
