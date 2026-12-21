#include "gui/AppWindow.h"
#include "gui/Theme.h"
#include "gui/widgets/ImageCanvas.h"
#include "gui/widgets/OverlayCanvas.h"

#include "core/Models.h"
#include "core/PlatformUtil.h"

#include <nuski/agent/agent_bridge.h>
#include <nuski/agent/audits.h>
#include <nuski/core/event_loop.h>
#include <nuski/core/fs.h>
#include <nuski/gfx/software_backend.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/desktop_controls.h>
#include <nuski/ui/layout.h>
#include <nuski/ui/text_controls.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace CyberSnapper;
using namespace CyberSnapper::Gui;

namespace gfx = nuski::gfx;
namespace ui = nuski::ui;
namespace window = nuski::window;

namespace {

class TestFailure final : public std::runtime_error {
public:
  TestFailure(const char *file, int line, const std::string &message)
      : std::runtime_error(std::string(file) + ":" + std::to_string(line) + ": " + message) {}
};

template<class T>
std::string printable(const T &value) {
  std::ostringstream out;
  out << value;
  return out.str();
}

template<>
std::string printable<std::string>(const std::string &value) {
  return "'" + value + "'";
}

template<>
std::string printable<bool>(const bool &value) {
  return value ? "true" : "false";
}

[[noreturn]] void failCheck(const char *file, int line, const std::string &message) {
  throw TestFailure(file, line, message);
}

void checkTrue(bool value, const char *expression, const char *file, int line) {
  if (!value) failCheck(file, line, std::string("check failed: ") + expression);
}

template<class A, class E>
void checkEqual(const A &actual, const E &expected, const char *actualExpression,
                const char *expectedExpression, const char *file, int line) {
  if (actual == expected) return;
  failCheck(file, line, std::string("expected ") + actualExpression + " == " + expectedExpression +
                          ", actual " + printable(actual) + " vs expected " + printable(expected));
}

void checkContains(std::string_view text, std::string_view needle, const char *file, int line) {
  if (text.find(needle) != std::string_view::npos) return;
  failCheck(file, line, "expected '" + std::string(text) + "' to contain '" + std::string(needle) + "'");
}

using TestFunction = void (*)();

struct TestCase {
  const char *name;
  TestFunction function;
};

std::vector<TestCase> &testRegistry() {
  static std::vector<TestCase> tests;
  return tests;
}

struct Registrar {
  Registrar(const char *name, TestFunction function) { testRegistry().push_back({name, function}); }
};

class TemporaryDirectory final {
public:
  TemporaryDirectory() {
    const std::filesystem::path base = std::filesystem::temp_directory_path();
    for (int attempt = 0; attempt < 100; ++attempt) {
      const std::filesystem::path candidate =
          base / ("cybersnapper-gui-tests-" + nuski::core::uuidV4());
      std::error_code error;
      if (!std::filesystem::create_directories(candidate, error)) continue;
      m_path = candidate;
      std::filesystem::permissions(candidate, std::filesystem::perms::owner_all,
                                   std::filesystem::perm_options::replace, error);
      return;
    }
    throw std::runtime_error("Could not create a temporary test directory");
  }

  TemporaryDirectory(const TemporaryDirectory &) = delete;
  TemporaryDirectory &operator=(const TemporaryDirectory &) = delete;

  ~TemporaryDirectory() {
    if (!m_path.empty()) {
      std::error_code error;
      std::filesystem::remove_all(m_path, error);
    }
  }

  const std::filesystem::path &path() const { return m_path; }

private:
  std::filesystem::path m_path;
};

class ScopedEnvironment final {
public:
  ScopedEnvironment(std::string name, const std::string &value) : m_name(std::move(name)) {
    if (Platform::hasEnv(m_name)) m_previous = Platform::getEnv(m_name);
    Platform::setEnv(m_name, value);
  }

  ScopedEnvironment(const ScopedEnvironment &) = delete;
  ScopedEnvironment &operator=(const ScopedEnvironment &) = delete;

  ScopedEnvironment(ScopedEnvironment &&other) noexcept
      : m_name(std::move(other.m_name)), m_previous(std::move(other.m_previous)),
        m_active(std::exchange(other.m_active, false)) {}

  ~ScopedEnvironment() {
    if (!m_active) return;
    if (m_previous) Platform::setEnv(m_name, *m_previous);
    else Platform::unsetEnv(m_name);
  }

private:
  std::string m_name;
  std::optional<std::string> m_previous;
  bool m_active = true;
};

class IsolatedEnvironment final {
public:
  explicit IsolatedEnvironment(const std::filesystem::path &root) {
    const auto set = [&](const std::string &name, const std::filesystem::path &path) {
      std::filesystem::create_directories(path);
      m_values.emplace_back(name, Platform::toGenericUtf8(path));
    };
#ifdef _WIN32
    set("LOCALAPPDATA", root / "windows-local");
    set("APPDATA", root / "windows-roaming");
    set("USERPROFILE", root / "home");
#else
    set("HOME", root / "home");
    set("XDG_CONFIG_HOME", root / "config");
    set("XDG_CACHE_HOME", root / "cache");
    set("XDG_DATA_HOME", root / "data");
    const std::filesystem::path runtime = root / "runtime";
    set("XDG_RUNTIME_DIR", runtime);
    std::error_code error;
    std::filesystem::permissions(runtime, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace, error);
#endif
  }

private:
  std::vector<ScopedEnvironment> m_values;
};

const gfx::FontFace &testFont() {
  static const std::optional<gfx::FontFace> face = loadUiFont();
  if (!face) throw std::runtime_error("Could not load a system font for GUI tests");
  return *face;
}

struct UiFixture {
  nuski::EventLoop loop;
  ui::UiContext context;

  UiFixture() : context(testFont(), makeCyberSnapperTheme(true), &loop) {}
};

struct AppFixture {
  nuski::EventLoop loop;
  ui::UiContext context;
  AppWindow app;

  AppFixture() : context(testFont(), makeCyberSnapperTheme(true), &loop), app(loop, context, true) {}
};

void renderFrame(ui::UiContext &context, ui::Widget &root, gfx::DrawList &frame,
                 unsigned width, unsigned height) {
  context.RenderFrame(root, frame, static_cast<float>(width), static_cast<float>(height), 1.f);
}

void renderSoftware(ui::UiContext &context, const gfx::DrawList &frame, gfx::SoftwareBackend &backend,
                    unsigned width, unsigned height) {
  checkTrue(backend.resize(width, height, gfx::FramebufferFormat::RGBA8),
            "backend.resize(width, height, RGBA8)", __FILE__, __LINE__);
  backend.render(frame, context.glyphs.atlas, context.sprites.atlas,
                 ui::UiContext::rgba(context.theme.window));
}

template<class T>
T *findSemantic(ui::Widget &root, std::string_view id, const char *file, int line) {
  ui::Widget *widget = root.find(id);
  if (!widget) failCheck(file, line, "missing widget semanticId '" + std::string(id) + "'");
  T *typed = dynamic_cast<T *>(widget);
  if (!typed) failCheck(file, line, "widget semanticId '" + std::string(id) + "' has an unexpected type");
  return typed;
}

template<class Fn>
void walkWidgets(ui::Widget &widget, const Fn &fn) {
  fn(widget);
  for (const auto &child : widget.children()) walkWidgets(*child, fn);
}

bool hasButtonNamed(ui::Widget &root, std::string_view name) {
  bool found = false;
  walkWidgets(root, [&](ui::Widget &widget) {
    if (auto *button = dynamic_cast<ui::Button *>(&widget))
      if (button->accessibleName == name) found = true;
  });
  return found;
}

bool rectInside(const gfx::RectF &inner, const gfx::RectF &outer) {
  constexpr float epsilon = 0.02f;
  return inner.x >= outer.x - epsilon && inner.y >= outer.y - epsilon &&
         inner.right() <= outer.right() + epsilon && inner.bottom() <= outer.bottom() + epsilon;
}

bool richPixels(std::span<const std::uint8_t> pixels) {
  if (pixels.size() < 8) return false;
  bool any = false;
  bool different = false;
  for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) {
    any = any || pixels[i] != 0 || pixels[i + 1] != 0 || pixels[i + 2] != 0 || pixels[i + 3] != 0;
    different = different || pixels[i] != pixels[0] || pixels[i + 1] != pixels[1] ||
                pixels[i + 2] != pixels[2] || pixels[i + 3] != pixels[3];
  }
  return any && different;
}

std::shared_ptr<gfx::Image> makeLargeTestImage(unsigned width, unsigned height, int phase) {
  auto image = std::make_shared<gfx::Image>();
  image->width = width;
  image->height = height;
  image->pixels.resize(static_cast<std::size_t>(width) * height * 4);
  for (unsigned y = 0; y < height; ++y) {
    for (unsigned x = 0; x < width; ++x) {
      const std::size_t offset = (static_cast<std::size_t>(y) * width + x) * 4;
      const unsigned stripe = ((x / 48) + (y / 36) + static_cast<unsigned>(phase)) % 3;
      image->pixels[offset] = static_cast<std::uint8_t>((x * 255 / width + phase * 47 + stripe * 31) % 256);
      image->pixels[offset + 1] = static_cast<std::uint8_t>((y * 255 / height + phase * 73 + stripe * 43) % 256);
      image->pixels[offset + 2] = static_cast<std::uint8_t>(((x + y) / 11 + phase * 19 + stripe * 67) % 256);
      image->pixels[offset + 3] = 255;
    }
  }
  return image;
}

CapturePlanResult validateCaptureUrls(const AppState &state, const std::string &urlsText) {
  return state.computeCapturePlan(toJson(defaultProfile()), false, {}, urlsText);
}

bool hasLocalhostError(const CapturePlanResult &plan) {
  return std::ranges::any_of(plan.errors, [](const std::string &error) {
    return error.find("localhost access") != std::string::npos;
  });
}

} // namespace

#define CHECK_TRUE(expression) checkTrue(static_cast<bool>(expression), #expression, __FILE__, __LINE__)
#define CHECK_FALSE(expression) checkTrue(!(expression), "!(" #expression ")", __FILE__, __LINE__)
#define CHECK_EQ(actual, expected) checkEqual((actual), (expected), #actual, #expected, __FILE__, __LINE__)
#define CHECK_CONTAINS(text, needle) checkContains((text), (needle), __FILE__, __LINE__)
#define FIND_SEMANTIC(type, root, id) findSemantic<type>((root), (id), __FILE__, __LINE__)

#define GUI_TEST(testName) \
  void testName(); \
  namespace { \
  const Registrar registrar_##testName(#testName, &testName); \
  } \
  void testName()

GUI_TEST(primaryNavigationAndWorkspaces) {
  AppFixture fixture;
  AppWindow &app = fixture.app;

  auto *tabs = FIND_SEMANTIC(ui::StackBox, app.root(), "mainTabs");
  CHECK_EQ(tabs->children().size(), static_cast<std::size_t>(8));
  const char *names[] = {"Dashboard", "Capture", "Review", "History", "Targets", "Schedules", "Settings", "Help"};
  for (std::size_t i = 0; i < tabs->children().size(); ++i)
    CHECK_EQ(tabs->children()[i]->accessibleName, std::string(names[i]));
  CHECK_EQ(tabs->active, static_cast<std::size_t>(AppWindow::kTabCapture));

  auto *navigation = FIND_SEMANTIC(ui::FlexBox, app.root(), "mainNavigation");
  CHECK_TRUE(hasButtonNamed(*navigation, "Capture"));
  CHECK_TRUE(hasButtonNamed(*navigation, "Review"));
  CHECK_TRUE(hasButtonNamed(*navigation, "Targets"));

  auto *compare = FIND_SEMANTIC(ui::Splitter, app.root(), "compareSplit");
  CHECK_EQ(compare->children().size(), static_cast<std::size_t>(2));
  CHECK_TRUE(compare->minFirst && *compare->minFirst < 430.f);
  CHECK_EQ(AppWindow::kMinWidth, 760u);

  CHECK_TRUE(hasButtonNamed(app.root(), "Start Capture"));
  CHECK_TRUE(hasButtonNamed(app.root(), "Manage\xE2\x80\xA6"));
  CHECK_TRUE(hasButtonNamed(app.root(), "New Target Set"));
  CHECK_TRUE(hasButtonNamed(app.root(), "Accept & Update Baseline"));

  auto *scene = FIND_SEMANTIC(SelectBox, app.root(), "presentationScene");
  CHECK_EQ(scene->currentData(), std::string("off"));
  CHECK_TRUE(scene->findData("aurora").has_value());

  for (const char *engine : {"chromium", "firefox", "webkit"}) {
    CHECK_TRUE(app.root().find("browserStatus_" + std::string(engine)));
    CHECK_TRUE(app.root().find("browserInstall_" + std::string(engine)));
    CHECK_TRUE(app.root().find("browserVerify_" + std::string(engine)));
    CHECK_TRUE(app.root().find("browserCancel_" + std::string(engine)));
    CHECK_TRUE(app.root().find("browserProgress_" + std::string(engine)));
    CHECK_TRUE(app.root().find("browserLog_" + std::string(engine)));
  }
}

GUI_TEST(moreMenuShortcutHints) {
  AppFixture fixture;
  auto &app = fixture.app;
  auto *more = FIND_SEMANTIC(ui::Button, app.root(), "moreButton");
  more->activate(fixture.context);
  auto *menu = FIND_SEMANTIC(ui::PopupMenu, app.root(), "moreMenu");
  CHECK_EQ(app.overlayStack().top(), menu);
  auto *help = FIND_SEMANTIC(ui::Button, *menu, "moreMenu/help");
  auto *newProject = FIND_SEMANTIC(ui::Button, *menu, "moreMenu/newProject");
  CHECK_EQ(help->semanticDescription(), std::string("F1"));
  CHECK_EQ(newProject->semanticDescription(), std::string("Ctrl+N"));
  CHECK_TRUE(app.overlayStack().close(fixture.context));
}

GUI_TEST(textInputDialogFocusAndEscape) {
  bool accepted = false;
  AppFixture fixture;
  auto &app = fixture.app;
  gfx::DrawList frame;
  renderFrame(fixture.context, app.root(), frame, 1024, 600);
  auto *previous = FIND_SEMANTIC(ui::Button, app.root(), "moreButton");
  fixture.context.focus(previous);

  window::KeyEvent escape;
  escape.key = window::Key::Escape;
  escape.pressed = true;
  for (bool multiline : {false, true}) {
    auto dialog = createTextInputDialog("Edit", "Name", "", multiline,
        [&accepted](const std::string &) { accepted = true; });
    auto *input = FIND_SEMANTIC(ui::LineEdit, *dialog, "textInputDialog/input");
    CHECK_TRUE(dialog->initialFocus.invoke([&](ui::Widget &target) { CHECK_EQ(&target, input); }));
    app.overlayStack().push(std::move(dialog), fixture.context);
    CHECK_EQ(fixture.context.focused(), input);
    CHECK_TRUE(fixture.context.dispatch(app.root(), escape));
    CHECK_FALSE(accepted);
    CHECK_FALSE(app.overlayStack().top());
    CHECK_EQ(fixture.context.focused(), previous);
  }
}

GUI_TEST(captureThemeAndProgress) {
  AppFixture fixture;
  AppWindow &app = fixture.app;

  auto *theme = FIND_SEMANTIC(SelectBox, app.root(), "captureColorScheme");
  auto *progress = FIND_SEMANTIC(ui::ProgressBar, app.root(), "captureProgress");
  auto *status = FIND_SEMANTIC(ui::Label, app.root(), "captureStatus");
  CHECK_EQ(theme->count(), static_cast<std::size_t>(3));
  CHECK_EQ(theme->currentData(), std::string("light"));
  CHECK_TRUE(theme->selectData("both"));
  CHECK_EQ(theme->currentData(), std::string("both"));

  const auto send = [&app](JsonObj event) {
    if (!jsonHas(event, "jobId")) event["jobId"] = "test-job";
    app.agent().injectEvent("job.event", event);
  };

  send({{"type", "job_started"}, {"status", "running"}, {"totalArtifacts", 4}, {"sequence", 1}});
  send({{"type", "target_progress"}, {"position", 1}, {"totalTargets", 2},
        {"url", "https://example.com/sample"}, {"viewportName", "Desktop"}, {"engine", "chromium"},
        {"colorScheme", "light"}, {"stage", "Loading page"}, {"elapsedSeconds", 2}, {"sequence", 2}});
  send({{"type", "target_progress"}, {"position", 2}, {"totalTargets", 2},
        {"url", "https://example.com/sample"}, {"viewportName", "Desktop"}, {"engine", "chromium"},
        {"colorScheme", "dark"}, {"stage", "Taking screenshot"}, {"elapsedSeconds", 0}, {"sequence", 3}});
  CHECK_CONTAINS(status->accessibleName, "1/2");
  CHECK_CONTAINS(status->accessibleName, "Loading page (2 s)");
  CHECK_CONTAINS(status->tooltip, "2/2");
  CHECK_CONTAINS(status->tooltip, "dark");

  send({{"type", "job_progress"}, {"completed", 2}, {"failed", 1}, {"totalArtifacts", 4}, {"sequence", 4}});
  CHECK_EQ(progress->progress(), 0.75f);

  send({{"type", "job_progress"}, {"completed", 0}, {"sequence", 2}});
  CHECK_EQ(progress->progress(), 0.75f);

  const std::string beforeLogStatus = status->accessibleName;
  send({{"type", "worker_log"}, {"status", "info"}, {"message", "noise"}, {"sequence", 5}});
  CHECK_EQ(progress->progress(), 0.75f);
  CHECK_EQ(status->accessibleName, beforeLogStatus);

  send({{"type", "job_partial"}, {"status", "partial"}, {"completed", 3}, {"failed", 1}, {"sequence", 6}});
  CHECK_EQ(progress->progress(), 1.0f);
  CHECK_CONTAINS(status->accessibleName, "partial");
  CHECK_TRUE(status->accessibleName.find("Loading page") == std::string::npos);

  send({{"type", "job_cancelled"}, {"message", "Cancelled before start"}, {"sequence", 7}});
  CHECK_CONTAINS(status->accessibleName, "cancelled");
  CHECK_CONTAINS(status->accessibleName, "Cancelled before start");

  send({{"type", "job_started"}, {"totalArtifacts", 4}, {"sequence", 8}});
  send({{"type", "job_progress"}, {"totalArtifacts", 2}, {"completed", 2}, {"failed", 0},
        {"omittedArtifacts", 2}, {"sequence", 9}});
  CHECK_EQ(progress->progress(), 1.0f);
  send({{"type", "job_succeeded"}, {"completed", 2}, {"failed", 0},
        {"message", "Capture complete; 2 identical dark output files omitted."}, {"sequence", 10}});
  CHECK_EQ(progress->progress(), 1.0f);
  CHECK_CONTAINS(status->accessibleName, "2 identical dark output files omitted");
}

GUI_TEST(compactCaptureLayout) {
  AppFixture fixture;
  AppWindow &app = fixture.app;
  app.setCurrentTab(AppWindow::kTabCapture);

  auto *page = FIND_SEMANTIC(ui::Widget, app.root(), "capturePage");
  auto *scroll = FIND_SEMANTIC(ui::Widget, app.root(), "captureSettingsScroll");
  auto *details = FIND_SEMANTIC(ui::FlexBox, app.root(), "captureComparisonDetails");
  auto *comparison = FIND_SEMANTIC(ui::CheckBox, app.root(), "captureComparisonToggle");
  auto *start = FIND_SEMANTIC(ui::Button, app.root(), "primaryAction");
  auto *folder = FIND_SEMANTIC(ui::Button, app.root(), "openCaptureOutput");
  auto *progress = FIND_SEMANTIC(ui::ProgressBar, app.root(), "captureProgress");

  gfx::DrawList frame;
  renderFrame(fixture.context, app.root(), frame, 1024, 600);
  CHECK_FALSE(details->visible);

  comparison->setChecked(true);
  CHECK_TRUE(details->visible);
  renderFrame(fixture.context, app.root(), frame, 1024, 600);

  for (ui::Widget *control : {static_cast<ui::Widget *>(start), static_cast<ui::Widget *>(folder),
                              static_cast<ui::Widget *>(progress)}) {
    CHECK_TRUE(control->visible);
    CHECK_TRUE(control->bounds.width > 0.f);
    CHECK_TRUE(control->bounds.height > 0.f);
    CHECK_TRUE(rectInside(control->bounds, page->bounds));
    CHECK_FALSE(control->within(*scroll));
  }

  comparison->setChecked(false);
  CHECK_FALSE(details->visible);
}

GUI_TEST(contentBlockingDialog) {
  const JsonObj settings{
      {"enabled", true},
      {"consentStrategy", "rejectThenDismiss"},
      {"subscriptionIds", JsonArr{"easylist-cookie", "ublock-cookie"}},
      {"customRulesetIds", JsonArr{}},
      {"disabledDomains", JsonArr{}},
      {"versionPolicy", "latest"},
  };

  ContentBlockingDialog dialog(settings, RpcInvoker{});
  bool easylistFound = false;
  bool ublockFound = false;
  walkWidgets(dialog, [&](ui::Widget &widget) {
    auto *check = dynamic_cast<ui::CheckBox *>(&widget);
    if (!check) return;
    if (check->accessibleName.find("EasyList Cookie") != std::string::npos) {
      easylistFound = true;
      CHECK_TRUE(check->states.checked);
    }
    if (check->accessibleName.find("uBlock Cookie") != std::string::npos) {
      ublockFound = true;
      CHECK_TRUE(check->states.checked);
    }
  });
  CHECK_TRUE(easylistFound);
  CHECK_TRUE(ublockFound);

  auto *strategy = FIND_SEMANTIC(SelectBox, dialog, "contentBlocking/strategy");
  CHECK_EQ(strategy->count(), static_cast<std::size_t>(2));
  CHECK_EQ(strategy->currentData(), std::string("rejectThenDismiss"));
  CHECK_FALSE(dialog.isEditorEnabled());

  AppFixture fixture;
  auto *newRuleset = FIND_SEMANTIC(ui::Button, dialog, "contentBlocking/newRuleset");
  newRuleset->activate(fixture.context);
  CHECK_FALSE(dialog.isEditorEnabled());

  JsonObj customSettings = settings;
  customSettings["customRulesetIds"] = JsonArr{"ruleset-one"};
  const RpcInvoker rpc = [](const std::string &method, const JsonObj &, RpcSuccess success, RpcError) {
    if (method == "contentBlocking.status") {
      success({{"subscriptions", JsonArr{}}});
    } else if (method == "contentRuleset.list") {
      success({{"contentRulesets", JsonArr{JsonObj{{"id", "ruleset-one"},
                                                   {"name", "Portfolio cleanup"},
                                                   {"kind", "custom"},
                                                   {"rulesText", "example.org##.banner"},
                                                   {"actions", JsonArr{}}}}}});
    }
  };
  ContentBlockingDialog customDialog(customSettings, rpc);
  CHECK_TRUE(customDialog.find("contentRulesetList") != nullptr);
  CHECK_EQ(customDialog.rulesetCount(), static_cast<std::size_t>(1));
  CHECK_TRUE(customDialog.isRulesetChecked(0));
  const auto selected = jsonStrList(customDialog.settings(), "customRulesetIds");
  CHECK_EQ(selected.size(), static_cast<std::size_t>(1));
  CHECK_TRUE(!selected.empty() && selected.front() == "ruleset-one");

  auto ownedDialog = std::make_unique<ContentBlockingDialog>(customSettings, rpc);
  ContentBlockingDialog *pushedDialog = ownedDialog.get();
  bool accepted = false;
  JsonObj acceptedSettings;
  auto connection = pushedDialog->settingsAccepted.connect([&](const JsonObj &value) {
    accepted = true;
    acceptedSettings = value;
  });
  fixture.app.overlayStack().push(std::move(ownedDialog), fixture.context);
  fixture.context.focus(nullptr);

  window::KeyEvent key;
  key.key = window::Key::Return;
  key.pressed = true;
  CHECK_TRUE(fixture.context.dispatch(fixture.app.root(), key));
  CHECK_TRUE(accepted);
  CHECK_EQ(jsonStrList(acceptedSettings, "customRulesetIds").size(), static_cast<std::size_t>(1));
}

GUI_TEST(agentBridgeAndPassiveAudit) {
  AppFixture fixture;
  AppWindow &app = fixture.app;
  nuski::agent::AgentBridge bridge(app.root(), fixture.context, 1280, 800, false);

  const Json response = bridge.handleRequest(JsonObj{{"jsonrpc", "2.0"},
                                                     {"id", 7},
                                                     {"method", "tree.snapshot"},
                                                     {"params", JsonObj{{"format", "json"}}}});
  const JsonObj responseObject = jsonValObj(response);
  CHECK_FALSE(jsonHas(responseObject, "error"));
  CHECK_EQ(jsonInt64(responseObject, "id"), static_cast<std::int64_t>(7));
  const JsonObj result = jsonObj(responseObject, "result");
  CHECK_FALSE(jsonArr(result, "nodes").empty());

  nuski::agent::AuditOptions options;
  options.checkDuplicateSemanticIds = true;
  for (int tab = 0; tab <= AppWindow::kTabHelp; ++tab) {
    app.setCurrentTab(tab);
    CHECK_EQ(app.currentTab(), tab);
    gfx::DrawList frame;
    renderFrame(fixture.context, app.root(), frame, 1280, 800);
    gfx::SoftwareBackend backend;
    renderSoftware(fixture.context, frame, backend, 1280, 800);
    CHECK_TRUE(richPixels(backend.pixels()));
    const auto snapshot = fixture.context.semanticSnapshot();
    CHECK_TRUE(snapshot != nullptr);
    const auto report = nuski::agent::auditPassive(frame, *snapshot, backend.pixels(), backend.width(),
                                                 backend.height(), &fixture.context, options);
    for (const auto &violation : report.violations)
      CHECK_TRUE(violation.audit != "DuplicateSemanticId");
  }

  app.state().installedBrowsers.insert("chromium");
  app.state().allowLocalhost = false;
  CHECK_TRUE(hasLocalhostError(validateCaptureUrls(app.state(), "127.0.0.1")));
  CHECK_TRUE(hasLocalhostError(validateCaptureUrls(app.state(), "[::1]")));
  CHECK_TRUE(hasLocalhostError(validateCaptureUrls(app.state(), "[::ffff:127.0.0.1]")));
  CHECK_TRUE(validateCaptureUrls(app.state(), "https://127.example.com").valid());
}

GUI_TEST(tiledImageAndOverlayCanvas) {
  constexpr unsigned width = 2400;
  constexpr unsigned height = 1600;
  const auto baseline = makeLargeTestImage(width, height, 0);
  const auto current = makeLargeTestImage(width, height, 1);

  {
    UiFixture fixture;
    ui::FlexBox root(ui::Direction::Column);
    auto &canvas = root.emplace<ImageCanvas>();
    canvas.flexGrow = 1;
    canvas.setImage("large-image", baseline);

    gfx::DrawList frame;
    renderFrame(fixture.context, root, frame, 640, 400);
    CHECK_TRUE(canvas.hasImage());
    CHECK_TRUE(canvas.isFitMode());
    CHECK_TRUE(canvas.zoom() > 0.f && canvas.zoom() < 1.f);

    gfx::SoftwareBackend backend;
    renderSoftware(fixture.context, frame, backend, 640, 400);
    CHECK_TRUE(richPixels(backend.pixels()));
    CHECK_TRUE(fixture.context.sprites.atlas.pageCount() <= 4);

    canvas.zoomActual();
    CHECK_FALSE(canvas.isFitMode());
    CHECK_EQ(canvas.zoom(), 1.0f);
    renderFrame(fixture.context, root, frame, 640, 400);
    const float x = canvas.bounds.x + canvas.bounds.width / 2;
    const float y = canvas.bounds.y + canvas.bounds.height / 2;
    fixture.context.dispatch(root, ui::PointerButtonEvent{x, y, window::MouseButton::Left, true});
    fixture.context.dispatch(root, ui::PointerMoveEvent{x + 36.f, y + 18.f, 0});
    fixture.context.dispatch(root, ui::PointerButtonEvent{x + 36.f, y + 18.f, window::MouseButton::Left, false});
    CHECK_TRUE(canvas.panX() != 0.f || canvas.panY() != 0.f);

    canvas.zoomIn();
    CHECK_TRUE(canvas.zoom() > 1.f);
    canvas.zoomOut();
    canvas.fit();
    CHECK_TRUE(canvas.isFitMode());
    CHECK_EQ(canvas.panX(), 0.0f);
    CHECK_EQ(canvas.panY(), 0.0f);
  }

  std::vector<std::uint8_t> opacityPixels;
  std::vector<std::uint8_t> wipePixels;
  for (const bool wipe : {false, true}) {
    UiFixture fixture;
    ui::FlexBox root(ui::Direction::Column);
    auto &overlay = root.emplace<OverlayCanvas>();
    overlay.flexGrow = 1;
    overlay.setImages("large-baseline", baseline, "large-current", current);
    overlay.setOpacity(0.55f);
    overlay.setWipeMode(wipe);

    gfx::DrawList frame;
    renderFrame(fixture.context, root, frame, 640, 400);
    CHECK_TRUE(overlay.hasImages());
    CHECK_EQ(overlay.isWipeMode(), wipe);
    CHECK_EQ(overlay.opacity(), 0.55f);

    gfx::SoftwareBackend backend;
    renderSoftware(fixture.context, frame, backend, 640, 400);
    CHECK_TRUE(richPixels(backend.pixels()));
    CHECK_TRUE(fixture.context.sprites.atlas.pageCount() <= 4);
    auto &captured = wipe ? wipePixels : opacityPixels;
    captured.assign(backend.pixels().begin(), backend.pixels().end());
  }
  CHECK_TRUE(!opacityPixels.empty() && opacityPixels != wipePixels);
}

int main() {
  int failed = 0;
  TemporaryDirectory isolatedRoot;
  IsolatedEnvironment isolatedEnvironment(isolatedRoot.path());
  std::cout << "cybersnapper-gui-tests: running " << testRegistry().size() << " tests\n";
  for (const TestCase &test : testRegistry()) {
    std::cout << "[ RUN      ] " << test.name << '\n';
    const auto start = std::chrono::steady_clock::now();
    try {
      test.function();
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
      std::cout << "[       OK ] " << test.name << " (" << ms << " ms)\n";
    } catch (const std::exception &error) {
      ++failed;
      std::cout << "[  FAILED  ] " << test.name << " — " << error.what() << '\n';
    } catch (...) {
      ++failed;
      std::cout << "[  FAILED  ] " << test.name << " — unknown exception\n";
    }
  }
  std::cout << "cybersnapper-gui-tests: " << (failed ? "FAILED" : "PASSED") << " ("
            << testRegistry().size() << " tests, " << failed << " failures)\n";
  return failed ? 1 : 0;
}
