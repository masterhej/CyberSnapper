#include "gui/AppWindow.h"

#include "core/PlatformUtil.h"

#include <nuski/gfx/software_backend.h>
#include <nuski/gpu/gpu_presenter.h>
#include <nuski/window/window.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <variant>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
using namespace CyberSnapper;
using namespace CyberSnapper::Gui;
namespace gfx = nuski::gfx;
namespace window = nuski::window;

constexpr int kWidth = 1280;
constexpr int kHeight = 800;

bool exportScreenshot(AppWindow &app, const std::string &output) {
  auto &context = app.uiContext();
  gfx::DrawList frame;
  context.RenderFrame(app.root(), frame, kWidth, kHeight, 1.f);
  gfx::SoftwareBackend renderer;
  if (!renderer.resize(kWidth, kHeight, gfx::FramebufferFormat::RGBA8)) return false;
  renderer.render(frame, context.glyphs.atlas, context.sprites.atlas,
                  nuski::ui::UiContext::rgba(context.theme.window));

  int left = 0, top = 0, right = kWidth, bottom = kHeight;
  if (auto *modal = dynamic_cast<nuski::ui::ModalDialog *>(app.root().top())) {
    const auto box = modal->bounds;
    left = std::clamp(int(std::floor(box.x)), 0, kWidth);
    top = std::clamp(int(std::floor(box.y)), 0, kHeight);
    right = std::clamp(int(std::ceil(box.right())), 0, kWidth);
    bottom = std::clamp(int(std::ceil(box.bottom())), 0, kHeight);
  }
  if (left >= right || top >= bottom) return false;
  gfx::Image image;
  image.width = right - left;
  image.height = bottom - top;
  image.pixels.reserve(image.width * image.height * 4);
  const auto pixels = renderer.pixels();
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      const int offset = (y * kWidth + x) * 4;
      const int alpha = pixels[offset + 3];
      for (int channel = 0; channel < 3; ++channel) {
        const int value = pixels[offset + channel];
        image.pixels.push_back(alpha ? std::min(255, (value * 255 + alpha / 2) / alpha) : 0);
      }
      image.pixels.push_back(alpha);
    }
  }
  const auto png = gfx::encodePng(image);
  return !png.empty() && Platform::writeFileAtomic(std::u8string(output.begin(), output.end()),
      {reinterpret_cast<const char *>(png.data()), png.size()});
}

int runScreenshot(AppWindow &app, const std::string &output) {
  auto scene = Platform::getEnv("CYBERSNAPPER_UI_SCENE");
  if (scene.empty()) scene = Platform::getEnv("CYBERSNAPPER_UI_SCREENSHOT_SCENE");
  const auto weak = nuski::WeakRef(app);
  auto &loop = app.loop();
  int result = 3;
  const auto timeout = loop.addTimer(15000, false, [weak] {
    weak.invoke([](AppWindow &window) { window.loop().quit(); });
  });
  nuski::EventLoop::TimerId poll = 0;
  poll = loop.addTimer(100, true, [weak, scene, timeout, &poll, &output, &result] {
    weak.invoke([&](AppWindow &window) {
      const bool ready = window.prepareScreenshotScene(scene);
      gfx::DrawList frame;
      window.uiContext().RenderFrame(window.root(), frame, kWidth, kHeight, 1.f);
      if (!ready) return;
      window.loop().cancelTimer(poll);
      window.loop().cancelTimer(timeout);
      window.loop().addTimer(200, false, [weak, &output, &result] {
        weak.invoke([&](AppWindow &settled) {
          result = exportScreenshot(settled, output) ? 0 : 4;
          settled.loop().quit();
        });
      });
    });
  });
  app.connectToAgent();
  loop.run();
  loop.cancelTimer(poll);
  if (result == 3) std::cerr << "Timed out preparing screenshot scene " << scene << '\n';
  if (result == 4) std::cerr << "Could not save screenshot " << output << '\n';
  return result;
}

int run() {
  const auto output = Platform::getEnv("CYBERSNAPPER_UI_SCREENSHOT");
  const bool headless = !output.empty();
  auto font = loadUiFont();
  if (!font) {
    std::cerr << "CyberSnapper could not load a system font.\n";
    return 2;
  }
  ensureCurrentAgent();
  nuski::EventLoop loop;
  std::unique_ptr<window::Window> surface;
  std::unique_ptr<window::Presenter> presenter;
  nuski::ui::UiContext context(std::move(*font), makeCyberSnapperTheme(headless), &loop);
  if (auto mono = loadMonospaceFont()) context.setMonospaceFont(std::move(*mono));
  context.followSystemTheme = !headless && !isDarkThemeRequested();
  AppWindow app(loop, context, headless);
  auto [width, height] = app.savedWindowSize();
  window::WindowConfig config;
  config.title = "CyberSnapper";
  config.appId = "net.cyberbrand.CyberSnapper";
  config.width = headless ? kWidth : width;
  config.height = headless ? kHeight : height;
  config.minWidth = AppWindow::kMinWidth;
  config.minHeight = AppWindow::kMinHeight;
  config.scale = 1.f;
  config.renderer = headless ? window::RendererPolicy::Software : window::RendererPolicy::HybridAuto;
  surface = headless ? window::Window::createHeadless(config, loop)
                     : window::Window::createNative(config, loop);
  if (!surface) return 2;
  context.window = surface.get();
  if (headless) return runScreenshot(app, output);

  if (const auto logo = loadEmbeddedLogo()) surface->setIcon({&*logo, 1});
  presenter = nuski::gpu::createPresenter(surface->surfaceHandle(), config.renderer, surface.get());
  if (!presenter) presenter = window::createSoftwarePresenter(surface->surfaceHandle());
  if (!presenter) return 2;
  context.presenter = presenter.get();

  const auto weak = nuski::WeakRef(app);
  app.setRepaintCallback([weak, &surface, &presenter] {
    weak.invoke([&](AppWindow &window) {
      if (surface->isClosed() || !surface->physicalWidth() || !surface->physicalHeight()) return;
      gfx::DrawList frame;
      auto &ui = window.uiContext();
      ui.RenderFrame(window.root(), frame, surface->logicalWidth(), surface->logicalHeight(), surface->scale());
      presenter->resize(surface->physicalWidth(), surface->physicalHeight(), surface->scale());
      presenter->present(frame, ui.glyphs.atlas, ui.sprites.atlas, nuski::ui::UiContext::rgba(ui.theme.window));
    });
  });
  app.setQuitCallback([&surface] { surface->close(); });
  surface->setCloseInterceptor([weak] {
    bool allow = true;
    weak.invoke([&](AppWindow &window) { allow = window.handleCloseRequest(); });
    return allow;
  });
  surface->setEventCallback([weak, &width, &height](const window::InputEvent &event) {
    weak.invoke([&](AppWindow &app) {
      // Minimize and close can report a zero-sized surface.
      if (const auto *resize = std::get_if<window::ResizeEvent>(&event);
          resize && resize->logicalWidth && resize->logicalHeight) {
        width = resize->logicalWidth;
        height = resize->logicalHeight;
      }
      if (std::holds_alternative<window::CloseEvent>(event)) {
        app.loop().quit();
        return;
      }
      const auto *key = std::get_if<window::KeyEvent>(&event);
      if (!key || !app.handleGlobalKey(*key)) app.uiContext().dispatch(app.root(), event);
      app.requestRepaint();
    });
  });
  surface->setPlatformEventCallback([weak](const window::PlatformEvent &event) {
    weak.invoke([&](AppWindow &app) {
      app.uiContext().dispatch(app.root(), event);
      app.requestRepaint();
    });
  });
  surface->show();
  app.connectToAgent();
  app.requestRepaint();
  loop.run();
  app.saveUiState(width, height);
  return 0;
}
} // namespace

#ifdef _WIN32
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) { return run(); }
#else
int main() { return run(); }
#endif
