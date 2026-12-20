#include "gui/Theme.h"

namespace CyberSnapper::Gui {

nuski::ThemeTokens makeCyberSnapperTheme(bool) { return nuski::themeTokens(nuski::Theme::Midnight); }
bool isDarkThemeRequested() { return false; }
std::optional<nuski::gfx::FontFace> loadUiFont() { return std::nullopt; }
std::optional<nuski::gfx::FontFace> loadMonospaceFont() { return std::nullopt; }
std::optional<nuski::gfx::Image> loadEmbeddedLogo() { return std::nullopt; }
nuski::Color parseHexColor(std::string_view, nuski::Color fallback) { return fallback; }
bool isValidHexColor(std::string_view) { return false; }

SelectBox::SelectBox(std::vector<Option> options, std::size_t selected)
    : nuski::ui::Widget(nuski::ui::SemanticRole::ComboBox), m_options(std::move(options)),
      m_current(selected) {}
void SelectBox::setOptions(std::vector<Option> options, std::size_t selected, bool) {
  m_options = std::move(options);
  m_current = selected;
  syncValueText();
}
void SelectBox::addOption(std::string label, std::string data, std::optional<nuski::Color> swatch) {
  m_options.push_back({std::move(label), std::move(data), swatch});
  syncValueText();
}
void SelectBox::clearOptions() { m_options.clear(); m_current = 0; syncValueText(); }
std::string SelectBox::currentLabel() const { return {}; }
std::string SelectBox::currentData() const { return {}; }
std::string SelectBox::itemData(std::size_t) const { return {}; }
std::string SelectBox::itemLabel(std::size_t) const { return {}; }
std::optional<std::size_t> SelectBox::findData(std::string_view) const { return std::nullopt; }
bool SelectBox::selectIndex(std::size_t, bool) { return false; }
bool SelectBox::selectData(std::string_view, bool) { return false; }
bool SelectBox::openPopup(nuski::ui::UiContext &) { return false; }
nuski::window::CursorShape SelectBox::cursorShape() const { return nuski::window::CursorShape::Pointer; }
nuski::ui::SizeF SelectBox::measure(float, float) { return sized({120.f, 34.f}); }
void SelectBox::paint(nuski::ui::Painter &, nuski::ui::UiContext &) {}
bool SelectBox::onPointer(const nuski::ui::PointerButtonEvent &, nuski::ui::UiContext &) { return false; }
bool SelectBox::onKey(const nuski::ui::KeyEvent &, nuski::ui::UiContext &) { return false; }
void SelectBox::syncValueText() {}

HelperBanner::HelperBanner(std::string text) : nuski::ui::Label(std::move(text), 13.f, false) {}
void HelperBanner::setText(std::string text) { accessibleName = std::move(text); }
nuski::ui::SizeF HelperBanner::measure(float w, float h) { return Label::measure(w, h); }
void HelperBanner::paint(nuski::ui::Painter &p, nuski::ui::UiContext &c) { Label::paint(p, c); }

StyledLabel::StyledLabel(std::string text, float size, Tone t)
    : nuski::ui::Label(std::move(text), size, t == Tone::Secondary), tone(t) {}
void StyledLabel::setText(std::string text) { accessibleName = std::move(text); }
void StyledLabel::setTone(Tone nextTone) { tone = nextTone; }
void StyledLabel::paint(nuski::ui::Painter &p, nuski::ui::UiContext &c) { Label::paint(p, c); }

CardBox::CardBox(std::string title)
    : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f),
      body(emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Column, 6.f)) {
  accessibleName = std::move(title);
}
void CardBox::paint(nuski::ui::Painter &, nuski::ui::UiContext &) {}

MetricCard::MetricCard(std::string title, std::string, std::string)
    : nuski::ui::FlexBox(nuski::ui::Direction::Column, 4.f, 10.f) {
  accessibleName = std::move(title);
}
void MetricCard::setValue(std::string) {}
std::string MetricCard::valueText() const { return {}; }
void MetricCard::paint(nuski::ui::Painter &, nuski::ui::UiContext &) {}

nuski::ui::FlexBox &addFormRow(nuski::ui::FlexBox &parent, std::string labelText,
                               std::unique_ptr<nuski::ui::Widget> control, float) {
  auto &row = parent.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
  row.emplace<nuski::ui::Label>(std::move(labelText), 13.f, true);
  if (control) row.add(std::move(control));
  return row;
}

} // namespace CyberSnapper::Gui
