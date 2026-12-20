#include "gui/dialogs/Dialogs.h"

namespace CyberSnapper::Gui {

ContentBlockingDialog::ContentBlockingDialog(const JsonObj &, RpcInvoker rpc)
    : nuski::ui::ModalDialog("Configure Content Blocking"), m_rpc(std::move(rpc)) {}
JsonObj ContentBlockingDialog::settings() const { return {}; }
bool ContentBlockingDialog::isRulesetChecked(std::size_t) const noexcept { return false; }
bool ContentBlockingDialog::isEditorEnabled() const noexcept { return false; }

} // namespace CyberSnapper::Gui
