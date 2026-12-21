#include "gui/widgets/OverlayCanvas.h"

#include <nuski/ui/ui_context.h>

#include <algorithm>
#include <cmath>
#include <functional>

namespace CyberSnapper::Gui {
using namespace nuski::ui;
using nuski::gfx::AtlasRegion;
using nuski::gfx::Image;
using nuski::gfx::Rgba8;

namespace detail {
void sliceReviewTiles(const std::string &cacheKey, const Image &image,
                      const std::function<void(std::string, unsigned, unsigned, unsigned, unsigned)> &add);
unsigned reviewTileStep(float scale, std::size_t visibleTiles);
std::optional<AtlasRegion> reviewTileSprite(
    UiContext &c, const Image &source, const std::string &key, unsigned x, unsigned y,
    unsigned w, unsigned h, unsigned step);
std::vector<AtlasRegion> resolveReviewTiles(
    UiContext &c, std::size_t count,
    const std::function<std::optional<AtlasRegion>(std::size_t)> &resolve);
}

namespace {
RectF wipeRight(RectF fitted, float opacity) {
  const float boundary = fitted.x + std::round(fitted.width * opacity);
  return {boundary, fitted.y, std::max(0.f, fitted.right() - boundary), fitted.height};
}
} // namespace

OverlayCanvas::OverlayCanvas() : Widget(SemanticRole::Image, "Baseline and current overlay") {}

std::vector<OverlayCanvas::Tile> OverlayCanvas::sliceTiles(
    const std::string &prefix, const std::shared_ptr<const Image> &image) {
  std::vector<Tile> tiles;
  if (!image || !image->width || !image->height ||
      std::uint64_t(image->width) * image->height > image->pixels.size() / 4)
    return tiles;
  detail::sliceReviewTiles(prefix, *image,
    [&tiles](std::string key, unsigned x, unsigned y, unsigned w, unsigned h) {
      tiles.push_back({std::move(key), x, y, w, h, {}});
    });
  return tiles;
}

void OverlayCanvas::setImages(std::string baselineKey, std::shared_ptr<const Image> baseline,
                              std::string currentKey, std::shared_ptr<const Image> current) {
  m_baselineTiles = sliceTiles(baselineKey, baseline);
  m_currentTiles = sliceTiles(currentKey, current);
  if (m_baselineTiles.empty() || m_currentTiles.empty()) {
    clear();
    return;
  }
  m_baseline = std::move(baseline);
  m_current = std::move(current);
}

void OverlayCanvas::clear() {
  m_baseline.reset();
  m_current.reset();
  m_baselineTiles.clear();
  m_currentTiles.clear();
}

void OverlayCanvas::setWipeMode(bool wipe) { m_wipe = wipe; }
void OverlayCanvas::setOpacity(float value) {
  if (std::isfinite(value)) m_opacity = std::clamp(value, 0.f, 1.f);
}

SizeF OverlayCanvas::measure(float, float) { return sized({460.f, 300.f}); }

void OverlayCanvas::paint(Painter &p, UiContext &c) {
  c.fill(p, bounds, c.theme.surfaceSunken);
  if (!hasImages()) {
    c.text(p, bounds, "Select a result with a baseline and current image",
           c.theme.textSecondary, 14.f, true);
    return;
  }

  const auto area = inset(bounds, 16.f, 16.f);
  if (area.empty()) return;
  const unsigned w = std::max(m_baseline->width, m_current->width);
  const unsigned h = std::max(m_baseline->height, m_current->height);
  const float scale = std::min(area.width / w, area.height / h);
  const RectF fitted{area.x + (area.width - w * scale) / 2, area.y + (area.height - h * scale) / 2,
                     w * scale, h * scale};
  const auto right = m_wipe ? wipeRight(fitted, m_opacity) : fitted;
  const auto left = m_wipe ? RectF{fitted.x, fitted.y, right.x - fitted.x, fitted.height} : fitted;
  const auto alpha = static_cast<std::uint8_t>(std::lround(m_opacity * 255.f));

  // Resolve both layers together so current uploads cannot invalidate baseline draws.
  struct VisibleTile { const Tile *tile; RectF dest; };
  std::vector<VisibleTile> visible;
  const auto collect = [&](const std::vector<Tile> &tiles, RectF clip) {
    if (clip.empty()) return;
    for (const auto &tile : tiles) {
      const RectF dest{fitted.x + tile.x * scale, fitted.y + tile.y * scale, tile.w * scale, tile.h * scale};
      if (!dest.intersected(clip).empty()) visible.push_back({&tile, dest});
    }
  };
  collect(m_baselineTiles, left);
  const auto baselineCount = visible.size();
  if (m_wipe || alpha != 0) collect(m_currentTiles, right);
  const auto step = detail::reviewTileStep(c.scale * scale, std::max(baselineCount, visible.size() - baselineCount));
  const auto regions = detail::resolveReviewTiles(c, visible.size(), [&](std::size_t i) {
    const auto &tile = *visible[i].tile;
    const auto &source = i < baselineCount ? *m_baseline : *m_current;
    return detail::reviewTileSprite(c, source, tile.key, tile.x, tile.y, tile.w, tile.h, step);
  });
  if (regions.size() != visible.size()) return;

  const Rgba8 white{255, 255, 255, 255};
  if (baselineCount) {
    p.pushClip(c.physical(left));
    for (std::size_t i = 0; i < baselineCount; ++i)
      p.drawSprite(c.physical(visible[i].dest), regions[i], white);
    p.popClip();
  }
  if (!right.empty() && (m_wipe || alpha != 0)) {
    p.pushClip(c.physical(right));
    if (m_wipe) c.fill(p, right, c.theme.surfaceSunken);
    const auto tint = m_wipe ? white : Rgba8{255, 255, 255, alpha};
    for (std::size_t i = baselineCount; i < visible.size(); ++i)
      p.drawSprite(c.physical(visible[i].dest), regions[i], tint);
    p.popClip();
  }
  if (m_wipe) c.fill(p, {right.x - 1.f, fitted.y, 2.f, fitted.height}, c.theme.accent);
}

} // namespace CyberSnapper::Gui
