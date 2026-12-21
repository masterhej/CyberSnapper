#include "gui/dialogs/Dialogs.h"

#include "core/PlatformUtil.h"

#include <nuski/ui/rich_controls.h>
#include <nuski/ui/scroll_area.h>

#include <algorithm>
#include <type_traits>

namespace CyberSnapper::Gui {
using namespace nuski::ui;

namespace {
class ViewportEditor final : public FlexBox {
public:
  ViewportEditor(std::vector<Viewport> &items, std::function<void()> changed)
      : FlexBox(Direction::Column, 8.f), m_items(items), m_changed(std::move(changed)),
        m_rows(emplace<FlexBox>(Direction::Column, 8.f)) {
    auto &actions = emplace<FlexBox>(Direction::Row, 8.f);
    m_add = &actions.emplace<Button>("Add Viewport…");
    m_remove = &actions.emplace<Button>("Remove Selected", ButtonVariant::Ghost);
    m_add->keep(m_add->clicked.connect([this] {
      if (m_items.size() >= 100) return;
      const auto index = m_items.size();
      m_items.push_back({newId(), "Viewport " + std::to_string(index + 1), 1280, 800});
      addRow(index);
      select(index);
      m_changed();
    }));
    m_remove->keep(m_remove->clicked.connect([this] {
      if (m_items.size() <= 1 || m_selected >= m_items.size()) return;
      m_items.erase(m_items.begin() + m_selected);
      rebuild();
      m_changed();
    }));
    rebuild();
  }

  void rebuild() {
    if (auto *ctx = contextPtr()) {
      for (const auto &child : m_rows.children())
        if (child->visible) ctx->destroyLater(*child);
    } else {
      while (!m_rows.children().empty()) m_rows.take(*m_rows.children().back());
    }
    m_buttons.clear();
    if (m_items.empty()) m_items.push_back({newId(), "Desktop"});
    for (std::size_t i = 0; i < m_items.size(); ++i) addRow(i);
    select(m_selected);
  }

private:
  void select(std::size_t index) {
    m_selected = m_items.empty() ? 0 : std::min(index, m_items.size() - 1);
    m_remove->states.enabled = m_items.size() > 1;
    m_add->states.enabled = m_items.size() < 100;
    for (std::size_t i = 0; i < m_buttons.size(); ++i) {
      m_buttons[i]->states.selected = i == m_selected;
      m_buttons[i]->variant = i == m_selected ? ButtonVariant::Primary : ButtonVariant::Ghost;
    }
  }

  void addRow(std::size_t index) {
    auto &item = m_items[index];
    auto &group = m_rows.emplace<FlexBox>(Direction::Column, 3.f);
    auto &row = group.emplace<FlexBox>(Direction::Row, 6.f);
    row.align = Align::Center;
    auto &number = row.emplace<Button>(std::to_string(index + 1));
    number.tooltip = "Select viewport";
    number.flexShrink = 0;
    m_buttons.push_back(&number);
    // destroyLater hides the old group before its callbacks are disconnected.
    number.keep(number.clicked.connect([this, index, &group] {
      if (group.visible) select(index);
    }));
    auto edit = [this, index, &group](auto field, auto value) {
      if (!group.visible || index >= m_items.size()) return;
      if (index != m_selected) select(index);
      m_items[index].*field = value;
      m_changed();
    };
    auto &use = row.emplace<CheckBox>("Use", item.enabled);
    use.flexShrink = 0;
    use.keep(use.toggled.connect([edit](bool v) { edit(&Viewport::enabled, v); }));
    auto &name = row.emplace<LineEdit>(item.name);
    name.accessibleName = name.placeholder = "Name";
    name.flexGrow = 1;
    name.keep(name.changed.connect([edit](const std::string &v) { edit(&Viewport::name, v); }));
    auto &mobile = row.emplace<CheckBox>("Mobile", item.mobile);
    mobile.flexShrink = 0;
    mobile.keep(mobile.toggled.connect([edit](bool v) { edit(&Viewport::mobile, v); }));

    auto &sizes = group.emplace<FlexBox>(Direction::Row, 6.f);
    auto dimension = [&](const std::string &label, auto field, bool ratio = false) {
      auto &column = sizes.emplace<FlexBox>(Direction::Column, 2.f);
      column.flexGrow = 1;
      column.emplace<Label>(label, 12.f, true);
      auto &spin = column.emplace<SpinBox>(ratio ? 0.5 : 64, ratio ? 4 : 16384,
                                         item.*field, ratio ? 0.25 : 1, ratio ? 2 : 0);
      spin.accessibleName = label;
      spin.keep(spin.valueChanged.connect([edit, field](double v) { edit(field, v); }));
    };
    dimension("Width", &Viewport::width);
    dimension("Height", &Viewport::height);
    dimension("Pixel ratio", &Viewport::deviceScaleFactor, true);
  }

  std::vector<Viewport> &m_items;
  std::function<void()> m_changed;
  FlexBox &m_rows;
  Button *m_add = nullptr;
  Button *m_remove = nullptr;
  std::vector<Button *> m_buttons;
  std::size_t m_selected = 0;
};
} // namespace

// The capture page and profile dialog edit the same viewport and scene models.
namespace ProfileFields {
std::function<void()> addViewportEditor(FlexBox &parent, std::vector<Viewport> &items,
                                        std::function<void()> changed) {
  auto &editor = parent.emplace<ViewportEditor>(items, std::move(changed));
  return [&editor] { editor.rebuild(); };
}

std::vector<SelectBox::Option> sceneOptions(const std::string &color) {
  return {{"Off", "off", {}}, {"Clean", "clean", nuski::Color{238, 243, 250}},
          {"Aurora", "aurora", nuski::Color{109, 91, 208}},
          {"Sunset", "sunset", nuski::Color{238, 106, 92}},
          {"Midnight", "midnight", nuski::Color{17, 27, 58}},
          {"Graphite", "graphite", nuski::Color{52, 58, 67}},
          {"Custom solid", "customSolid", parseHexColor(color, {11, 18, 32})}};
}
} // namespace ProfileFields

namespace {
std::string profileName(const std::string &name) {
  const auto trimmed = Platform::trim(name);
  return trimmed.empty() ? "Default" : trimmed;
}

class ProfileManager final : public ModalDialog {
public:
  ProfileManager(AppHost &host, CaptureProfile profile, std::string tab, bool tight,
                 std::function<void()> saved)
      : ModalDialog("Manage Profile — " + profile.name),
        m_host(host), m_project(host.state().projectId),
        m_profile(std::move(profile)), m_saved(std::move(saved)) {
    preferred = tight ? SizeF{780, 520} : SizeF{880, 680};
    if (tight) minSize = maxSize = preferred;
    heading.flexShrink = buttonBar.flexShrink = 0;
    auto &tabs = body.emplace<TabBar>();
    tabs.flexShrink = 0;
    tabs.gap = 2;
    auto &stack = body.emplace<StackBox>();
    stack.flexGrow = 1;
    auto page = [&](const std::string &key, const std::string &title) -> FlexBox & {
      tabs.addTab(key, title).flexShrink = 1;
      auto &scroll = stack.emplace<ScrollArea>();
      return scroll.emplace<FlexBox>(Direction::Column, 7.f, 3.f);
    };

    auto &general = page("general", "General");
    auto &name = text(general, "Profile name", m_profile.name);
    choice(general, "Capture mode", m_profile.captureMode,
           {{"Full page", "fullPage"}, {"Viewport", "viewport"}, {"Element", "element"}});
    text(general, "Element selector", m_profile.elementSelector);
    choice(general, "Website theme", m_profile.colorScheme,
           {{"Light", "light"}, {"Dark", "dark"}, {"Both", "both"}});
    text(general, "File naming template", m_profile.namingTemplate);
    choice(general, "Existing files", m_profile.collisionPolicy,
           {{"Save a version", "version"}, {"Overwrite", "overwrite"}, {"Skip", "skip"}});
    ProfileFields::addViewportEditor(page("viewports", "Viewports"), m_profile.viewports, [] {});
    auto &output = page("output", "Browsers & Output");
    checks(output, "Browsers", m_profile.engines,
           {{"Chromium", "chromium"}, {"Firefox", "firefox"}, {"WebKit", "webkit"}});
    checks(output, "Formats", m_profile.formats,
           {{"PNG", "png"}, {"WebP", "webp"}, {"AVIF", "avif"}, {"PDF", "pdf"}});
    number(output, "WebP quality", m_profile.webpQuality, 1, 100);
    number(output, "AVIF quality", m_profile.avifQuality, 1, 100);
    text(output, "PDF format", m_profile.pdfFormat);
    text(output, "PDF margin", m_profile.pdfMargin);
    toggle(output, "Landscape PDF", m_profile.pdfLandscape);
    presentation(page("presentation", "Presentation"));
    preparation(page("pagepreparation", "Page Preparation"));
    auto &comparison = page("comparison", "Comparison");
    toggle(comparison, "Compare future captures with a saved baseline", m_profile.comparisonEnabled);
    number(comparison, "Pixel sensitivity (%)", m_profile.pixelThreshold, 0, 100, 100);
    number(comparison, "Allowed difference (%)", m_profile.mismatchThreshold, 0, 100, 100);
    list(comparison, "Hide dynamic elements", m_profile.comparisonIgnoreSelectors);

    tabs.keep(tabs.changed.connect([&stack, &tabs](const std::string &) {
      stack.active = tabs.currentIndex();
    }));
    tab = Platform::toLowerAscii(Platform::replaceAll(tab, " ", ""));
    if (tab == "preparation") tab = "pagepreparation";
    tabs.selectKey(tight ? "presentation" : tab);
    stack.active = tabs.currentIndex();
    if (!tight && stack.active == 0) initialFocus = nuski::WeakRef<Widget>(name);

    m_error = &body.emplace<StyledLabel>("", 13.f, StyledLabel::Tone::Danger);
    m_error->visible = false;
    m_error->flexShrink = 0;
    m_error->wordWrap = true;
    auto &remove = buttonBar.emplace<Button>("Delete", ButtonVariant::Danger);
    remove.states.enabled = m_profile.id != "default";
    remove.keep(remove.clicked.connect([this] {
      if (m_profile.id == "default") return;
      m_host.showConfirm("Delete profile", "Delete “" + m_profile.name + "”?", "Delete",
          [weak = nuski::WeakRef(*this)] {
            weak.invoke([](ProfileManager &self) { self.persist({}, true); });
          }, true);
    }));
    auto &duplicate = buttonBar.emplace<Button>("Duplicate");
    duplicate.keep(duplicate.clicked.connect([this] {
      m_host.showTextInput("Duplicate profile", "Profile name", profileName(m_profile.name) + " copy",
          [weak = nuski::WeakRef(*this)](const std::string &name) {
            weak.invoke([&](ProfileManager &self) {
              auto copy = self.m_profile;
              copy.id = newId();
              copy.name = profileName(name);
              self.persist(copy);
            });
          });
    }));
    buttonBar.emplace<Widget>().flexGrow = 1;
    auto &cancel = buttonBar.emplace<Button>("Cancel", ButtonVariant::Ghost);
    cancel.keep(cancel.clicked.connect([this] { reject(); }));
    auto &save = buttonBar.emplace<Button>("Save", ButtonVariant::Primary);
    save.keep(save.clicked.connect([this] { persist(m_profile); }));
    m_filling = false;
  }

  bool onKey(const KeyEvent &event, UiContext &ctx) override {
    if (event.key != Key::Return) return ModalDialog::onKey(event, ctx);
    persist(m_profile);
    return true;
  }

private:
  using Options = std::vector<std::pair<std::string, std::string>>;

  template<class T, class... Args>
  T &field(FlexBox &parent, const std::string &label, Args&&... args) {
    auto control = std::make_unique<T>(std::forward<Args>(args)...);
    auto &result = *control;
    result.accessibleName = label;
    result.flexGrow = 1;
    addFormRow(parent, label, std::move(control), 192.f);
    return result;
  }

  LineEdit &text(FlexBox &parent, const std::string &label, std::string &value) {
    auto &edit = field<LineEdit>(parent, label, value);
    edit.keep(edit.changed.connect([this, &value](const std::string &v) {
      if (!m_filling) value = v;
    }));
    return edit;
  }

  void list(FlexBox &parent, const std::string &label, std::vector<std::string> &items) {
    auto &edit = field<LineEdit>(parent, label, Platform::join(items, ", "));
    edit.placeholder = "Comma-separated values";
    edit.keep(edit.changed.connect([this, &items](const std::string &v) {
      if (!m_filling) items = parseCommaList(v);
    }));
  }

  template<class T>
  void number(FlexBox &parent, const std::string &label, T &value, double min, double max, int scale = 1) {
    const bool decimal = std::is_floating_point_v<T>;
    auto &spin = field<SpinBox>(parent, label, min, max, value * scale, decimal ? .1 : 1, decimal ? 2 : 0);
    spin.keep(spin.valueChanged.connect([this, &value, scale](double v) {
      if (!m_filling) value = static_cast<T>(v / scale);
    }));
  }

  CheckBox &toggle(FlexBox &parent, const std::string &label, bool &value) {
    auto &check = parent.emplace<CheckBox>(label, value);
    check.keep(check.toggled.connect([this, &value](bool v) {
      if (!m_filling) value = v;
    }));
    return check;
  }

  void checks(FlexBox &parent, const std::string &label, std::vector<std::string> &items,
              const Options &options) {
    parent.emplace<Label>(label, 14.f, true);
    auto &row = parent.emplace<FlexBox>(Direction::Row, 14.f);
    for (const auto &[caption, key] : options) {
      auto &check = row.emplace<CheckBox>(caption, std::ranges::find(items, key) != items.end());
      check.keep(check.toggled.connect([this, &items, key](bool v) {
        if (m_filling) return;
        if (!v) std::erase(items, key);
        else if (std::ranges::find(items, key) == items.end()) items.push_back(key);
      }));
    }
  }

  SelectBox &choice(FlexBox &parent, const std::string &label, std::string &value,
                    const Options &options) {
    auto &select = field<SelectBox>(parent, label);
    for (const auto &[caption, key] : options) select.addOption(caption, key);
    select.selectData(value);
    select.keep(select.changed.connect([this, &value, &select](std::size_t) {
      if (m_filling) return;
      value = select.currentData();
      updateSummary();
    }));
    return select;
  }

  void presentation(FlexBox &parent) {
    auto &p = m_profile.presentation;
    m_scene = &field<SelectBox>(parent, "Portfolio style", ProfileFields::sceneOptions(p.solidColor));
    m_scene->selectData(p.enabled ? p.scene : "off");
    m_scene->keep(m_scene->changed.connect([this](std::size_t) {
      if (m_filling) return;
      auto &settings = m_profile.presentation;
      settings.enabled = m_scene->currentData() != "off";
      if (settings.enabled) settings.scene = m_scene->currentData();
      updateSummary();
    }));
    m_color = &field<LineEdit>(parent, "Custom color", p.solidColor);
    m_color->placeholder = "#RRGGBB";
    m_color->keep(m_color->changed.connect([this](const std::string &value) {
      if (m_filling) return;
      m_profile.presentation.solidColor = value;
      m_filling = true;
      m_scene->setOptions(ProfileFields::sceneOptions(value), m_scene->currentIndex());
      m_filling = false;
      updateSummary();
    }));
    m_frame = &choice(parent, "Frame", p.frame,
        {{"Automatic", "auto"}, {"None", "none"}, {"Rounded card", "roundedCard"},
         {"Light browser", "lightBrowser"}, {"Dark browser", "darkBrowser"},
         {"Light tablet", "lightTablet"}, {"Dark tablet", "darkTablet"},
         {"Light phone", "lightPhone"}, {"Dark phone", "darkPhone"}});
    m_aspect = &choice(parent, "Aspect ratio", p.aspect,
        {{"Automatic", "auto"}, {"16:9", "16:9"}, {"4:3", "4:3"}, {"Square", "square"}});
    m_padding = &choice(parent, "Padding", p.padding,
        {{"Compact", "compact"}, {"Balanced", "balanced"}, {"Generous", "generous"}});
    m_shadow = &choice(parent, "Shadow", p.shadow, {{"None", "none"}, {"Soft", "soft"}, {"Strong", "strong"}});
    m_summary = &parent.emplace<HelperBanner>();
    updateSummary();
  }

  void updateSummary() {
    const auto &p = m_profile.presentation;
    m_color->states.enabled = p.enabled && p.scene == "customSolid";
    if (!p.enabled) return m_summary->setText("Only original screenshots will be saved.");
    if (p.scene == "customSolid" && !isValidHexColor(p.solidColor))
      return m_summary->setText("Enter a custom color in #RRGGBB format.");
    const auto scene = p.scene == "customSolid" ? p.solidColor : m_scene->currentLabel();
    m_summary->setText("Portfolio copy · " + scene + " · " + m_frame->currentLabel() + " frame · " +
                       m_aspect->currentLabel() + " · " + m_padding->currentLabel() + " padding · " +
                       m_shadow->currentLabel() + " shadow");
  }

  void preparation(FlexBox &parent) {
    number(parent, "After load (s)", m_profile.initialDelay, 0, 300);
    number(parent, "After scroll (s)", m_profile.scrollDelay, 0, 300);
    number(parent, "Before capture (s)", m_profile.finalDelay, 0, 300);
    number(parent, "Parallel pages", m_profile.concurrency, 1, 10);
    auto &row = parent.emplace<FlexBox>(Direction::Row, 12.f);
    m_blockingEnabled = &toggle(row, "Remove cookie banners", m_profile.contentBlocking.enabled);
    auto &configure = row.emplace<Button>("Configure…");
    configure.keep(configure.clicked.connect([this] {
      m_host.openContentBlockingDialog(jsonObj(toJson(m_profile), "contentBlocking"),
          [weak = nuski::WeakRef(*this)](const JsonObj &settings) {
            weak.invoke([&](ProfileManager &self) {
              self.m_profile.contentBlocking = profileFromJson({{"contentBlocking", settings}}).contentBlocking;
              self.m_filling = true;
              self.m_blockingEnabled->setChecked(self.m_profile.contentBlocking.enabled);
              self.m_filling = false;
              self.m_host.requestRepaint();
            });
          });
    }));
    text(parent, "Wait for element", m_profile.waitForSelector);
    list(parent, "Hide elements", m_profile.hideSelectors);
    list(parent, "Blocklist", m_profile.blocklist);
    toggle(parent, "Strip whitespace", m_profile.stripWhitespace);
    number(parent, "Navigation timeout (s)", m_profile.navigationTimeoutSeconds, 1, 600);
    number(parent, "Selector timeout (s)", m_profile.selectorTimeoutSeconds, 1, 300);
    number(parent, "Max scroll time (s)", m_profile.maxScrollSeconds, 5, 1800);
    number(parent, "Max page height (px)", m_profile.maxPageHeight, 1000, 1000000);
  }

  void error(const std::string &message) {
    body.states.enabled = buttonBar.states.enabled = true;
    m_error->setText(message);
    m_error->visible = true;
    m_host.requestRepaint();
  }

  void persist(const CaptureProfile &profile, bool remove = false) {
    if (!buttonBar.states.enabled) return;
    if (m_host.state().projectId != m_project) return error("The active project changed. Reopen this profile.");
    if (!remove) {
      if (Platform::trim(profile.name).empty()) return error("Enter a profile name.");
      if (profile.engines.empty() || profile.formats.empty() ||
          !std::ranges::any_of(profile.viewports, &Viewport::enabled))
        return error("Select a viewport, browser and output format.");
      const auto &p = profile.presentation;
      if (p.enabled && p.scene == "customSolid" && !isValidHexColor(p.solidColor))
        return error("Enter a custom color in #RRGGBB format.");
    }
    JsonObj params{{"projectId", m_project}};
    if (remove) params["profileId"] = m_profile.id;
    else params["profile"] = toJson(profile);
    m_error->setText({});
    m_error->visible = false;
    body.states.enabled = buttonBar.states.enabled = false;
    const nuski::WeakRef weak(*this);
    m_host.agent().call(remove ? "profile.remove" : "profile.save", params,
        [weak, id = remove ? std::string("default") : profile.id](const JsonObj &result) {
          weak.invoke([&](ProfileManager &self) {
            self.m_host.requestRepaint();
            auto &state = self.m_host.state();
            if (state.projectId != self.m_project) return self.reject();
            state.loadedProfileId = jsonStr(jsonObj(result, "profile"), "id", id);
            state.profileDirty = false;
            // The completion handler can destroy this dialog synchronously.
            auto saved = std::move(self.m_saved);
            if (saved) saved();
            else self.m_host.refreshProfiles();
            weak.invoke([](ProfileManager &dialog) { dialog.accept(); });
          });
        }, [weak](const std::string &message) {
          weak.invoke([&](ProfileManager &self) { self.error(message); });
        });
  }

  AppHost &m_host;
  std::string m_project;
  CaptureProfile m_profile;
  std::function<void()> m_saved;
  bool m_filling = true;
  StyledLabel *m_error = nullptr;
  CheckBox *m_blockingEnabled = nullptr;
  LineEdit *m_color = nullptr;
  SelectBox *m_scene = nullptr;
  SelectBox *m_frame = nullptr;
  SelectBox *m_aspect = nullptr;
  SelectBox *m_padding = nullptr;
  SelectBox *m_shadow = nullptr;
  HelperBanner *m_summary = nullptr;
};
} // namespace

std::unique_ptr<ModalDialog> createProfileManagerDialog(
    AppHost &host, const JsonObj &profileDraft, std::string initialTab,
    bool tightPresentationCapture, std::function<void()> onSaved) {
  auto profile = profileFromJson(profileDraft);
  profile.name = profileName(profile.name);
  return std::make_unique<ProfileManager>(host, std::move(profile), std::move(initialTab),
                                          tightPresentationCapture, std::move(onSaved));
}

} // namespace CyberSnapper::Gui
