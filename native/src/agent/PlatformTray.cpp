#include "agent/PlatformTray.h"

#if defined(_WIN32) || defined(__linux__)
#include "gui/LogoAsset.h"

#include <nuski/gfx/image.h>

#include <cstdint>
#include <utility>
#include <vector>
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <wingdi.h>

#include <algorithm>
#include <array>
#elif defined(__linux__)
#include "core/PlatformUtil.h"

#include <nuski/desktop/dbus_session.h>
#include <nuski/desktop/notification.h>
#include <nuski/desktop/tray.h>

#include <filesystem>
#include <system_error>
#endif

namespace CyberSnapper {

#if defined(_WIN32) || defined(__linux__)
namespace {

constexpr unsigned kTraySize = 64;

nuski::gfx::Image decodeTrayIcon() {
  const auto logo = nuski::gfx::decodePng(Assets::kLogoPng);
  if (!logo || logo->width != logo->height || logo->width < kTraySize || logo->width % kTraySize != 0 ||
      logo->pixels.size() != static_cast<std::size_t>(logo->width) * logo->height * 4)
    return {};

  // Average each box in premultiplied space, then return straight-alpha RGBA.
  const unsigned box = logo->width / kTraySize;
  const unsigned samples = box * box;
  nuski::gfx::Image icon{kTraySize, kTraySize, {}};
  icon.pixels.resize(kTraySize * kTraySize * 4);
  for (unsigned y = 0; y < kTraySize; ++y) {
    for (unsigned x = 0; x < kTraySize; ++x) {
      unsigned rgb[3]{};
      unsigned alpha = 0;
      for (unsigned dy = 0; dy < box; ++dy) {
        for (unsigned dx = 0; dx < box; ++dx) {
          const auto *pixel = &logo->pixels[((y * box + dy) * logo->width + x * box + dx) * 4];
          alpha += pixel[3];
          for (unsigned c = 0; c < 3; ++c) rgb[c] += pixel[c] * pixel[3];
        }
      }
      auto *out = &icon.pixels[(y * kTraySize + x) * 4];
      if (alpha) {
        for (unsigned c = 0; c < 3; ++c)
          out[c] = static_cast<std::uint8_t>((rgb[c] + alpha / 2) / alpha);
      }
      out[3] = static_cast<std::uint8_t>((alpha + samples / 2) / samples);
    }
  }
  return icon;
}

} // namespace
#endif

#ifdef _WIN32
namespace {

constexpr wchar_t kWindowClass[] = L"CyberSnapperAgentTray";
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kOpen = 1;
constexpr UINT kQuit = 2;

HICON createTrayIcon() {
  const auto image = decodeTrayIcon();
  if (image.pixels.empty()) return nullptr;

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = static_cast<LONG>(image.width);
  info.bmiHeader.biHeight = -static_cast<LONG>(image.height);
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void *bits = nullptr;
  ICONINFO icon{};
  icon.fIcon = TRUE;
  icon.hbmColor = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!icon.hbmColor) return nullptr;

  // Top-down 32-bit Windows icons use premultiplied BGRA.
  auto *bgra = static_cast<std::uint8_t *>(bits);
  for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
    const auto alpha = image.pixels[i + 3];
    for (unsigned c = 0; c < 3; ++c)
      bgra[i + c] = static_cast<std::uint8_t>((image.pixels[i + 2 - c] * alpha + 127) / 255);
    bgra[i + 3] = alpha;
  }
  const std::array<std::uint8_t, kTraySize * kTraySize / 8> mask{};
  icon.hbmMask = CreateBitmap(kTraySize, kTraySize, 1, 1, mask.data());
  HICON result = icon.hbmMask ? CreateIconIndirect(&icon) : nullptr;
  if (icon.hbmMask) DeleteObject(icon.hbmMask);
  DeleteObject(icon.hbmColor);
  return result;
}

std::wstring wideText(const std::string &text) {
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  if (!size) return {};
  std::wstring wide(size, L'\0');
  if (!MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), size)) return {};
  wide.pop_back();
  return wide;
}

template <std::size_t N> void setText(wchar_t (&dest)[N], const std::string &text) {
  const auto wide = wideText(text);
  auto count = std::min(N - 1, wide.size());
  if (count && IS_HIGH_SURROGATE(wide[count - 1])) --count;
  std::copy_n(wide.data(), count, dest);
  dest[count] = L'\0';
}

} // namespace

struct PlatformTray::Impl {
  explicit Impl(nuski::EventLoop &owner) : loop(owner) {}

  nuski::EventLoop &loop;
  Callbacks callbacks;
  NOTIFYICONDATAW icon{};
  HICON customIcon = nullptr;
  std::string status = "No active jobs";
  UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

  bool addIcon() {
    icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    return Shell_NotifyIconW(NIM_ADD, &icon) != FALSE;
  }

  void showMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, kOpen, L"Open CyberSnapper");
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, wideText(status).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kQuit, L"Quit Agent");
    POINT point{};
    GetCursorPos(&point);
    SetForegroundWindow(icon.hWnd);
    const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x,
                                        point.y, 0, icon.hWnd, nullptr);
    DestroyMenu(menu);
    PostMessageW(icon.hWnd, WM_NULL, 0, 0);
    if (command == kOpen && callbacks.openGui) loop.post(callbacks.openGui);
    if (command == kQuit && callbacks.quitAgent) loop.post(callbacks.quitAgent);
  }

  static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
      auto *create = reinterpret_cast<CREATESTRUCTW *>(lParam);
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto *self = reinterpret_cast<Impl *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCDESTROY) {
      SetWindowLongPtrW(window, GWLP_USERDATA, 0);
      if (self && self->icon.hWnd == window) {
        self->loop.setWaitHook({});
        Shell_NotifyIconW(NIM_DELETE, &self->icon);
        if (self->customIcon) DestroyIcon(std::exchange(self->customIcon, nullptr));
        self->icon = {};
        self->callbacks = {};
      }
      return DefWindowProcW(window, message, wParam, lParam);
    }
    if (self && message == kTrayMessage) {
      if (lParam == WM_RBUTTONUP) self->showMenu();
      if (lParam == WM_LBUTTONUP && self->callbacks.openGui) self->loop.post(self->callbacks.openGui);
      return 0;
    }
    if (self && self->taskbarCreated && message == self->taskbarCreated) {
      self->addIcon();
      return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
  }
};

PlatformTray::PlatformTray(nuski::EventLoop &loop) : m_impl(std::make_unique<Impl>(loop)) {}

bool PlatformTray::start(Callbacks callbacks) {
  stop();
  auto &state = *m_impl;
  WNDCLASSW type{};
  type.lpfnWndProc = Impl::windowProc;
  type.hInstance = GetModuleHandleW(nullptr);
  type.lpszClassName = kWindowClass;
  if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
  auto &icon = state.icon;
  icon.cbSize = sizeof icon;
  icon.hWnd = CreateWindowExW(0, kWindowClass, L"CyberSnapper Agent", 0, 0, 0, 0, 0, nullptr, nullptr,
                              type.hInstance, &state);
  if (!icon.hWnd) return false;
  icon.uID = 1;
  icon.uCallbackMessage = kTrayMessage;
  state.customIcon = createTrayIcon();
  icon.hIcon = state.customIcon ? state.customIcon : LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
  setText(icon.szTip, "CyberSnapper Agent");
  if (!state.addIcon()) {
    DestroyWindow(icon.hWnd);
    icon = {};
    return false;
  }
  state.callbacks = std::move(callbacks);
  // Pump shell messages on the window's owner thread alongside posted RPC work.
  state.loop.setWaitHook(
      [](int timeout, const std::function<bool()> &pending) {
        if (!pending()) {
          MsgWaitForMultipleObjectsEx(0, nullptr, timeout < 0 ? INFINITE : static_cast<DWORD>(timeout),
                                      QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
          TranslateMessage(&msg);
          DispatchMessageW(&msg);
          if (pending()) break;
        }
      },
      [owner = GetCurrentThreadId()] { PostThreadMessageW(owner, WM_NULL, 0, 0); });
  return true;
}

void PlatformTray::stop() {
  if (m_impl->icon.hWnd) DestroyWindow(m_impl->icon.hWnd);
}

void PlatformTray::setQueueStatus(int activeJobs, int queuedJobs) {
  auto &state = *m_impl;
  if (!state.icon.hWnd) return;
  state.status = std::to_string(activeJobs) + " active, " + std::to_string(queuedJobs) + " queued";
  setText(state.icon.szTip, "CyberSnapper Agent - " + state.status);
  state.icon.uFlags = NIF_TIP;
  Shell_NotifyIconW(NIM_MODIFY, &state.icon);
}

void PlatformTray::showNotification(const std::string &title, const std::string &message) {
  auto &icon = m_impl->icon;
  if (!icon.hWnd) return;
  setText(icon.szInfoTitle, title);
  setText(icon.szInfo, message);
  icon.dwInfoFlags = NIIF_INFO;
  icon.uFlags = NIF_INFO;
  Shell_NotifyIconW(NIM_MODIFY, &icon);
}

#elif defined(__linux__)

struct PlatformTray::Impl {
  explicit Impl(nuski::EventLoop &owner) : loop(owner) {}

  nuski::EventLoop &loop;
  // DesktopNotification borrows its session, so declare the session first.
  std::unique_ptr<nuski::desktop::DbusSession> notifySession;
  std::unique_ptr<nuski::desktop::SystemTrayIcon> tray;
  std::unique_ptr<nuski::desktop::DesktopNotification> notification;
  std::vector<nuski::ScopedConnection> connections;
};

PlatformTray::PlatformTray(nuski::EventLoop &loop) : m_impl(std::make_unique<Impl>(loop)) {}

bool PlatformTray::start(Callbacks callbacks) {
  stop();
  if (Platform::getEnv("DBUS_SESSION_BUS_ADDRESS").empty()) {
    const std::filesystem::path runtime = Platform::getEnv("XDG_RUNTIME_DIR");
    std::error_code ec;
    if (runtime.empty() || !std::filesystem::exists(runtime / "bus", ec)) return false;
  }

  constexpr char kDesktopEntry[] = "net.cyberbrand.CyberSnapper";
  auto &state = *m_impl;
  nuski::desktop::TrayOptions options;
  options.title = "CyberSnapper Agent";
  options.iconName = kDesktopEntry;
  options.icon = decodeTrayIcon();
  options.menu = {{"open", "Open CyberSnapper"}, {"quit", "Quit Agent"}};
  state.tray = std::make_unique<nuski::desktop::SystemTrayIcon>(state.loop, std::move(options));
  if (callbacks.openGui) state.connections.push_back(state.tray->activated.connect(callbacks.openGui));
  state.connections.push_back(state.tray->menuActionTriggered.connect([callbacks](const std::string &id) {
    if (id == "open" && callbacks.openGui) callbacks.openGui();
    if (id == "quit" && callbacks.quitAgent) callbacks.quitAgent();
  }));

  nuski::desktop::NotificationOptions notifyOptions;
  notifyOptions.appName = "CyberSnapper";
  notifyOptions.iconName = kDesktopEntry;
  notifyOptions.desktopEntry = kDesktopEntry;
  state.notifySession = std::make_unique<nuski::desktop::DbusSession>(state.loop);
  state.notification =
      std::make_unique<nuski::desktop::DesktopNotification>(*state.notifySession, std::move(notifyOptions));
  if (callbacks.openGui) state.connections.push_back(state.notification->clicked.connect(callbacks.openGui));
  // The tray registers asynchronously, so isAvailable() may still be false.
  return true;
}

void PlatformTray::stop() {
  m_impl->connections.clear();
  m_impl->notification.reset();
  m_impl->tray.reset();
  m_impl->notifySession.reset();
}

void PlatformTray::setQueueStatus(int, int) {}

void PlatformTray::showNotification(const std::string &title, const std::string &message) {
  if (m_impl->notification) m_impl->notification->show(title, message);
}

#else

struct PlatformTray::Impl {};
PlatformTray::PlatformTray(nuski::EventLoop &) {}
bool PlatformTray::start(Callbacks) { return false; }
void PlatformTray::stop() {}
void PlatformTray::setQueueStatus(int, int) {}
void PlatformTray::showNotification(const std::string &, const std::string &) {}

#endif

PlatformTray::~PlatformTray() { stop(); }

} // namespace CyberSnapper
