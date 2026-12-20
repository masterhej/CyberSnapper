#include "gui/views/Views.h"

namespace CyberSnapper::Gui {

struct HelpView::Impl {};
HelpView::HelpView(AppHost &) : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f), m_impl(std::make_unique<Impl>()) {}
HelpView::~HelpView() = default;

} // namespace CyberSnapper::Gui
