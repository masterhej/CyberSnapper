#pragma once

#include <nuski/gfx/image.h>
#include <nuski/ui/widget.h>

#include <memory>
#include <string>
#include <vector>

namespace CyberSnapper::Gui {

// Visual comparison overlay widget supporting opacity blending and clipped wipe
// modes with a 2px accent divider line. Tiles images <= 1024x1024 for atlas safety.
class OverlayCanvas final : public nuski::ui::Widget {
public:
  static constexpr unsigned kMaxTileSize = 1024;

  OverlayCanvas();

  void setImages(std::string baselineKey, std::shared_ptr<const nuski::gfx::Image> baseline,
                 std::string currentKey, std::shared_ptr<const nuski::gfx::Image> current);
  void clear();

  void setWipeMode(bool wipe);
  bool isWipeMode() const noexcept { return m_wipe; }

  void setOpacity(float value);
  float opacity() const noexcept { return m_opacity; }

  bool hasImages() const noexcept {
    return m_baseline != nullptr && m_baseline->width > 0 && m_baseline->height > 0 &&
           m_current != nullptr && m_current->width > 0 && m_current->height > 0;
  }

  nuski::ui::SizeF measure(float availW, float availH) override;
  void paint(nuski::ui::Painter &p, nuski::ui::UiContext &c) override;

private:
  struct Tile {
    std::string key;
    unsigned x = 0;
    unsigned y = 0;
    unsigned w = 0;
    unsigned h = 0;
    nuski::gfx::Image image;
  };

  static std::vector<Tile> sliceTiles(const std::string &prefix,
                                      const std::shared_ptr<const nuski::gfx::Image> &image);
  void drawTiles(nuski::ui::Painter &p, nuski::ui::UiContext &c,
                 const std::vector<Tile> &tiles, nuski::ui::RectF destRect,
                 unsigned imgW, unsigned imgH, nuski::gfx::Rgba8 tint);

  std::shared_ptr<const nuski::gfx::Image> m_baseline;
  std::shared_ptr<const nuski::gfx::Image> m_current;
  std::vector<Tile> m_baselineTiles;
  std::vector<Tile> m_currentTiles;
  bool m_wipe = false;
  float m_opacity = 0.5f;
};

} // namespace CyberSnapper::Gui
