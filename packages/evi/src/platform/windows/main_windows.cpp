#if defined(EVI_PLATFORM_WINDOWS) && !defined(TESTING)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellscalingapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <vector>

#include "evi/app.hpp"
#include "evi/backend.hpp"
#include "evi/cursor.hpp"
#include "evi/deferred_presenter.hpp"
#include "evi/graphics_context.hpp"
#include "evi/window_host.hpp"
#include "../held_keys.hpp"
#include "../icon_resample.hpp"
#include "../main_thread_tasks.hpp"
#include "../../backend/hwnd_util.h"
#include "cursor_windows.h"
#include "file_drop_windows.h"
#include "gamepad_windows.h"

extern bool loadResourcesSync(evi::App* app);

#if defined(EVI_BACKEND_D3D11)
#include "../../backend/d3d11/graphics_context_d3d11.h"
#endif
#if defined(EVI_BACKEND_D3D12)
#include "../../backend/d3d12/graphics_context_d3d12.h"
#endif

// --------------------------------------------------------------------------
// Globals for WndProc event forwarding.
// --------------------------------------------------------------------------
static evi::App* s_app = nullptr;
static evi::Window* s_window = nullptr;
static evi::GraphicsContext* s_gc = nullptr;
static bool s_shouldClose = false;
// Half of a surrogate pair waiting for its partner; see WM_CHAR.
static wchar_t s_highSurrogate = 0;
static evi::HeldKeys s_heldKeys;

// Frame clock, shared by the main loop and the live-resize path below.
static LARGE_INTEGER s_freq = {};
static LARGE_INTEGER s_lastTime = {};

static constexpr UINT_PTR kResizeTimerId = 1;

// Set while renderOneFrame is on the stack; see the reentrancy note there.
static bool s_renderingFrame = false;
// The app wanted no frame last tick, so the loop sleeps until a message.
static bool s_idle = false;
// Set when a deferred tick recorded nothing, so the loop waits for playback
// to wake it instead of spinning against it.
static bool s_deferredIdle = false;

// Null unless the app opted into deferred rendering at onCreate.
static evi::DeferredPresenter* eviPresenter()
{
  return s_gc == nullptr ? nullptr : s_gc->deferredPresenter();
}
static HWND s_wakeHwnd = nullptr;

// Any message ends the loop's sleep; WM_NULL does nothing else.
static void wakeMainThread() { PostMessageW(s_wakeHwnd, WM_NULL, 0, 0); }

// Set once onCreate has returned. The app may resize the window from within
// onCreate, and SetWindowPos delivers WM_SIZE synchronously, so without this
// a frame would be drawn against half-initialized app state. onResize still
// goes through -- it is only drawing that has to wait.
static bool s_appReady = false;

// Draws one frame and advances the clock.
//
// A border drag puts DefWindowProc into a modal loop that does not return
// until the drag ends, so the main loop below stops and the compositor just
// stretches the last frame. Calling this from WM_SIZE/WM_TIMER renders from
// inside that loop, which is what makes the resize live.
static void renderOneFrame()
{
  // Never reenter: WM_SIZE can arrive from inside onDraw, because the app
  // may call Window::setSize while drawing and SetWindowPos delivers the
  // message synchronously. A nested frame would reset the command list the
  // outer one is recording into and free the Frame it is still using.
  // Skipping is safe -- beginFrame picks the new client rect up on the next
  // tick, which the main loop reaches as soon as this frame returns.
  if (s_app == nullptr || s_window == nullptr || !s_appReady ||
      s_renderingFrame)
  {
    return;
  }
  s_renderingFrame = true;
  evi::runMainThreadTasks();

  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  double elapsed = static_cast<double>(now.QuadPart - s_lastTime.QuadPart) /
                   static_cast<double>(s_freq.QuadPart);
  s_lastTime = now;

  s_idle = false;
  s_deferredIdle = false;
  if (s_app->appDrivesFrames())
  {
    s_app->onDraw(s_window, nullptr, elapsed);
  }
  else if (!s_app->needsFrame(s_window))
  {
    s_idle = true;
  }
  else if (auto* presenter = eviPresenter())
  {
    if (presenter->canAccept(s_window))
    {
      s_app->onDraw(s_window, presenter->beginRecord(s_window), elapsed);
      presenter->endRecord(s_window);
    }
    else
    {
      // Playback has no drawable for it yet, so the tick still runs but
      // records nothing: a recorded frame can never be dropped.
      s_app->onDraw(s_window, nullptr, elapsed);
      s_deferredIdle = true;
    }
  }
  else if (auto* frame = s_window->beginFrame())
  {
    s_app->onDraw(s_window, frame, elapsed);
    s_window->endFrame(frame);
  }

  s_renderingFrame = false;
}

// --------------------------------------------------------------------------
// Key translation (Win32 VK → evi::KeyCode).
// --------------------------------------------------------------------------
static evi::KeyCode translateVK(WPARAM vk)
{
  if (vk >= 'A' && vk <= 'Z')
    return static_cast<evi::KeyCode>(
        static_cast<uint32_t>(evi::KeyCode::A) + (vk - 'A'));
  if (vk >= '0' && vk <= '9')
    return static_cast<evi::KeyCode>(
        static_cast<uint32_t>(evi::KeyCode::Num0) + (vk - '0'));
  switch (vk)
  {
    case VK_OEM_COMMA:
      return evi::KeyCode::Comma;
    case VK_SPACE:
      return evi::KeyCode::Space;
    case VK_RETURN:
      return evi::KeyCode::Enter;
    case VK_TAB:
      return evi::KeyCode::Tab;
    case VK_BACK:
      return evi::KeyCode::Backspace;
    case VK_ESCAPE:
      return evi::KeyCode::Escape;
    case VK_LEFT:
      return evi::KeyCode::Left;
    case VK_RIGHT:
      return evi::KeyCode::Right;
    case VK_UP:
      return evi::KeyCode::Up;
    case VK_DOWN:
      return evi::KeyCode::Down;
    case VK_DELETE:
      return evi::KeyCode::Delete;
    case VK_INSERT:
      return evi::KeyCode::Insert;
    case VK_HOME:
      return evi::KeyCode::Home;
    case VK_END:
      return evi::KeyCode::End;
    case VK_PRIOR:
      return evi::KeyCode::PageUp;
    case VK_NEXT:
      return evi::KeyCode::PageDown;
    case VK_F1:
      return evi::KeyCode::F1;
    case VK_F2:
      return evi::KeyCode::F2;
    case VK_F3:
      return evi::KeyCode::F3;
    case VK_F4:
      return evi::KeyCode::F4;
    case VK_F5:
      return evi::KeyCode::F5;
    case VK_F6:
      return evi::KeyCode::F6;
    case VK_F7:
      return evi::KeyCode::F7;
    case VK_F8:
      return evi::KeyCode::F8;
    case VK_F9:
      return evi::KeyCode::F9;
    case VK_F10:
      return evi::KeyCode::F10;
    case VK_F11:
      return evi::KeyCode::F11;
    case VK_F12:
      return evi::KeyCode::F12;
    case VK_SHIFT:
      return evi::KeyCode::LeftShift;
    case VK_CONTROL:
      return evi::KeyCode::LeftControl;
    case VK_MENU:
      return evi::KeyCode::LeftAlt;
    default:
      return evi::KeyCode::Unknown;
  }
}

// The scancode, with its extended bit, names the physical key; the virtual
// key can change under a held one (a keypad key goes down as VK_NUMPAD1 and
// up as VK_END if Num Lock flips). Injected input may carry no scancode, so
// its virtual key stands in, above the scancode range. Both Shifts are one
// key, since Windows reports only the last one's release.
static uint32_t physicalKey(WPARAM vk, LPARAM lp)
{
  if (vk == VK_SHIFT)
  {
    return 0x2A;
  }
  uint32_t scancode = (uint32_t)(lp >> 16) & 0x1FF;
  return scancode != 0 ? scancode : 0x200 | (uint32_t)vk;
}

static evi::ModifierKeys currentModifiers()
{
  evi::ModifierKeys m = evi::ModifierKeys::None;
  if (GetKeyState(VK_SHIFT) & 0x8000)
    m = m | evi::ModifierKeys::Shift;
  if (GetKeyState(VK_CONTROL) & 0x8000)
    m = m | evi::ModifierKeys::Control;
  if (GetKeyState(VK_MENU) & 0x8000)
    m = m | evi::ModifierKeys::Alt;
  return m;
}

// --------------------------------------------------------------------------
// WndProc
// --------------------------------------------------------------------------
// Buttons held, so a drag can capture the mouse: without capture a release
// outside the client area reaches no one, and the exit the drag deferred
// could never be delivered.
static int s_buttonsDown = 0;

static void beginButton(HWND hwnd)
{
  if (s_buttonsDown++ == 0)
  {
    SetCapture(hwnd);
  }
}

// The exit a drag held back, once the drag is over one way or another:
// reported only if the pointer is outside the client area by then.
static void exitIfOutside(HWND hwnd)
{
  POINT pt;
  RECT client;
  if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt) &&
      GetClientRect(hwnd, &client) && !PtInRect(&client, pt) &&
      s_app != nullptr && s_window != nullptr)
  {
    s_app->onPointerExit(s_window);
  }
}

// The last release ends the capture.
static void endButton(HWND hwnd)
{
  if (s_buttonsDown == 0 || --s_buttonsDown > 0)
  {
    return;
  }
  ReleaseCapture();
  exitIfOutside(hwnd);
}

// Windows took the capture away mid-drag (Alt-Tab, a modal, another window
// calling SetCapture): the releases will never arrive, so the drag is over
// as far as this window can tell.
static void captureLost(HWND hwnd)
{
  if (s_buttonsDown == 0)
  {
    return;
  }
  s_buttonsDown = 0;
  exitIfOutside(hwnd);
}

// One move for all an unadjusted lock's mouse reported since the last.
static void sendLockedMovement(HWND hwnd)
{
  POINT at = {}, movement = {};
  if (s_window == nullptr || !evi::takeLockedMovement(hwnd, &at, &movement))
  {
    return;
  }
  const float dpi = s_window->dpiScale();
  evi::PointerEvent e{
      .x = (float)at.x / dpi,
      .y = (float)at.y / dpi,
      .modifiers = currentModifiers(),
      .movementX = (float)movement.x / dpi,
      .movementY = (float)movement.y / dpi};
  s_app->onPointerMove(s_window, e);
}

static evi::PointerEvent buttonEvent(
    HWND hwnd,
    LPARAM lp,
    evi::PointerButton button)
{
  // A press comes after the moves before it.
  sendLockedMovement(hwnd);
  POINT at = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
  evi::lockedPointerPosition(hwnd, &at);
  const float dpi = s_window->dpiScale();
  return {
      .x = (float)at.x / dpi,
      .y = (float)at.y / dpi,
      .button = button,
      .modifiers = currentModifiers()};
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
  if (!s_app)
    return DefWindowProcW(hwnd, msg, wp, lp);

  switch (msg)
  {
    case WM_CLOSE:
      s_shouldClose = true;
      return 0;

    case WM_SIZE:
    {
      uint32_t w = LOWORD(lp);
      uint32_t h = HIWORD(lp);
      if (s_window && w > 0 && h > 0)
      {
        // Playback holds a drawable of the old size, and reads the surface
        // off thread, so it goes quiet before the size changes under it.
        if (auto* presenter = eviPresenter())
        {
          presenter->drain();
          s_window->resizeSurface();
        }
        evi::ResizeEvent e{
            .width = w,
            .height = h,
            .dpiScale = s_window->dpiScale()};
        s_app->onResize(s_window, e);
        // Present at the new size now rather than when the drag ends.
        renderOneFrame();
      }
      return 0;
    }

    // WM_SIZE only arrives while the pointer moves; the timer keeps
    // frames coming when the drag pauses so animation does not freeze.
    case WM_ENTERSIZEMOVE:
      SetTimer(hwnd, kResizeTimerId, USER_TIMER_MINIMUM, nullptr);
      return 0;

    case WM_EXITSIZEMOVE:
      KillTimer(hwnd, kResizeTimerId);
      return 0;

    case WM_TIMER:
      if (wp == kResizeTimerId)
      {
        renderOneFrame();
        return 0;
      }
      break;

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    {
      // A down for a key already held is a repeat, the second Shift
      // included, so each down still gets one up.
      evi::KeyCode key = translateVK(wp);
      evi::KeyboardEvent e{
          .key = key,
          .modifiers = currentModifiers(),
          .isRepeat = !s_heldKeys.press(physicalKey(wp, lp), key)};
      s_app->onKeyDown(s_window, e);
      return 0;
    }

    case WM_KEYUP:
    case WM_SYSKEYUP:
    {
      std::optional<evi::KeyCode> key = s_heldKeys.release(physicalKey(wp, lp));
      if (key)
      {
        evi::KeyboardEvent e{.key = *key, .modifiers = currentModifiers()};
        s_app->onKeyUp(s_window, e);
      }
      return 0;
    }

    // TranslateMessage turns key presses into UTF-16 code units. Not
    // WM_SYSCHAR: Alt combos are shortcuts, and leaving it to
    // DefWindowProc keeps the system's own handling of them.
    case WM_CHAR:
    {
      wchar_t unit = (wchar_t)wp;
      wchar_t utf16[2];
      int count = 0;
      if (unit >= 0xD800 && unit <= 0xDBFF)
      {
        // Lead half of a non-BMP character; the tail follows in the
        // next message.
        s_highSurrogate = unit;
        return 0;
      }
      if (unit >= 0xDC00 && unit <= 0xDFFF)
      {
        if (s_highSurrogate == 0)
        {
          return 0; // tail with no lead; nothing to encode
        }
        utf16[0] = s_highSurrogate;
        utf16[1] = unit;
        count = 2;
        s_highSurrogate = 0;
      }
      else
      {
        // Control characters are not typing. Ctrl+key arrives here as
        // the matching control code, so shortcuts stay out of the text
        // stream -- what macOS gets by skipping while Command is held.
        if (unit < 0x20 || unit == 0x7f)
        {
          return 0;
        }
        s_highSurrogate = 0;
        utf16[0] = unit;
        count = 1;
      }

      // One code point: four UTF-8 bytes at most, plus a terminator.
      char utf8[8] = {};
      int bytes = WideCharToMultiByte(
          CP_UTF8,
          0,
          utf16,
          count,
          utf8,
          sizeof(utf8) - 1,
          nullptr,
          nullptr);
      if (bytes > 0)
      {
        utf8[bytes] = '\0';
        s_app->onTextInput(s_window, utf8);
      }
      return 0;
    }

    case WM_LBUTTONDOWN:
      beginButton(hwnd);
      s_app->onPointerDown(
          s_window,
          buttonEvent(hwnd, lp, evi::PointerButton::Left));
      return 0;

    case WM_LBUTTONUP:
      s_app->onPointerUp(
          s_window,
          buttonEvent(hwnd, lp, evi::PointerButton::Left));
      endButton(hwnd);
      return 0;

    case WM_RBUTTONDOWN:
      beginButton(hwnd);
      s_app->onPointerDown(
          s_window,
          buttonEvent(hwnd, lp, evi::PointerButton::Right));
      return 0;

    case WM_RBUTTONUP:
      s_app->onPointerUp(
          s_window,
          buttonEvent(hwnd, lp, evi::PointerButton::Right));
      endButton(hwnd);
      return 0;

    case WM_MOUSEMOVE:
    {
      // WM_MOUSELEAVE only arrives once asked for, and the request
      // expires with each leave, so re-arm on every move.
      TRACKMOUSEEVENT track = {};
      track.cbSize = sizeof(track);
      track.dwFlags = TME_LEAVE;
      track.hwndTrack = hwnd;
      TrackMouseEvent(&track);
      POINT at = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      POINT movement = {};
      if (!evi::lockedPointerMove(hwnd, &at, &movement))
      {
        return 0;
      }
      const float dpi = s_window->dpiScale();
      evi::PointerEvent e{
          .x = (float)at.x / dpi,
          .y = (float)at.y / dpi,
          .modifiers = currentModifiers(),
          .movementX = (float)movement.x / dpi,
          .movementY = (float)movement.y / dpi};
      s_app->onPointerMove(s_window, e);
      return 0;
    }

    case WM_INPUT:
      evi::addLockedMovement((HRAWINPUT)lp);
      break;

    case WM_CAPTURECHANGED:
    {
      // Our own ReleaseCapture lands here too, after endButton has
      // already zeroed the count, so only a revocation does anything.
      if ((HWND)lp != hwnd)
      {
        captureLost(hwnd);
      }
      return 0;
    }

    case WM_SETFOCUS:
      s_app->onWindowFocus(s_window, true);
      break;

    case WM_KILLFOCUS:
      s_heldKeys.releaseAll(s_app, s_window);
      // Whatever the app does, an unfocused window keeps no cursor.
      evi::setPointerLock(false);
      s_app->onWindowFocus(s_window, false);
      break;

    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT)
      {
        evi::applyClientCursor();
        return TRUE;
      }
      break;

    case WM_MOUSELEAVE:
    {
      // Mid-drag the leave is held (endButton delivers it after the
      // release if the pointer is still outside); otherwise it is the
      // exit.
      if (s_buttonsDown == 0)
      {
        s_app->onPointerExit(s_window);
      }
      return 0;
    }

    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    {
      POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd, &pt);
      float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) /
                    WHEEL_DELTA;
      const float dpi = s_window->dpiScale();
      // Tilting right moves content left, the opposite of evi's sense.
      evi::PointerEvent e{
          .x = (float)pt.x / dpi,
          .y = (float)pt.y / dpi,
          .scrollX = msg == WM_MOUSEHWHEEL ? -delta : 0,
          .scrollY = msg == WM_MOUSEWHEEL ? delta : 0,
          .modifiers = currentModifiers()};
      s_app->onScroll(s_window, e);
      return 0;
    }

    default:
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// --------------------------------------------------------------------------
// Process icon
// --------------------------------------------------------------------------
namespace
{
using Microsoft::WRL::ComPtr;

// Straight alpha RGBA resampled to a size square HICON.
HICON makeIcon(
    const uint8_t* rgba,
    uint32_t width,
    uint32_t height,
    uint32_t size)
{
  BITMAPINFO info = {};
  info.bmiHeader.biSize = sizeof(info.bmiHeader);
  info.bmiHeader.biWidth = (LONG)size;
  // Negative for top row first.
  info.bmiHeader.biHeight = -(LONG)size;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  uint8_t* bgra = nullptr;
  HBITMAP color = CreateDIBSection(
      nullptr,
      &info,
      DIB_RGB_COLORS,
      (void**)&bgra,
      nullptr,
      0);
  if (color == nullptr)
  {
    return nullptr;
  }
  std::vector<uint8_t> pixels = evi::resampleIcon(rgba, width, height, size);
  for (size_t i = 0; i < pixels.size(); i += 4)
  {
    bgra[i] = pixels[i + 2];
    bgra[i + 1] = pixels[i + 1];
    bgra[i + 2] = pixels[i];
    bgra[i + 3] = pixels[i + 3];
  }
  HBITMAP mask = CreateBitmap((int)size, (int)size, 1, 1, nullptr);
  ICONINFO iconInfo = {};
  iconInfo.fIcon = TRUE;
  iconInfo.hbmMask = mask;
  iconInfo.hbmColor = color;
  HICON icon = CreateIconIndirect(&iconInfo);
  DeleteObject(mask);
  DeleteObject(color);
  return icon;
}

// App::iconPng through the platform's decoder, so evi carries none of its
// own. Straight alpha RGBA, or empty.
std::vector<uint8_t> decodePng(
    rive::Span<const uint8_t> png,
    uint32_t& width,
    uint32_t& height)
{
  ComPtr<IWICImagingFactory> factory;
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(CoCreateInstance(
          CLSID_WICImagingFactory,
          nullptr,
          CLSCTX_INPROC_SERVER,
          IID_PPV_ARGS(&factory))) ||
      FAILED(factory->CreateStream(&stream)) ||
      FAILED(
          stream->InitializeFromMemory((BYTE*)png.data(), (DWORD)png.size())) ||
      FAILED(factory->CreateDecoderFromStream(
          stream.Get(),
          nullptr,
          WICDecodeMetadataCacheOnDemand,
          &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)) ||
      FAILED(factory->CreateFormatConverter(&converter)) ||
      FAILED(converter->Initialize(
          frame.Get(),
          GUID_WICPixelFormat32bppRGBA,
          WICBitmapDitherTypeNone,
          nullptr,
          0.0,
          WICBitmapPaletteTypeCustom)) ||
      FAILED(converter->GetSize(&width, &height)) || width == 0 || height == 0)
  {
    return {};
  }
  std::vector<uint8_t> rgba((size_t)width * height * 4);
  if (FAILED(
          converter
              ->CopyPixels(nullptr, width * 4, (UINT)rgba.size(), rgba.data())))
  {
    return {};
  }
  return rgba;
}

// One primary window and no secondaries; what it hosts is the icon the
// taskbar and Alt-Tab show for it.
class WinWindowHost : public evi::WindowHost
{
public:
  explicit WinWindowHost(HWND hwnd) : m_hwnd(hwnd) {}
  ~WinWindowHost()
  {
    for (HICON icon : m_icons)
    {
      if (icon != nullptr)
      {
        DestroyIcon(icon);
      }
    }
  }

  evi::WindowCapabilities capabilities() const override { return {}; }
  evi::Window* createWindow(const evi::WindowDesc&) override { return nullptr; }
  void closeWindow(evi::Window*) override {}
  void activateWindow(evi::Window*) override
  {
    if (IsIconic(m_hwnd))
    {
      ShowWindow(m_hwnd, SW_RESTORE);
    }
    SetForegroundWindow(m_hwnd);
  }

  void setProcessIcon(const uint8_t* rgba, uint32_t width, uint32_t height)
      override
  {
    if (rgba == nullptr || width == 0 || height == 0)
    {
      return;
    }
    const UINT dpi = GetDpiForWindow(m_hwnd);
    const WPARAM kinds[] = {ICON_BIG, ICON_SMALL};
    const int metrics[] = {SM_CXICON, SM_CXSMICON};
    for (int i = 0; i < 2; i++)
    {
      const uint32_t size = GetSystemMetricsForDpi(metrics[i], dpi);
      HICON icon = makeIcon(rgba, width, height, size);
      if (icon == nullptr)
      {
        continue;
      }
      SendMessageW(m_hwnd, WM_SETICON, kinds[i], (LPARAM)icon);
      if (m_icons[i] != nullptr)
      {
        DestroyIcon(m_icons[i]);
      }
      m_icons[i] = icon;
    }
  }

private:
  HWND m_hwnd;
  HICON m_icons[2] = {nullptr, nullptr};
};
} // namespace

// --------------------------------------------------------------------------
// Argument parsing
// --------------------------------------------------------------------------
#include "../evi_args.hpp"
using evi::EviArgs;
using evi::parseEviArgs;

// --------------------------------------------------------------------------
// main
// --------------------------------------------------------------------------
int main(int argc, const char* argv[])
{
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  EviArgs eviArgs = parseEviArgs(argc, argv);

  auto app = evi_make_app();
  if (!app->onArgs(rive::Span<const char*>(
          eviArgs.appArgs.data(),
          eviArgs.appArgs.size())))
  {
    fprintf(stderr, "App rejected arguments.\n");
    return 1;
  }
  evi::applyHeadlessRequest(eviArgs, *app);
  evi::applyPreferredBackend(eviArgs, *app);

  // Default to D3D12 on Windows.
  if (eviArgs.backend == evi::Backend::Default)
    eviArgs.backend = evi::Backend::D3D12;
  if (eviArgs.backend != evi::Backend::D3D11 &&
      eviArgs.backend != evi::Backend::D3D12)
  {
    fprintf(
        stderr,
        "Windows supports D3D11 and D3D12 backends (got '%s').\n",
        evi::backendName(eviArgs.backend));
    return 1;
  }

  auto gc = evi::GraphicsContext::make(eviArgs.backend);
  if (!gc)
  {
    fprintf(stderr, "Failed to create graphics context.\n");
    return 1;
  }

  if (!loadResourcesSync(app.get()))
  {
    fprintf(stderr, "Failed to load resources.\n");
    return 1;
  }

  if (eviArgs.headless)
  {
    // ---- Headless mode: offscreen window, run onDraw, exit ----
    evi::OffscreenWindowDesc desc;
    desc.width = eviArgs.headlessWidth;
    desc.height = eviArgs.headlessHeight;
    auto window = gc->createOffscreenWindow(desc);
    if (!window)
    {
      fprintf(stderr, "Failed to create offscreen window.\n");
      return 1;
    }

    app->onCreate(gc.get(), window.get());

    // Signal "go" — app drives its own beginFrame/endFrame loop.
    app->onDraw(window.get(), nullptr, 0.0);

    app->onDestroy();
    return 0;
  }

  // Register window class.
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = WndProc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
  wc.lpszClassName = L"EviWindow";
  RegisterClassExW(&wc);

  DWORD style = WS_OVERLAPPEDWINDOW;
  RECT rect = {0, 0, 640, 480};
  int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
  if (app->wantsFullscreen())
  {
    // A borderless window over the display, the way games go fullscreen
    // without taking the mode.
    style = WS_POPUP;
    rect = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    x = y = 0;
  }
  AdjustWindowRect(&rect, style, FALSE);

  HWND hwnd = CreateWindowExW(
      0,
      L"EviWindow",
      L"",
      style,
      x,
      y,
      rect.right - rect.left,
      rect.bottom - rect.top,
      nullptr,
      nullptr,
      GetModuleHandleW(nullptr),
      nullptr);
  evi::setHwndTitle(hwnd, app->windowTitle());

  RECT clientRect;
  GetClientRect(hwnd, &clientRect);
  uint32_t w = static_cast<uint32_t>(clientRect.right);
  uint32_t h = static_cast<uint32_t>(clientRect.bottom);

  // Create backend-specific window.
  std::unique_ptr<evi::Window> window;
#if defined(EVI_BACKEND_D3D12)
  if (eviArgs.backend == evi::Backend::D3D12)
  {
    window = static_cast<evi::D3D12GraphicsContext*>(gc.get())
                 ->createWindowWithHWND(hwnd, w, h);
  }
#endif
#if defined(EVI_BACKEND_D3D11)
  if (eviArgs.backend == evi::Backend::D3D11)
  {
    window = static_cast<evi::D3D11GraphicsContext*>(gc.get())
                 ->createWindowWithHWND(hwnd, w, h);
  }
#endif
  if (!window)
  {
    fprintf(stderr, "Failed to create window.\n");
    return 1;
  }

  WinWindowHost windowHost(hwnd);
  app->setWindowHost(&windowHost);
  // A bare executable has no icon resource, so the taskbar would show the
  // stock application icon. The app can hand one over instead.
  rive::Span<const uint8_t> iconPng = app->iconPng();
  if (!iconPng.empty())
  {
    // WIC is COM, and this decode is the only COM use on this thread.
    HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    uint32_t iconWidth = 0, iconHeight = 0;
    std::vector<uint8_t> rgba = decodePng(iconPng, iconWidth, iconHeight);
    windowHost.setProcessIcon(rgba.data(), iconWidth, iconHeight);
    if (SUCCEEDED(com))
    {
      CoUninitialize();
    }
  }

  s_app = app.get();
  s_window = window.get();
  s_gc = gc.get();
  // First, as audio the app opens would claim the thread for another COM model.
  auto fileDrops = std::make_unique<evi::FileDrops>(
      hwnd,
      app.get(),
      window.get());
  app->onCreate(gc.get(), window.get());

  // After onCreate so the first delta is a frame rather than the whole
  // startup, and before s_appReady so it is running by the time anything
  // can draw -- ShowWindow below dispatches WM_SIZE synchronously.
  QueryPerformanceFrequency(&s_freq);
  QueryPerformanceCounter(&s_lastTime);
  s_appReady = true;

  ShowWindow(hwnd, SW_SHOW);
  UpdateWindow(hwnd);

  s_wakeHwnd = hwnd;
  evi::setMainThreadWaker(wakeMainThread);
  if (auto* presenter = eviPresenter())
  {
    presenter->setWake(wakeMainThread);
  }
  while (!s_shouldClose)
  {
    if (s_deferredIdle)
    {
      // Ends the instant a message arrives, and playback posts one once
      // it can take a frame again.
      MsgWaitForMultipleObjectsEx(
          0,
          nullptr,
          INFINITE,
          QS_ALLINPUT,
          MWMO_INPUTAVAILABLE);
    }
    else if (s_idle)
    {
      double timeout = app->idleTimeout();
      DWORD milliseconds = timeout < 0
                               ? INFINITE
                               : static_cast<DWORD>(timeout * 1000.0 + 1.0);
      MsgWaitForMultipleObjectsEx(
          0,
          nullptr,
          milliseconds,
          QS_ALLINPUT,
          MWMO_INPUTAVAILABLE);
    }
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
    {
      if (msg.message == WM_QUIT)
      {
        s_shouldClose = true;
        break;
      }
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }

    if (s_shouldClose)
      break;

    sendLockedMovement(hwnd);
    evi::pollGamepads(s_app, s_window);
    renderOneFrame();
  }

  evi::setMainThreadWaker(nullptr);
  evi::setPointerLock(false);
  fileDrops.reset();
  // Playback is the thread on the device under deferred, so it goes quiet
  // before the app lets its resources go, and lets the window go after.
  if (auto* presenter = eviPresenter())
  {
    presenter->drain();
  }
  app->onDestroy();
  if (auto* presenter = eviPresenter())
  {
    presenter->removeWindow(window.get());
  }
  app->setWindowHost(nullptr);
  s_app = nullptr;
  s_window = nullptr;
  s_gc = nullptr;

  DestroyWindow(hwnd);
  return 0;
}

#endif // EVI_PLATFORM_WINDOWS && !TESTING
