#include "gui/widgets/ImageCanvas.h"

namespace CyberSnapper::Gui {

std::shared_ptr<const nuski::gfx::Image> decodeImageFile(const std::filesystem::path &,
                                                         std::string *) {
  return nullptr;
}

ImageCanvas::ImageCanvas(std::string placeholder)
    : nuski::ui::Widget(nuski::ui::SemanticRole::Image), m_placeholder(std::move(placeholder)) {}
void ImageCanvas::setImage(std::string, std::shared_ptr<const nuski::gfx::Image>, std::string) {}
bool ImageCanvas::loadFile(const std::filesystem::path &, std::string) { return false; }
void ImageCanvas::clear(std::string placeholder) { m_placeholder = std::move(placeholder); }
void ImageCanvas::fit() {}
void ImageCanvas::zoomActual() {}
void ImageCanvas::zoomIn() {}
void ImageCanvas::zoomOut() {}
void ImageCanvas::setZoom(float) {}
void ImageCanvas::copyViewFrom(const ImageCanvas &) {}
nuski::window::CursorShape ImageCanvas::cursorShape() const { return nuski::window::CursorShape::Default; }
nuski::ui::SizeF ImageCanvas::measure(float, float) { return sized({220.f, 220.f}); }
void ImageCanvas::arrange(nuski::ui::RectF box) { setBounds(box); }
void ImageCanvas::paint(nuski::ui::Painter &, nuski::ui::UiContext &) {}
bool ImageCanvas::onPointer(const nuski::ui::PointerButtonEvent &, nuski::ui::UiContext &) { return false; }
bool ImageCanvas::onMove(const nuski::ui::PointerMoveEvent &, nuski::ui::UiContext &) { return false; }
bool ImageCanvas::onScroll(const nuski::ui::ScrollEvent &, nuski::ui::UiContext &) { return false; }
bool ImageCanvas::canConsumeScroll(float, float) const { return false; }
void ImageCanvas::onCancel() {}

} // namespace CyberSnapper::Gui
