#include "gui/dialogs/Dialogs.h"

namespace CyberSnapper::Gui {

std::unique_ptr<nuski::ui::ModalDialog> createScheduleEditorDialog(
    AppHost &, const JsonObj &, std::function<void()>) {
  return std::make_unique<nuski::ui::ModalDialog>("Schedule");
}

} // namespace CyberSnapper::Gui
