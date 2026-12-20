#include "gui/views/Views.h"

namespace CyberSnapper::Gui {

struct SettingsView::Impl {};
SettingsView::SettingsView(AppHost &) : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f), m_impl(std::make_unique<Impl>()) {}
SettingsView::~SettingsView() = default;
void SettingsView::refreshSettings() {}
void SettingsView::updateBrowserCard(const std::string &) {}

} // namespace CyberSnapper::Gui
