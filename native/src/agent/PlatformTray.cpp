#include "agent/PlatformTray.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <utility>
#endif

namespace CyberSnapper {

#ifdef _WIN32
namespace {

constexpr wchar_t kWindowClass[] = L"CyberSnapperAgentTray";
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kOpen = 1;
constexpr UINT kQuit = 2;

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
  icon.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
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
