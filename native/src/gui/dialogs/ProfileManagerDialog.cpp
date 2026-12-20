#include "gui/dialogs/Dialogs.h"

namespace CyberSnapper::Gui {

std::unique_ptr<nuski::ui::ModalDialog> createProfileManagerDialog(
    AppHost &, const JsonObj &, std::string, bool, std::function<void()>) {
  return std::make_unique<nuski::ui::ModalDialog>("Manage Profile");
}

} // namespace CyberSnapper::Gui
