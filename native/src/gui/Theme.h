#pragma once

#include <nuski/core/signal.h>
#include <nuski/core/theme.h>
#include <nuski/gfx/font.h>
#include <nuski/gfx/image.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/layout.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace CyberSnapper::Gui {

// Builds the CyberSnapper ThemeTokens.
// When forceDark is true or CYBERSNAPPER_UI_THEME=dark (case-insensitive),
// returns the signature CyberSnapper dark palette (#101827 window, #09111f sunken,
// #162238 surface, #223149 raised, #e8f5ff text, #8fa5b8 muted, #19bce8 accent,
// #04111b onAccent, #c63c4f danger). Otherwise adapts to window::querySystemTheme().
nuski::ThemeTokens makeCyberSnapperTheme(bool forceDark = false);
bool isDarkThemeRequested();

// Loads a usable UI sans font and optional monospace font from system fonts.
std::optional<nuski::gfx::FontFace> loadUiFont();
std::optional<nuski::gfx::FontFace> loadMonospaceFont();

// Decodes the embedded CyberSnapper PNG icon asset.
std::optional<nuski::gfx::Image> loadEmbeddedLogo();

// Parses a #RRGGBB hex color string; returns fallback if invalid.
nuski::Color parseHexColor(std::string_view hex, nuski::Color fallback);
bool isValidHexColor(std::string_view hex);

// Reusable dropdown widget replacing QComboBox with mutable options,
// opaque string data values, and optional leading color swatches.
class SelectBox final : public nuski::ui::Widget {
public:
  struct Option {
    std::string label;
    std::string data;
    std::optional<nuski::Color> swatch;
  };

  explicit SelectBox(std::vector<Option> options = {}, std::size_t selected = 0);

  void setOptions(std::vector<Option> options, std::size_t selected = 0, bool emitSignal = false);
  void addOption(std::string label, std::string data,
                 std::optional<nuski::Color> swatch = std::nullopt);
  void clearOptions();

  std::size_t count() const noexcept { return m_options.size(); }
  std::size_t currentIndex() const noexcept { return m_current; }
  std::string currentLabel() const;
  std::string currentData() const;
  std::string itemData(std::size_t index) const;
  std::string itemLabel(std::size_t index) const;
  std::optional<std::size_t> findData(std::string_view data) const;

  bool selectIndex(std::size_t index, bool emitSignal = true);
  bool selectData(std::string_view data, bool emitSignal = false);
  bool openPopup(nuski::ui::UiContext &ctx);

  nuski::Signal<std::size_t> changed;

  nuski::window::CursorShape cursorShape() const override;
  nuski::ui::SizeF measure(float availW, float availH) override;
  void paint(nuski::ui::Painter &p, nuski::ui::UiContext &c) override;
  bool onPointer(const nuski::ui::PointerButtonEvent &e, nuski::ui::UiContext &c) override;
  bool onKey(const nuski::ui::KeyEvent &e, nuski::ui::UiContext &c) override;

private:
  void syncValueText();
  std::vector<Option> m_options;
  std::size_t m_current = 0;
};

// Styled helper text callout (surfaceSunken background + 3px left accent strip).
class HelperBanner final : public nuski::ui::Label {
public:
  explicit HelperBanner(std::string text = {});

  void setText(std::string text);

  nuski::ui::SizeF measure(float availW, float availH) override;
  void paint(nuski::ui::Painter &p, nuski::ui::UiContext &c) override;
};

// Label with selectable semantic color tone (Accent, Danger, Muted, Secondary, Normal).
class StyledLabel final : public nuski::ui::Label {
public:
  enum class Tone { Normal, Secondary, Accent, Danger, Warning, Muted };

  explicit StyledLabel(std::string text = {}, float size = 14.f, Tone tone = Tone::Normal);

  Tone tone = Tone::Normal;
  void setText(std::string text);
  void setTone(Tone nextTone);

  void paint(nuski::ui::Painter &p, nuski::ui::UiContext &c) override;
};

// Bordered card panel with optional title header and inner vertical body FlexBox.
class CardBox final : public nuski::ui::FlexBox {
public:
  explicit CardBox(std::string title = {});

  nuski::ui::Label *titleLabel = nullptr;
  nuski::ui::FlexBox &body;

  void paint(nuski::ui::Painter &p, nuski::ui::UiContext &c) override;
};

// Dashboard KPI card (title, 24px accent metric value, muted helper subtitle).
class MetricCard final : public nuski::ui::FlexBox {
public:
  MetricCard(std::string title, std::string description, std::string valueId = {});

  void setValue(std::string text);
  std::string valueText() const;

  void paint(nuski::ui::Painter &p, nuski::ui::UiContext &c) override;

private:
  StyledLabel *m_valueLabel = nullptr;
};

// Helper to append a horizontal form row (fixed-width label + expanding control).
nuski::ui::FlexBox &addFormRow(nuski::ui::FlexBox &parent, std::string labelText,
                               std::unique_ptr<nuski::ui::Widget> control,
                               float labelWidth = 150.f);

} // namespace CyberSnapper::Gui
