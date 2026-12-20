#include "gui/widgets/OverlayCanvas.h"

namespace CyberSnapper::Gui {

OverlayCanvas::OverlayCanvas() : nuski::ui::Widget(nuski::ui::SemanticRole::Image) {}
void OverlayCanvas::setImages(std::string, std::shared_ptr<const nuski::gfx::Image>,
                              std::string, std::shared_ptr<const nuski::gfx::Image>) {}
void OverlayCanvas::clear() {}
void OverlayCanvas::setWipeMode(bool wipe) { m_wipe = wipe; }
void OverlayCanvas::setOpacity(float value) { m_opacity = value; }
nuski::ui::SizeF OverlayCanvas::measure(float, float) { return sized({460.f, 300.f}); }
void OverlayCanvas::paint(nuski::ui::Painter &, nuski::ui::UiContext &) {}

} // namespace CyberSnapper::Gui
