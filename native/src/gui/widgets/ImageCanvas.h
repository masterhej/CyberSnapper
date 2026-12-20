#pragma once

#include <nuski/core/signal.h>
#include <nuski/gfx/image.h>
#include <nuski/ui/widget.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace CyberSnapper::Gui {

// Decodes a PNG or JPEG file from disk into a straight-alpha RGBA8 gfx::Image.
std::shared_ptr<const nuski::gfx::Image> decodeImageFile(const std::filesystem::path &path,
                                                         std::string *error = nullptr);

// Zoomable, pannable tiled image viewer that safely handles arbitrarily large
// screenshots (> 2048 px) by slicing into <= 1024x1024 SkylineAtlas tiles.
class ImageCanvas final : public nuski::ui::Widget {
public:
  static constexpr unsigned kMaxTileSize = 1024;
  static constexpr float kMinZoom = 0.05f;
  static constexpr float kMaxZoom = 8.0f;

  explicit ImageCanvas(std::string placeholder = "Select a review result");

  void setImage(std::string cacheKey, std::shared_ptr<const nuski::gfx::Image> image,
                std::string fallbackMessage = {});
  bool loadFile(const std::filesystem::path &path, std::string fallbackMessage = {});
  void clear(std::string placeholder = "Select a review result");

  bool hasImage() const noexcept { return m_image != nullptr && m_image->width > 0 && m_image->height > 0; }
  std::shared_ptr<const nuski::gfx::Image> image() const noexcept { return m_image; }
  const std::string &cacheKey() const noexcept { return m_cacheKey; }

  void fit();
  void zoomActual();
  void zoomIn();
  void zoomOut();
  void setZoom(float factor);
  float zoom() const noexcept { return m_zoom; }
  float panX() const noexcept { return m_panX; }
  float panY() const noexcept { return m_panY; }
  bool isFitMode() const noexcept { return m_fitMode; }
  void copyViewFrom(const ImageCanvas &other);

  nuski::Signal<> viewChanged;

  nuski::window::CursorShape cursorShape() const override;
  nuski::ui::SizeF measure(float availW, float availH) override;
  void arrange(nuski::ui::RectF box) override;
  void paint(nuski::ui::Painter &p, nuski::ui::UiContext &c) override;
  bool onPointer(const nuski::ui::PointerButtonEvent &e, nuski::ui::UiContext &c) override;
  bool onMove(const nuski::ui::PointerMoveEvent &e, nuski::ui::UiContext &c) override;
  bool onScroll(const nuski::ui::ScrollEvent &e, nuski::ui::UiContext &c) override;
  bool canConsumeScroll(float dx, float dy) const override;
  void onCancel() override;

private:
  struct Tile {
    std::string key;
    unsigned x = 0;
    unsigned y = 0;
    unsigned w = 0;
    unsigned h = 0;
    nuski::gfx::Image image;
  };

  void rebuildTiles();
  float computeFitZoom() const;
  void clampPan();
  void notifyViewChanged();

  std::string m_cacheKey;
  std::string m_placeholder;
  std::shared_ptr<const nuski::gfx::Image> m_image;
  std::vector<Tile> m_tiles;
  bool m_fitMode = true;
  float m_zoom = 1.0f;
  float m_panX = 0.0f;
  float m_panY = 0.0f;
  bool m_dragging = false;
  float m_dragLastX = 0.0f;
  float m_dragLastY = 0.0f;
  bool m_syncing = false;
};

} // namespace CyberSnapper::Gui
