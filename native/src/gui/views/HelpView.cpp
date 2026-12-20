#include "gui/views/Views.h"

#include "core/PlatformUtil.h"

#include <nuski/ui/rich_controls.h>
#include <nuski/ui/scroll_area.h>

#include <string>
#include <vector>

namespace CyberSnapper::Gui {

namespace {

void addHelpHeading(nuski::ui::FlexBox &parent, const std::string &text) {
  auto &label = parent.emplace<StyledLabel>(text, 18.f, StyledLabel::Tone::Accent);
  label.accessibleName = text;
  label.flexShrink = 0.f;
}

void addHelpText(nuski::ui::FlexBox &parent, const std::string &text) {
  auto &label = parent.emplace<nuski::ui::Label>(text, 14.f);
  label.wordWrap = true;
  label.flexShrink = 0.f;
}

} // namespace

struct HelpView::Impl {
  explicit Impl(AppHost &host) : host(&host) {}
  AppHost *host;
};

HelpView::HelpView(AppHost &host)
    : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f),
      m_impl(std::make_unique<Impl>(host)) {
  semanticId = "helpPage";
  accessibleName = "Help";
  padding = 0.f;

  auto &scroll = emplace<nuski::ui::ScrollArea>();
  scroll.semanticId = "help/scroll";
  scroll.flexGrow = 1.f;
  auto &content = scroll.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Column, 9.f, 18.f);
  content.semanticId = "help/content";
  content.flexGrow = 1.f;

  auto &title = content.emplace<nuski::ui::Label>("CyberSnapper Help", 24.f);
  title.semanticId = "help/title";
  title.flexShrink = 0.f;
  auto &banner = content.emplace<HelperBanner>(
      "Most controls also have a tooltip—hover over a field or table heading for its exact behavior.");
  banner.semanticId = "help/helper";
  banner.flexShrink = 0.f;

  addHelpHeading(content, "Quick start");
  addHelpText(content,
      "1. Choose or create a Project. A project keeps profiles, history, schedules, baselines, and files together.\n"
      "2. Create a reusable Target Set, or use one-time HTTP or HTTPS URLs on Capture.\n"
      "3. Choose the viewports, browsers, formats, and capture mode you need.\n"
      "4. Select Start Capture. Progress appears under Active jobs and finished files appear in History.");

  addHelpHeading(content, "Navigation");
  addHelpText(content,
      "The adaptive header contains project commands and application sections. Actions that do not fit move into More. "
      "Settings → Interface lets you reorder the toolbar and choose which actions always live in More. F1 opens Help.");

  addHelpHeading(content, "Capture and target sets");
  addHelpText(content,
      "Capture is the main workspace and opens with each project. A Target Set chooses which portfolio projects and pages "
      "to capture; a profile chooses how they should look. Target sets support labels, ordering, enable/disable, paste, "
      "and TXT/CSV import and export. Dashboard is an optional summary for background jobs, comparisons, and schedules.");

  addHelpHeading(content, "Profiles");
  addHelpText(content,
      "A profile is a reusable set of capture options. The Capture page marks unsaved edits and offers Save, Revert, and "
      "Save As. Manage opens the complete tabbed editor for viewports, output naming, presentation scenes, collision "
      "behavior, timeouts, compression, PDF, blocking, and comparison settings.");

  addHelpHeading(content, "Viewports");
  addHelpText(content,
      "Use includes a row in the capture. Width and Height are the browser layout size in CSS pixels and trigger responsive "
      "breakpoints. Pixel ratio is device pixels per CSS pixel: at 2×, a 375 × 812 layout produces a 750 × 1624 image "
      "without changing the page layout. Mobile mode enables mobile viewport behavior and touch input; it does not imitate "
      "a particular phone or change the browser user agent.");

  addHelpHeading(content, "Capture modes");
  addHelpText(content,
      "Full page automatically scrolls, waits for lazy content, then captures all scrollable content. Viewport captures "
      "only the configured viewport rectangle. Element captures the first visible element matching the CSS selector.");

  addHelpHeading(content, "Page preparation");
  addHelpText(content,
      "The sequence is: load the page, wait After load, optionally auto-scroll, wait After scroll, hide requested elements "
      "and common overlays, wait Before capture, then capture. Parallel pages controls browser pages inside one job; "
      "Settings → Simultaneous jobs controls separate jobs.");

  addHelpHeading(content, "Portfolio presentation");
  addHelpText(content,
      "Portfolio style creates a second, presentation-ready copy of every PNG, WebP, or AVIF while always preserving the "
      "original. Choose a background scene on Capture, then use Customize or Manage → Presentation for the canvas ratio, "
      "padding, shadow, and frame.");
  addHelpText(content,
      "Auto frame uses tablet hardware for mobile-mode viewport captures whose shorter CSS dimension is at least 600 px, "
      "phone hardware for smaller mobile-mode captures, browser chrome for other viewport captures, and a rounded card "
      "for full-page or element captures. Fixed 16:9, 4:3, and square canvases expand the background without cropping or "
      "enlarging the screenshot. Styled files end in -portfolio and are not used as visual-comparison baselines.");

  addHelpHeading(content, "Visual comparison");
  addHelpText(content,
      "Select a non-PDF file in History and choose Set as Baseline, or accept a missing-baseline item in Review. Enable "
      "comparison in a capture profile. Future captures are matched by URL, browser, viewport, mode, and format. Review "
      "provides triage, notes, batch actions, synchronized side-by-side inspection, overlay, wipe, generated difference, "
      "and baseline management.");
  addHelpText(content,
      "Pixel sensitivity decides how large a color change must be before a pixel counts as changed. Allowed difference is "
      "the percentage of changed pixels permitted before the result is marked different. Dynamic-element selectors are "
      "hidden in comparison-enabled captures to stabilize timestamps, ads, and rotating content.");

  addHelpHeading(content, "History, schedules, and settings");
  addHelpText(content,
      "History filters jobs and shows files plus failure details. Schedules supports once, interval, daily, multi-day "
      "weekly, and monthly recurrences in an IANA time zone. Settings installs browser engines, controls login startup "
      "and simultaneous jobs, and optionally enables the authenticated localhost API.");
  addHelpText(content,
      "Browser installs run one at a time, with additional engines queued. CyberSnapper shows live download progress and "
      "verifies that each engine can launch before enabling it for capture. If an engine is downloaded but the operating "
      "system is missing libraries, expand Details for the exact diagnostics and a copyable dependency command on supported "
      "Debian or Ubuntu systems. CyberSnapper never runs that privileged command for you.");

  addHelpHeading(content, "Network access");
  addHelpText(content,
      "Public HTTP(S) destinations are allowed by default. Settings can allow localhost for the active project when "
      "capturing a development server on this computer. Private LAN addresses remain blocked.");

  const nuski::WeakRef<HelpView> weak(*this);
  auto &link = content.emplace<nuski::ui::RichText>(std::vector<nuski::ui::TextSpan>{
      {"CyberSnapper on GitHub: ", false, false, false, false, std::nullopt, {}},
      {"https://github.com/Alex9001/CyberSnapper", false, false, true, false, std::nullopt,
       [weak] {
         weak.invoke([](HelpView &self) {
           std::string error;
           if (!Platform::openDesktopUrl("https://github.com/Alex9001/CyberSnapper", &error)) {
             self.m_impl->host->showToast("Could not open link", error, nuski::ui::ToastSeverity::Error);
           }
         });
       }}});
  link.semanticId = "help/githubLink";
  link.accessibleName = "CyberSnapper on GitHub: https://github.com/Alex9001/CyberSnapper";
  link.flexShrink = 0.f;
}

HelpView::~HelpView() = default;

} // namespace CyberSnapper::Gui
