#include "gui/widgets/ImageCanvas.h"

#include "core/PlatformUtil.h"

#include <nuski/ui/ui_context.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <string_view>

namespace CyberSnapper::Gui {
using namespace nuski::ui;
using nuski::gfx::AtlasRegion;
using nuski::gfx::Image;

std::shared_ptr<const Image> decodeImageFile(const std::filesystem::path &path, std::string *error) {
  if (error) error->clear();
  const auto fail = [error](const char *message) -> std::shared_ptr<const Image> {
    if (error) *error = message;
    return {};
  };

  constexpr std::uintmax_t kMaxFileBytes = 128 * 1024 * 1024;
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec) return fail("Cannot access image file");
  if (!size) return fail("Image file is empty");
  if (size > kMaxFileBytes) return fail("Image exceeds the 128 MiB file limit");

  try {
    std::ifstream input(path, std::ios::binary);
    if (!input) return fail("Cannot open image file");
    std::vector<std::uint8_t> bytes(size);
    if (!input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(size)))
      return fail("Cannot read image file");

    std::optional<Image> decoded;
    if (bytes.size() >= 2 && bytes[0] == 0xff && bytes[1] == 0xd8)
      decoded = nuski::gfx::decodeJpeg(bytes);
    else if (bytes.size() >= 4 && bytes[0] == 0x89 && bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G')
      decoded = nuski::gfx::decodePng(bytes);
    else
      return fail("Unsupported image format. Use PNG or JPEG.");
    if (!decoded) return fail("Image is damaged or exceeds the decoder limits");
    return std::make_shared<Image>(std::move(*decoded));
  } catch (const std::bad_alloc &) {
    return fail("Not enough memory to load image");
  } catch (const std::exception &) {
    return fail("Could not decode image");
  }
}

// Both canvases keep source rectangles and materialize only visible tiles on a
// cache miss. This avoids a second full-size CPU copy of every screenshot.
namespace detail {
// Two gutter pixels and the atlas's four-pixel shelf alignment give a
// 510 x 512 slot, or sixteen full tiles on each 2048 x 2048 page.
constexpr unsigned kTileStride = 508;
static_assert(kTileStride <= ImageCanvas::kMaxTileSize);

void sliceReviewTiles(const std::string &cacheKey, const Image &image,
                      const std::function<void(std::string, unsigned, unsigned, unsigned, unsigned)> &add) {
  // Both viewers use the same immutable content ID, even after reloading.
  // A path alone would give stale sprites when a file is replaced.
  const std::string_view pixels(reinterpret_cast<const char *>(image.pixels.data()), image.pixels.size());
  const auto prefix = "review/" + cacheKey + "/" + std::to_string(image.width) + "x" +
                      std::to_string(image.height) + "/" + std::to_string(std::hash<std::string_view>{}(pixels));
  for (unsigned y = 0; y < image.height; y += kTileStride) {
    for (unsigned x = 0; x < image.width; x += kTileStride) {
      add(prefix + "/" + std::to_string(x) + "/" + std::to_string(y), x, y,
          std::min(kTileStride, image.width - x), std::min(kTileStride, image.height - y));
    }
  }
}

unsigned reviewTileStep(float scale, std::size_t visibleTiles) {
  // Budget one page per image, leaving room for partial shelves and UI sprites.
  constexpr unsigned kPage = nuski::gfx::SkylineAtlas::maxSize;
  unsigned step = 1;
  while (step < kTileStride) {
    const unsigned size = (kTileStride + step - 1) / step;
    const unsigned perPage = (kPage / (size + 2)) * (kPage / ((size + 5) & ~3u));
    if (scale * step > 0.5f && visibleTiles <= perPage) break;
    step *= 2;
  }
  return step;
}

std::optional<AtlasRegion> reviewTileSprite(
    UiContext &c, const Image &source, const std::string &key, unsigned x, unsigned y,
    unsigned w, unsigned h, unsigned step) {
  const auto levelKey = key + "/" + std::to_string(step);
  if (auto cached = c.sprites.find(levelKey)) {
    c.sprites.atlas.touchPage(cached->page);
    return cached;
  }

  Image tile{(w + step - 1) / step, (h + step - 1) / step, {}};
  tile.pixels.resize(std::size_t(tile.width) * tile.height * 4);
  for (unsigned row = 0; row < tile.height; ++row) {
    const auto sy = y + row * step;
    const auto *src = source.pixels.data() + (std::size_t(sy) * source.width + x) * 4;
    auto *dst = tile.pixels.data() + std::size_t(row) * tile.width * 4;
    if (step == 1) {
      std::copy_n(src, w * 4, dst);
      continue;
    }
    // Average every source pixel, including partial blocks at the tile edges.
    // Point sampling can miss a thin difference highlight entirely.
    const unsigned rows = std::min(step, h - row * step);
    for (unsigned col = 0; col < tile.width; ++col) {
      const unsigned cols = std::min(step, w - col * step);
      const unsigned count = rows * cols;
      // Average premultiplied colors, then return straight RGBA to the cache.
      // A full block of opaque pixels can exceed 32 bits per color channel.
      std::uint64_t rgb[3]{};
      unsigned alpha = 0;
      for (unsigned dy = 0; dy < rows; ++dy) {
        const auto *pixel = src + (std::size_t(dy) * source.width + col * step) * 4;
        for (unsigned dx = 0; dx < cols; ++dx, pixel += 4) {
          alpha += pixel[3];
          for (unsigned channel = 0; channel < 3; ++channel)
            rgb[channel] += pixel[channel] * pixel[3];
        }
      }
      for (unsigned channel = 0; channel < 3; ++channel)
        dst[col * 4 + channel] = alpha ? static_cast<std::uint8_t>((rgb[channel] + alpha / 2) / alpha) : 0;
      dst[col * 4 + 3] = static_cast<std::uint8_t>((alpha + count / 2) / count);
    }
  }
  return c.sprites.get(levelKey, tile);
}

std::vector<AtlasRegion> resolveReviewTiles(
    UiContext &c, std::size_t count,
    const std::function<std::optional<AtlasRegion>(std::size_t)> &resolve) {
  // Uploads can replace a page holding earlier cache hits. Repair those hits
  // before recording any draws, with bounded retries if pages are pinned.
  const auto &atlas = c.sprites.atlas;
  std::vector<AtlasRegion> regions(count);
  const auto valid = [&](AtlasRegion region) { return atlas.valid(region); };
  for (unsigned pass = 0; pass <= atlas.pageCount(); ++pass) {
    for (std::size_t i = 0; i < count; ++i) {
      if (valid(regions[i])) continue;
      const auto region = resolve(i);
      if (!region) return {};
      regions[i] = *region;
    }
    if (std::all_of(regions.begin(), regions.end(), valid)) return regions;
  }
  return {};
}
} // namespace detail

ImageCanvas::ImageCanvas(std::string placeholder)
    : Widget(SemanticRole::Image), m_placeholder(std::move(placeholder)) {}

void ImageCanvas::setImage(std::string cacheKey, std::shared_ptr<const Image> image,
                           std::string fallbackMessage) {
  if (!image || !image->width || !image->height ||
      std::uint64_t(image->width) * image->height > image->pixels.size() / 4) {
    clear(fallbackMessage.empty() ? "Image unavailable" : std::move(fallbackMessage));
    return;
  }
  onCancel();
  m_cacheKey = std::move(cacheKey);
  m_image = std::move(image);
  rebuildTiles();
  fit();
}

bool ImageCanvas::loadFile(const std::filesystem::path &path, std::string fallbackMessage) {
  std::string error;
  auto decoded = decodeImageFile(path, &error);
  setImage(Platform::toGenericUtf8(path), std::move(decoded),
           fallbackMessage.empty() ? std::move(error) : std::move(fallbackMessage));
  return hasImage();
}

void ImageCanvas::clear(std::string placeholder) {
  onCancel();
  m_image.reset();
  m_cacheKey.clear();
  m_tiles.clear();
  m_placeholder = std::move(placeholder);
  fit();
}

void ImageCanvas::rebuildTiles() {
  m_tiles.clear();
  detail::sliceReviewTiles(m_cacheKey, *m_image,
    [this](std::string key, unsigned x, unsigned y, unsigned w, unsigned h) {
      m_tiles.push_back({std::move(key), x, y, w, h, {}});
    });
}

float ImageCanvas::computeFitZoom() const {
  if (!hasImage() || bounds.empty()) return 1.f;
  // Fit can go below the manual zoom range for very tall full-page captures.
  return std::min({kMaxZoom, std::max(1.f, bounds.width - 16.f) / m_image->width,
                   std::max(1.f, bounds.height - 16.f) / m_image->height});
}

void ImageCanvas::clampPan() {
  if (!hasImage()) return;
  const float dx = std::max(0.f, (m_image->width * m_zoom - bounds.width) / 2);
  const float dy = std::max(0.f, (m_image->height * m_zoom - bounds.height) / 2);
  m_panX = std::clamp(m_panX, -dx, dx);
  m_panY = std::clamp(m_panY, -dy, dy);
}

void ImageCanvas::notifyViewChanged() {
  if (!m_syncing) viewChanged.emit();
}

void ImageCanvas::fit() {
  m_fitMode = true;
  m_zoom = computeFitZoom();
  m_panX = m_panY = 0.f;
  notifyViewChanged();
}

void ImageCanvas::zoomActual() { setZoom(1.f); }
void ImageCanvas::zoomIn() { setZoom(m_zoom * 1.2f); }
void ImageCanvas::zoomOut() {
  if (m_zoom > kMinZoom) setZoom(m_zoom / 1.2f);
}

void ImageCanvas::setZoom(float factor) {
  if (!hasImage() || !std::isfinite(factor)) return;
  const float zoom = std::clamp(factor, kMinZoom, kMaxZoom);
  m_fitMode = false;
  m_panX *= zoom / m_zoom;
  m_panY *= zoom / m_zoom;
  m_zoom = zoom;
  clampPan();
  notifyViewChanged();
}

void ImageCanvas::copyViewFrom(const ImageCanvas &other) {
  if (this == &other || !hasImage() || !other.hasImage()) return;
  m_syncing = true;
  if (other.isFitMode()) {
    fit();
  } else {
    m_fitMode = false;
    m_zoom = other.zoom();
    m_panX = other.panX();
    m_panY = other.panY();
    clampPan();
  }
  m_syncing = false;
}

nuski::window::CursorShape ImageCanvas::cursorShape() const {
  using nuski::window::CursorShape;
  if (!hasImage()) return CursorShape::Default;
  return m_dragging ? CursorShape::Grabbing : CursorShape::Grab;
}

SizeF ImageCanvas::measure(float, float) { return sized({220.f, 220.f}); }

void ImageCanvas::arrange(RectF box) {
  const bool resized = bounds.width != box.width || bounds.height != box.height;
  setBounds(box);
  if (!resized || !hasImage()) return;
  if (m_fitMode) fit();
  else clampPan();
}

void ImageCanvas::paint(Painter &p, UiContext &c) {
  c.fill(p, bounds, c.theme.surfaceSunken);
  p.pushClip(c.physical(bounds));
  if (!hasImage()) {
    c.text(p, bounds, m_placeholder, c.theme.textSecondary, 14.f, true);
  } else {
    const float left = bounds.x + (bounds.width - m_image->width * m_zoom) / 2 + m_panX;
    const float top = bounds.y + (bounds.height - m_image->height * m_zoom) / 2 + m_panY;
    struct VisibleTile { const Tile *tile; RectF dest; };
    std::vector<VisibleTile> visible;
    for (const auto &tile : m_tiles) {
      const RectF dest{left + tile.x * m_zoom, top + tile.y * m_zoom, tile.w * m_zoom, tile.h * m_zoom};
      if (!dest.intersected(bounds).empty()) visible.push_back({&tile, dest});
    }
    const auto step = detail::reviewTileStep(c.scale * m_zoom, visible.size());
    const auto regions = detail::resolveReviewTiles(c, visible.size(), [&](std::size_t i) {
      const auto &tile = *visible[i].tile;
      return detail::reviewTileSprite(c, *m_image, tile.key, tile.x, tile.y, tile.w, tile.h, step);
    });
    for (std::size_t i = 0; i < regions.size(); ++i)
      p.drawSprite(c.physical(visible[i].dest), regions[i]);
  }
  p.popClip();
}

bool ImageCanvas::onPointer(const PointerButtonEvent &e, UiContext &) {
  if (!hasImage() || e.button != MouseButton::Left) return false;
  m_dragging = e.pressed;
  m_dragLastX = e.x;
  m_dragLastY = e.y;
  return true;
}

bool ImageCanvas::onMove(const PointerMoveEvent &e, UiContext &) {
  if (!m_dragging) return false;
  m_panX += e.x - m_dragLastX;
  m_panY += e.y - m_dragLastY;
  m_dragLastX = e.x;
  m_dragLastY = e.y;
  clampPan();
  notifyViewChanged();
  return true;
}

bool ImageCanvas::onScroll(const ScrollEvent &e, UiContext &) {
  if (!(e.mods & nuski::window::ModCtrl) || !canConsumeScroll(e.deltaX, e.deltaY)) return false;
  if (e.deltaY < 0) zoomIn();
  else zoomOut();
  return true;
}

bool ImageCanvas::canConsumeScroll(float, float dy) const {
  return hasImage() && std::isfinite(dy) && dy != 0;
}
void ImageCanvas::onCancel() {
  m_dragging = false;
  Widget::onCancel();
}

} // namespace CyberSnapper::Gui
