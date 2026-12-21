#include "gui/dialogs/Dialogs.h"

#include "core/PlatformUtil.h"

#include <nuski/ui/rich_controls.h>
#include <nuski/ui/scroll_area.h>

#include <algorithm>
#include <array>

namespace CyberSnapper::Gui {
using namespace nuski::ui;
namespace {
void addCloseButton(ModalDialog &dialog, std::string label = "OK") {
  auto &button = dialog.buttonBar.emplace<Button>(std::move(label), ButtonVariant::Primary);
  button.keep(button.clicked.connect(nuski::WeakRef(dialog), &ModalDialog::accept));
}

void addCancelButton(ModalDialog &dialog) {
  auto &button = dialog.buttonBar.emplace<Button>("Cancel", ButtonVariant::Ghost);
  button.keep(button.clicked.connect(nuski::WeakRef(dialog), &ModalDialog::reject));
}

class ToolbarCustomizerDialog final : public ModalDialog {
public:
  explicit ToolbarCustomizerDialog(AppHost &host)
      : ModalDialog("Customize Toolbar"), m_order(host.state().toolbarOrder()) {
    semanticId = "toolbarCustomizer";
    preferred = {540, 540};
    auto &scroll = body.emplace<ScrollArea>();
    scroll.flexGrow = 1;
    auto &list = scroll.emplace<FlexBox>(Direction::Column, 4);
    for (std::size_t i = 0; i < m_order.size(); ++i) {
      auto &row = list.emplace<FlexBox>(Direction::Row, 6);
      row.semanticId = "toolbarCustomizer/row/" + std::to_string(i);
      row.align = Align::Center;
      row.flexShrink = 0;
      auto &show = row.emplace<CheckBox>("Show");
      m_checks.push_back(&show);
      auto &name = row.emplace<Label>();
      name.flexGrow = 1;
      m_names.push_back(&name);
      auto &up = row.emplace<Button>("Move Up");
      auto &down = row.emplace<Button>("Move Down");
      up.states.enabled = i > 0;
      down.states.enabled = i + 1 < m_order.size();
      up.keep(up.clicked.connect([this, i] { if (i) move(i, i - 1); }));
      down.keep(down.clicked.connect([this, i] { if (i + 1 < m_order.size()) move(i, i + 1); }));
    }
    fill(host.state().toolbarPinned());
    auto &reset = buttonBar.emplace<Button>("Restore Defaults");
    reset.keep(reset.clicked.connect([this] {
      m_order = AppState::defaultToolbarOrder();
      fill(AppState::defaultToolbarPinned());
    }));
    buttonBar.emplace<Widget>().flexGrow = 1;
    addCancelButton(*this);
    addCloseButton(*this, "Save");
    keep(finished.connect([this, &host](bool accepted) {
      if (!accepted) return;
      std::vector<std::string> pinned;
      for (std::size_t i = 0; i < m_order.size(); ++i)
        if (m_checks[i]->states.checked) pinned.push_back(m_order[i]);
      host.state().setToolbarPreferences(m_order, pinned);
      host.applyToolbarPreferences();
    }));
  }

private:
  void fill(const std::vector<std::string> &pinned) {
    for (std::size_t i = 0; i < m_order.size(); ++i) {
      m_names[i]->accessibleName = humanizeToken(m_order[i]);
      m_checks[i]->tooltip = "Show " + m_names[i]->accessibleName + " on the toolbar";
      m_checks[i]->setChecked(std::ranges::find(pinned, m_order[i]) != pinned.end());
    }
  }

  void move(std::size_t i, std::size_t j) {
    std::swap(m_order[i], m_order[j]);
    std::swap(m_names[i]->accessibleName, m_names[j]->accessibleName);
    std::swap(m_checks[i]->tooltip, m_checks[j]->tooltip);
    const bool checked = m_checks[i]->states.checked;
    m_checks[i]->setChecked(m_checks[j]->states.checked);
    m_checks[j]->setChecked(checked);
  }

  std::vector<std::string> m_order;
  std::vector<CheckBox *> m_checks;
  std::vector<Label *> m_names;
};

class FirstRunDialog final : public ModalDialog {
public:
  explicit FirstRunDialog(AppHost &host) : ModalDialog("Welcome to CyberSnapper") {
    semanticId = "firstRun";
    preferred = {500, 280};
    m_title = &body.emplace<StyledLabel>("", 16, StyledLabel::Tone::Accent);
    m_info = &body.emplace<HelperBanner>();
    m_back = &buttonBar.emplace<Button>("Back", ButtonVariant::Ghost);
    m_next = &buttonBar.emplace<Button>("Next", ButtonVariant::Primary);
    m_back->keep(m_back->clicked.connect([this] { if (m_step) { --m_step; update(); } }));
    m_next->keep(m_next->clicked.connect([this] { advance(); }));
    keep(finished.connect([&host](bool accepted) {
      if (!accepted) return;
      auto &settings = host.state().settings;
      settings.setBool("onboarding/completed", true);
      settings.sync();
      host.navigateToTab(1);
    }));
    update();
  }

  bool onKey(const KeyEvent &e, UiContext &ctx) override {
    if (!e.pressed || e.repeat) return false;
    if (e.key != Key::Return) return ModalDialog::onKey(e, ctx);
    advance();
    return true;
  }

private:
  void advance() {
    if (m_step == 2) return accept();
    ++m_step;
    update();
  }

  void update() {
    static constexpr std::array titles{"1 of 3 · Your local project", "2 of 3 · Choose a browser",
                                       "3 of 3 · Capture and review"};
    static constexpr std::array notes{
        "CyberSnapper saves screenshots and profiles in a project folder on this computer. Use File to create or open another project.",
        "Open Settings to verify Chromium or install Firefox and WebKit. Each selected browser adds its own screenshots.",
        "Paste one URL per line in Capture, choose viewports and formats, then select Start Capture. Open History to find your files or Review to compare them with baselines."};
    m_title->setText(titles[m_step]);
    m_info->setText(notes[m_step]);
    m_back->states.enabled = m_step > 0;
    m_next->accessibleName = m_step == 2 ? "Get Started" : "Next";
  }

  int m_step = 0;
  StyledLabel *m_title;
  HelperBanner *m_info;
  Button *m_back, *m_next;
};
} // namespace

std::unique_ptr<ModalDialog> createToolbarCustomizerDialog(AppHost &host) {
  return std::make_unique<ToolbarCustomizerDialog>(host);
}

std::unique_ptr<ModalDialog> createFirstRunDialog(AppHost &host) {
  return std::make_unique<FirstRunDialog>(host);
}

std::unique_ptr<ModalDialog> createAboutDialog(AppHost &) {
  auto dialog = std::make_unique<ModalDialog>("About CyberSnapper");
  dialog->semanticId = "aboutDialog";
  dialog->preferred.width = 540;
  auto &body = dialog->body;
  body.emplace<StyledLabel>("CyberSnapper " CYBERSNAPPER_VERSION, 18, StyledLabel::Tone::Accent);
  body.emplace<Label>("A native C++20 desktop app built with Nuski. A local agent manages projects, "
                      "jobs and schedules. A private worker renders websites and creates portfolio images.").wordWrap = true;
  TextSpan link;
  link.text = "CyberSnapper on GitHub";
  link.underline = true;
  link.onClick = [] { Platform::openDesktopUrl("https://github.com/Alex9001/CyberSnapper"); };
  body.emplace<RichText>(std::vector<TextSpan>{link});
  body.emplace<Divider>();
  body.emplace<Label>("GNU General Public License v3 (GPL-3.0-only)");
  body.emplace<Label>("Nuski (GPL-3.0-only OR LicenseRef-Nuski-Commercial)\n"
                      "Unicode Character Database (Unicode-3.0)\n"
                      "SQLite3 · libcurl · cpp-httplib · Playwright · Sharp", 13, true).wordWrap = true;
  addCloseButton(*dialog, "Close");
  return dialog;
}

std::unique_ptr<ModalDialog> createTextInputDialog(std::string title, std::string prompt,
    std::string initial, bool multiline, std::function<void(const std::string &)> onAccepted) {
  auto dialog = std::make_unique<ModalDialog>(std::move(title));
  dialog->semanticId = "textInputDialog";
  dialog->preferred.width = 480;
  dialog->body.emplace<Label>(prompt).wordWrap = true;
  LineEdit &field = multiline ? dialog->body.emplace<TextEdit>(std::move(initial))
                              : dialog->body.emplace<LineEdit>(std::move(initial));
  field.accessibleName = std::move(prompt);
  field.semanticId = "textInputDialog/input";
  dialog->initialFocus = nuski::WeakRef<Widget>(field);
  if (multiline) field.preferred.height = 180;
  else field.keep(field.enterPressed.connect(nuski::WeakRef(*dialog), &ModalDialog::accept));
  field.keep(field.escapePressed.connect(nuski::WeakRef(*dialog), &ModalDialog::reject));
  addCancelButton(*dialog);
  addCloseButton(*dialog);
  dialog->keep(dialog->finished.connect([edit = nuski::WeakRef(field), fn = std::move(onAccepted)](bool ok) {
    if (ok && fn) edit.invoke([&](LineEdit &input) { fn(input.text()); });
  }));
  return dialog;
}

std::unique_ptr<ModalDialog> createMessageDialog(std::string title, std::string message) {
  auto dialog = std::make_unique<ModalDialog>(std::move(title));
  dialog->semanticId = "messageDialog";
  dialog->preferred.width = 460;
  dialog->body.emplace<Label>(std::move(message)).wordWrap = true;
  addCloseButton(*dialog);
  return dialog;
}
} // namespace CyberSnapper::Gui
