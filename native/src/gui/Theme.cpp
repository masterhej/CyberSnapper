#include "gui/Theme.h"

#include "core/PlatformUtil.h"
#include "gui/LogoAsset.h"

#include <nuski/ui/overlays.h>
#include <nuski/window/window.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <utility>

namespace CyberSnapper::Gui {
using namespace nuski::ui;
namespace {
constexpr nuski::Color rgb(unsigned color) {
  return {static_cast<std::uint8_t>(color >> 16), static_cast<std::uint8_t>(color >> 8),
          static_cast<std::uint8_t>(color)};
}

void paintCard(Painter &p, UiContext &c, RectF box) {
  c.fill(p, box, c.theme.surface, 8);
  c.outline(p, box, c.theme.border, 8);
}

class Heading final : public Label {
public:
  explicit Heading(std::string title) : Label(std::move(title), 15.f) { flexShrink = 0; }
  void paint(Painter &p, UiContext &c) override {
    Label::paint(p, c);
    auto offset = bounds;
    offset.x += 0.6f;
    offset.width = std::max(0.f, offset.width - 0.6f);
    c.text(p, offset, accessibleName, c.theme.text, fontSize);
  }
};
} // namespace

bool isDarkThemeRequested() {
  return Platform::toLowerAscii(Platform::getEnv("CYBERSNAPPER_UI_THEME")) == "dark";
}

nuski::ThemeTokens makeCyberSnapperTheme(bool forceDark) {
  if (!forceDark && !isDarkThemeRequested()) {
    const auto s = nuski::window::querySystemTheme();
    return nuski::themeTokensFromPalette({s.dark, s.windowBg, s.surfaceBg, s.text, s.muted, s.accent});
  }
  auto t = nuski::themeTokens(nuski::Theme::Midnight);
  t.window = rgb(0x101827);
  t.surfaceSunken = rgb(0x09111f);
  t.surface = rgb(0x162238);
  t.surfaceRaised = t.tooltip = rgb(0x223149);
  t.surfaceHover = rgb(0x30445f);
  t.surfacePressed = rgb(0x53657a);
  t.text = t.onSelection = t.onTooltip = rgb(0xe8f5ff);
  t.textSecondary = rgb(0xb8cde0);
  t.textMuted = rgb(0x8fa5b8);
  t.textDisabled = rgb(0x6e8398);
  t.border = rgb(0x2a3e5a);
  t.borderStrong = rgb(0x3e587a);
  t.divider = rgb(0x24364f);
  t.accent = t.focusRing = t.info = rgb(0x19bce8);
  t.accentHover = rgb(0x2bc9f2);
  t.accentPressed = rgb(0x129ec5);
  t.onAccent = t.onInfo = t.onSuccess = rgb(0x04111b);
  t.link = rgb(0x3fd0f7);
  t.linkHover = t.text;
  t.selection = rgb(0x1b3b5a);
  t.danger = rgb(0xc63c4f);
  t.onDanger = rgb(0xffffff);
  t.warning = rgb(0xe5a93c);
  t.onWarning = rgb(0x0b111c);
  t.success = rgb(0x2eb872);
  t.scrim = {4, 10, 20, 175};
  t.shadow = {0, 0, 0, 120};
  t.scrollbar = rgb(0x3b5270);
  return t;
}

std::optional<nuski::gfx::FontFace> loadUiFont() {
  if (auto font = nuski::gfx::defaultSystemFont())
    if (auto face = nuski::gfx::FontFace::loadFile(font->path, font->face_index)) return face;
  for (const auto &font : nuski::gfx::discoverSystemFonts())
    if (auto face = nuski::gfx::FontFace::loadFile(font.path, font.face_index)) return face;
  return std::nullopt;
}

std::optional<nuski::gfx::FontFace> loadMonospaceFont() {
  namespace fs = std::filesystem;
#if defined(_WIN32)
  const auto winDir = Platform::getEnv("WINDIR");
  const fs::path winFonts = fs::path(winDir.empty() ? "C:/Windows" : winDir) / "Fonts";
  const std::array<fs::path, 3> candidates{
      winFonts / "consola.ttf",
      winFonts / "CascadiaMono.ttf",
      winFonts / "cour.ttf",
  };
#elif defined(__APPLE__)
  const std::array<fs::path, 4> candidates{
      "/System/Library/Fonts/Menlo.ttc",
      "/System/Library/Fonts/SFNSMono.ttf",
      "/System/Library/Fonts/Monaco.ttf",
      "/System/Library/Fonts/Supplemental/Courier New.ttf",
  };
#else
  const std::array<fs::path, 11> candidates{
      "/usr/share/fonts/noto/NotoSansMono-Regular.ttf",
      "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
      "/usr/share/fonts/TTF/NotoMono-Regular.ttf",
      "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
      "/usr/share/fonts/dejavu-sans-mono-fonts/DejaVuSansMono.ttf",
      "/usr/share/fonts/liberation/LiberationMono-Regular.ttf",
      "/usr/share/fonts/TTF/LiberationMono-Regular.ttf",
      "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
      "/usr/share/fonts/liberation-mono/LiberationMono-Regular.ttf",
      "/usr/share/fonts/truetype/ubuntu/UbuntuMono-R.ttf",
  };
#endif
  std::error_code ec;
  for (const auto &path : candidates) {
    if (!fs::is_regular_file(path, ec)) continue;
    if (auto face = nuski::gfx::FontFace::loadFile(path, 0)) return face;
  }
  for (const auto &font : nuski::gfx::discoverSystemFonts()) {
    if (font.names.italic || font.names.weight != 400) continue;
    const auto name = Platform::toLowerAscii(font.names.family);
    if (name.find("mono") != name.npos || name.find("courier") != name.npos ||
        name == "consolas" || name == "menlo" || name == "monaco" || name == "lucida console" ||
        name == "cascadia code" || name == "source code pro" || name == "fira code" ||
        name == "inconsolata" || name == "hack") {
      if (auto face = nuski::gfx::FontFace::loadFile(font.path, font.face_index)) return face;
    }
  }
  return std::nullopt;
}

std::optional<nuski::gfx::Image> loadEmbeddedLogo() {
  return nuski::gfx::decodePng({Assets::kLogoPng, Assets::kLogoPngSize});
}

bool isValidHexColor(std::string_view hex) {
  return hex.size() == 7 && hex.front() == '#' && hex.find_first_not_of("0123456789abcdefABCDEF", 1) == hex.npos;
}

nuski::Color parseHexColor(std::string_view hex, nuski::Color fallback) {
  if (!isValidHexColor(hex)) return fallback;
  unsigned color = 0;
  std::from_chars(hex.data() + 1, hex.data() + hex.size(), color, 16);
  return rgb(color);
}

SelectBox::SelectBox(std::vector<Option> options, std::size_t selected) : Widget(SemanticRole::ComboBox) {
  states.focusable = true;
  setOptions(std::move(options), selected);
}

void SelectBox::setOptions(std::vector<Option> options, std::size_t selected, bool emitSignal) {
  const auto old = currentData();
  const auto index = m_current;
  m_options = std::move(options);
  m_current = selected < count() ? selected : 0;
  syncValueText();
  if (emitSignal && (index != m_current || old != currentData())) changed.emit(m_current);
}

void SelectBox::addOption(std::string label, std::string data, std::optional<nuski::Color> swatch) {
  m_options.push_back({std::move(label), std::move(data), swatch});
  syncValueText();
}

void SelectBox::clearOptions() { setOptions({}); }
std::string SelectBox::currentLabel() const { return itemLabel(m_current); }
std::string SelectBox::currentData() const { return itemData(m_current); }
std::string SelectBox::itemData(std::size_t i) const { return i < count() ? m_options[i].data : ""; }
std::string SelectBox::itemLabel(std::size_t i) const { return i < count() ? m_options[i].label : ""; }
void SelectBox::syncValueText() { value = currentLabel(); }

std::optional<std::size_t> SelectBox::findData(std::string_view data) const {
  for (std::size_t i = 0; i < count(); ++i)
    if (m_options[i].data == data) return i;
  return std::nullopt;
}

bool SelectBox::selectIndex(std::size_t i, bool emitSignal) {
  if (i >= count()) return false;
  if (m_current != i) {
    m_current = i;
    syncValueText();
    if (emitSignal) changed.emit(i);
  }
  return true;
}

bool SelectBox::selectData(std::string_view data, bool emitSignal) {
  const auto index = findData(data);
  return index && selectIndex(*index, emitSignal);
}

bool SelectBox::openPopup(UiContext &ctx) {
  auto *stack = OverlayStack::ancestor(*this);
  if (!stack || !states.enabled || states.expanded || !count()) return false;
  auto popup = std::make_unique<PopupMenu>();
  popup->semanticId = semanticId + "/options";
  popup->minimumWidth = bounds.width;
  std::vector<std::string> values;
  for (std::size_t i = 0; i < count(); ++i) {
    values.push_back(itemData(i));
    popup->addItem(std::to_string(i), itemLabel(i), true, i == m_current);
  }
  popup->highlight(m_current);
  popup->keep(popup->triggered.connect(nuski::WeakRef(*this),
      [values = std::move(values)](SelectBox &box, std::string key) {
        std::size_t index = 0;
        if (std::from_chars(key.data(), key.data() + key.size(), index).ec != std::errc{} ||
            index >= values.size() || !box.states.enabled) return;
        // A refresh can reorder project options while the popup is open.
        if (index < box.count() && box.itemData(index) == values[index]) box.selectIndex(index);
        else box.selectData(values[index], true);
      }));
  popup->keep(popup->dismissed.connect(nuski::WeakRef(*this), [](SelectBox &box) {
    box.states.expanded = false;
  }));
  states.expanded = true;
  stack->push(std::move(popup), ctx, bounds);
  return true;
}

nuski::window::CursorShape SelectBox::cursorShape() const {
  return interactive() && count() ? nuski::window::CursorShape::Pointer : nuski::window::CursorShape::Default;
}

SizeF SelectBox::measure(float, float) {
  float width = 120;
  for (const auto &option : m_options)
    width = std::max(width, textWidth(option.label) + (option.swatch ? 74.f : 42.f));
  return sized({width, 34});
}

void SelectBox::paint(Painter &p, UiContext &c) {
  auto &t = c.theme;
  const auto color = states.enabled ? t.text : t.textDisabled;
  c.fill(p, bounds, states.pressed ? t.surfacePressed : hovered ? t.surfaceHover : t.surfaceRaised, 6);
  c.outline(p, bounds, states.focused ? t.focusRing : hovered ? t.borderStrong : t.border, 6);
  auto label = inset(bounds, 10, 0);
  if (m_current < count() && m_options[m_current].swatch) {
    RectF swatch{label.x, label.y + label.height / 2 - 7, 24, 14};
    c.fill(p, swatch, *m_options[m_current].swatch, 3);
    c.outline(p, swatch, t.borderStrong, 3);
    label.x += 32;
    label.width -= 32;
  }
  label.width = std::max(0.f, label.width - 18);
  textTruncated = c.text(p, label, value, color);
  const float x = (bounds.right() - 15) * c.scale, y = (bounds.y + bounds.height / 2) * c.scale;
  const float d = 4 * c.scale;
  p.drawCapsule({x - d, y - d/2}, {x, y + d/2}, c.scale, UiContext::rgba(color));
  p.drawCapsule({x, y + d/2}, {x + d, y - d/2}, c.scale, UiContext::rgba(color));
}

bool SelectBox::onPointer(const PointerButtonEvent &e, UiContext &c) {
  if (!states.enabled || e.button != MouseButton::Left) return false;
  const bool held = std::exchange(states.pressed, e.pressed);
  return e.pressed || (held && contains(clippedBounds, e.x, e.y) && openPopup(c));
}

bool SelectBox::onKey(const KeyEvent &e, UiContext &c) {
  if (!states.enabled || !count() || !e.pressed) return false;
  switch (e.key) {
    case Key::Return: case Key::Space: case Key::F4: return openPopup(c);
    case Key::Up: case Key::Left: return selectIndex(m_current ? m_current - 1 : count() - 1);
    case Key::Down: case Key::Right: return selectIndex((m_current + 1) % count());
    case Key::Home: return selectIndex(0);
    case Key::End: return selectIndex(count() - 1);
    default: return false;
  }
}

HelperBanner::HelperBanner(std::string text) : Label(std::move(text), 13.f, true) { wordWrap = true; }
void HelperBanner::setText(std::string text) { accessibleName = std::move(text); }
SizeF HelperBanner::measure(float w, float) {
  // All width constraints describe the outer banner. Wrap in the same inset as paint.
  float outer = maxSize.width;
  if (w > 0 && std::isfinite(w)) outer = std::min(outer, w);
  if (preferred.width > 0) outer = std::min(outer, preferred.width);
  outer = std::max(outer, minSize.width);
  const float lineHeight = fontSize + 8.f;
  if (!wordWrap || !std::isfinite(outer))
    return sized({textWidth(accessibleName, fontSize) + 24, lineHeight + 14});
  const float inner = std::max(1.f, outer - 24.f);
  if (auto *ctx = contextPtr()) {
    const auto layout = ctx->wrapText(accessibleName, fontSize, inner);
    const auto width = std::ceil(float(layout.width / ctx->scale));
    const auto height = std::ceil(float(layout.height / ctx->scale));
    return sized({width + 24, std::max(lineHeight, height) + 14});
  }
  const auto width = textWidth(accessibleName, fontSize);
  const auto lines = std::max(1.f, std::ceil(width / inner));
  return sized({std::min(width, inner) + 24, lines * lineHeight + 14});
}

void HelperBanner::paint(Painter &p, UiContext &c) {
  c.fill(p, bounds, c.theme.surfaceSunken, 5);
  c.fill(p, {bounds.x, bounds.y, 3, bounds.height}, c.theme.accent);
  const auto box = bounds;
  bounds = inset(box, 12, 7);
  Label::paint(p, c);
  bounds = box;
}

StyledLabel::StyledLabel(std::string text, float size, Tone t)
    : Label(std::move(text), size, t == Tone::Secondary), tone(t) {}
void StyledLabel::setText(std::string text) { accessibleName = std::move(text); }
void StyledLabel::setTone(Tone nextTone) { tone = nextTone; }

void StyledLabel::paint(Painter &p, UiContext &c) {
  const auto &t = c.theme;
  auto color = t.text;
  switch (tone) {
    case Tone::Normal: break;
    case Tone::Secondary: color = t.textSecondary; break;
    case Tone::Muted: color = t.textMuted; break;
    case Tone::Accent: color = nuski::ensureContrast(t.accent, t.surface); break;
    case Tone::Danger: color = nuski::ensureContrast(t.danger, t.surface); break;
    case Tone::Warning: color = nuski::ensureContrast(t.warning, t.surface); break;
  }
  if (!wordWrap) {
    textTruncated = c.text(p, bounds, accessibleName, color, fontSize);
    return;
  }
  const auto box = c.physical(bounds);
  if (box.empty()) {
    textTruncated = !accessibleName.empty();
    return;
  }
  auto layout = c.wrapText(accessibleName, fontSize, bounds.width);
  textTruncated = layout.width > box.width + .5 || layout.height > box.height + .5;
  p.pushClip(box);
  double y = box.y;
  for (const auto &line : layout.lines) {
    if (y >= box.bottom()) break;
    c.glyphs.draw(p, line.run, box.x, float(y + line.ascent), fontSize * c.scale, color);
    y += line.ascent + line.descent + std::max(0., line.lineGap);
  }
  p.popClip();
}

CardBox::CardBox(std::string title)
    : FlexBox(Direction::Column, 8, 10),
      titleLabel(title.empty() ? nullptr : &emplace<Heading>(title)),
      body(emplace<FlexBox>(Direction::Column, 6)) {
  accessibleName = std::move(title);
  body.flexGrow = 1;
}
void CardBox::paint(Painter &p, UiContext &c) { paintCard(p, c, bounds); }

MetricCard::MetricCard(std::string title, std::string description, std::string valueId)
    : FlexBox(Direction::Column, 4, 10) {
  accessibleName = title;
  emplace<Label>(std::move(title), 13.f, true);
  m_valueLabel = &emplace<StyledLabel>("—", 24.f, StyledLabel::Tone::Accent);
  m_valueLabel->semanticId = std::move(valueId);
  emplace<StyledLabel>(std::move(description), 12.f, StyledLabel::Tone::Muted).wordWrap = true;
}
void MetricCard::setValue(std::string text) { m_valueLabel->setText(std::move(text)); }
std::string MetricCard::valueText() const { return m_valueLabel->accessibleName; }
void MetricCard::paint(Painter &p, UiContext &c) { paintCard(p, c, bounds); }

FlexBox &addFormRow(FlexBox &parent, std::string labelText,
                    std::unique_ptr<Widget> control, float labelWidth) {
  auto &row = parent.emplace<FlexBox>(Direction::Row, 8.f);
  row.align = Align::Center;
  auto &label = row.emplace<Label>(std::move(labelText), 13.f, true);
  label.preferred.width = labelWidth;
  label.flexShrink = 0;
  if (control) {
    control->flexGrow = 1;
    row.add(std::move(control));
  }
  return row;
}
} // namespace CyberSnapper::Gui
