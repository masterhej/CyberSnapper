#include "gui/dialogs/Dialogs.h"

namespace CyberSnapper::Gui {

std::unique_ptr<nuski::ui::ModalDialog> createToolbarCustomizerDialog(AppHost &) {
  return std::make_unique<nuski::ui::ModalDialog>("Customize Toolbar");
}
std::unique_ptr<nuski::ui::ModalDialog> createFirstRunDialog(AppHost &) {
  return std::make_unique<nuski::ui::ModalDialog>("Welcome to CyberSnapper");
}
std::unique_ptr<nuski::ui::ModalDialog> createAboutDialog(AppHost &) {
  return std::make_unique<nuski::ui::ModalDialog>("About CyberSnapper");
}
std::unique_ptr<nuski::ui::ModalDialog> createTextInputDialog(
    std::string title, std::string, std::string, bool,
    std::function<void(const std::string &)>) {
  return std::make_unique<nuski::ui::ModalDialog>(std::move(title));
}
std::unique_ptr<nuski::ui::ModalDialog> createMessageDialog(std::string title, std::string) {
  return std::make_unique<nuski::ui::ModalDialog>(std::move(title));
}

} // namespace CyberSnapper::Gui
