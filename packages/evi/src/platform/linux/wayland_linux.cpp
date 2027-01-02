#if defined(EVI_PLATFORM_LINUX) && !defined(TESTING)

// Keeps eglplatform.h on Wayland types, since its X11 default drags in
// macros that collide with evi's enums.
#define WL_EGL_PLATFORM 1

#include "wayland_linux.hpp"

#include "evi/app.hpp"
#include "evi/backend.hpp"
#include "evi/window_host.hpp"
#include "../../backend/gl/graphics_context_gl.h"
#if defined(EVI_BACKEND_VK)
#include "../../backend/vulkan/graphics_context_vulkan.h"
#include "rive_vk_bootstrap/vulkan_instance.hpp"
#endif
#include "../evi_args.hpp"
#include "../held_keys.hpp"
#include "../icon_resample.hpp"
#include "../main_thread_tasks.hpp"
#include "file_drop_linux.hpp"
#include "gamepad_linux.h"
#include "icon_linux.hpp"
#include "linux_egl.hpp"
#include "linux_keys.hpp"
#include "wake_linux.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-client.h>
#include <wayland-egl.h>
#if defined(EVI_BACKEND_VK)
#include <vulkan/vulkan_wayland.h>
#endif
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon.h>
#ifdef RIVE_DESKTOP_GL
#include "glad_custom.h"
#endif

#include "wayland/protocols/cursor-shape-v1-client-protocol.h"
#include "wayland/protocols/fractional-scale-v1-client-protocol.h"
#include "wayland/protocols/pointer-constraints-unstable-v1-client-protocol.h"
#include "wayland/protocols/relative-pointer-unstable-v1-client-protocol.h"
#include "wayland/protocols/text-input-unstable-v3-client-protocol.h"
#include "wayland/protocols/viewporter-client-protocol.h"
#include "wayland/protocols/xdg-decoration-unstable-v1-client-protocol.h"
#include "wayland/protocols/xdg-shell-client-protocol.h"
#include "wayland/protocols/xdg-toplevel-icon-v1-client-protocol.h"

extern bool loadResourcesSync(evi::App* app);

namespace evi
{
namespace
{
constexpr uint32_t kDefaultWidth = 640;
constexpr uint32_t kDefaultHeight = 480;
// A hidden window gets no frame callbacks, and the app still has to tick.
constexpr double kHiddenTickInterval = 0.1;
// Pixels per wheel notch when the compositor gives no discrete steps.
constexpr double kPixelsPerNotch = 15.0;
constexpr double kClipboardTimeout = 1.0;

constexpr uintptr_t kOfferUtf8 = 1;
constexpr uintptr_t kOfferPlain = 2;
constexpr uintptr_t kOfferFiles = 4;

struct State
{
  wl_display* display = nullptr;
  wl_registry* registry = nullptr;
  wl_compositor* compositor = nullptr;
  uint32_t compositorVersion = 0;
  xdg_wm_base* wmBase = nullptr;
  wl_seat* seat = nullptr;
  wl_pointer* pointer = nullptr;
  wl_keyboard* keyboard = nullptr;
  wl_data_device_manager* dataDeviceManager = nullptr;
  wl_data_device* dataDevice = nullptr;
  zxdg_decoration_manager_v1* decorationManager = nullptr;
  wp_fractional_scale_manager_v1* fractionalScaleManager = nullptr;
  wp_viewporter* viewporter = nullptr;
  wp_cursor_shape_manager_v1* cursorShapeManager = nullptr;
  wp_cursor_shape_device_v1* cursorShapeDevice = nullptr;
  zwp_pointer_constraints_v1* pointerConstraints = nullptr;
  zwp_relative_pointer_manager_v1* relativePointerManager = nullptr;
  // Both live from the ask for a lock until it ends.
  zwp_locked_pointer_v1* lockedPointer = nullptr;
  zwp_relative_pointer_v1* relativePointer = nullptr;
  // The compositor grants the lock some time after the ask, if at all.
  bool pointerLocked = false;
  zwp_text_input_manager_v3* textInputManager = nullptr;
  zwp_text_input_v3* textInput = nullptr;
  wl_shm* shm = nullptr;
  xdg_toplevel_icon_manager_v1* iconManager = nullptr;
  // The sizes the compositor asked for, in surface-local pixels.
  std::vector<int32_t> iconSizes;
  // Behind the toplevel icon; the compositor takes them up at the commit,
  // so they live until the next icon replaces them.
  std::vector<wl_buffer*> iconBuffers;

  wl_surface* surface = nullptr;
  xdg_surface* xdgSurface = nullptr;
  xdg_toplevel* toplevel = nullptr;
  zxdg_toplevel_decoration_v1* decoration = nullptr;
  wp_fractional_scale_v1* fractionalScale = nullptr;
  wp_viewport* viewport = nullptr;
  wl_egl_window* eglWindow = nullptr;

  xkb_context* xkb = nullptr;
  xkb_keymap* keymap = nullptr;
  xkb_state* xkbState = nullptr;
  xkb_compose_table* composeTable = nullptr;
  xkb_compose_state* compose = nullptr;

  uint32_t logicalWidth = kDefaultWidth;
  uint32_t logicalHeight = kDefaultHeight;
  // The largest size the compositor says fits, from xdg_toplevel.bounds.
  // Zero until it tells us, and it may never.
  uint32_t boundsWidth = 0;
  uint32_t boundsHeight = 0;
  double scale = 1.0;
  bool configured = false;
  bool sizeDirty = false;
  bool running = true;

  uint32_t pointerSerial = 0;
  // The last input serial, which selection ownership has to cite.
  uint32_t inputSerial = 0;
  double pointerX = 0;
  double pointerY = 0;
  double stepX = 0;
  double stepY = 0;
  // Set by axis_source, sticky for the sequence; axis_stop marks a finger
  // lifting, which a wheel never reports.
  uint32_t axisSource = WL_POINTER_AXIS_SOURCE_WHEEL;
  // Bit per wl_pointer axis: which axes this gesture has moved, and which
  // have reported axis_stop. Wayland stops each axis on its own.
  uint32_t axisActive = 0;
  uint32_t axisStopped = 0;
  double pixelX = 0;
  double pixelY = 0;

  int32_t repeatRate = 25;
  int32_t repeatDelay = 600;
  bool repeatArmed = false;
  double repeatDue = 0;
  uint32_t repeatKeycode = 0;
  KeyboardEvent repeatEvent;
  std::string repeatText;
  HeldKeys heldKeys;

  wl_data_source* source = nullptr;
  std::string ownedText;
  wl_data_offer* offer = nullptr;
  wl_data_offer* dragOffer = nullptr;
  uint32_t dragSerial = 0;
  uint32_t dragAction = 0;
  bool dragAccepted = false;
  double dragX = 0;
  double dragY = 0;
  std::string commitText;
  bool commitPending = false;

  CursorShape cursorShape = CursorShape::arrow;
  bool frameDue = true;
  double frameRequested = 0;

  App* app = nullptr;
  Window* window = nullptr;
};
State s;

template <typename T, typename Destroy> void destroy(T*& object, Destroy fn)
{
  if (object != nullptr)
  {
    fn(object);
    object = nullptr;
  }
}

double now()
{
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec / 1e9;
}

int32_t bufferWidth() { return (int32_t)(s.logicalWidth * s.scale + 0.5); }
int32_t bufferHeight() { return (int32_t)(s.logicalHeight * s.scale + 0.5); }

// The buffer size as the render thread may read it, width in the high half.
std::atomic<uint64_t> publishedBufferSize{0};

// Sizes the buffer for the logical size and scale. The viewport keeps the
// compositor mapping fractional buffers back onto logical points.
void applySize()
{
  int32_t width = bufferWidth();
  int32_t height = bufferHeight();
  publishedBufferSize = (uint64_t)width << 32 | (uint32_t)height;
  if (s.eglWindow != nullptr)
  {
    wl_egl_window_resize(s.eglWindow, width, height, 0, 0);
  }
  if (s.viewport != nullptr)
  {
    wp_viewport_set_destination(
        s.viewport,
        (int32_t)s.logicalWidth,
        (int32_t)s.logicalHeight);
  }
  else if (s.compositorVersion >= 3)
  {
    wl_surface_set_buffer_scale(s.surface, (int32_t)s.scale);
  }
  if (s.app != nullptr && s.window != nullptr)
  {
    s.app->onResize(
        s.window,
        ResizeEvent{
            .width = (uint32_t)width,
            .height = (uint32_t)height,
            .dpiScale = (float)s.scale});
  }
}

ModifierKeys modifiers()
{
  ModifierKeys m = ModifierKeys::None;
  if (s.xkbState == nullptr)
  {
    return m;
  }
  auto active = [&](const char* name) {
    return xkb_state_mod_name_is_active(
               s.xkbState,
               name,
               XKB_STATE_MODS_EFFECTIVE) > 0;
  };
  if (active(XKB_MOD_NAME_SHIFT))
    m = m | ModifierKeys::Shift;
  if (active(XKB_MOD_NAME_CTRL))
    m = m | ModifierKeys::Control;
  if (active(XKB_MOD_NAME_ALT))
    m = m | ModifierKeys::Alt;
  if (active(XKB_MOD_NAME_LOGO))
    m = m | ModifierKeys::Super;
  return m;
}

// The text a key press produces, with dead keys and compose sequences
// folded in.
std::string composeText(uint32_t keycode, xkb_keysym_t sym)
{
  char buffer[64] = {};
  if (s.compose != nullptr)
  {
    xkb_compose_state_feed(s.compose, sym);
    switch (xkb_compose_state_get_status(s.compose))
    {
      case XKB_COMPOSE_COMPOSED:
        xkb_compose_state_get_utf8(s.compose, buffer, sizeof(buffer));
        xkb_compose_state_reset(s.compose);
        break;
      case XKB_COMPOSE_COMPOSING:
      case XKB_COMPOSE_CANCELLED:
        return std::string();
      case XKB_COMPOSE_NOTHING:
        xkb_state_key_get_utf8(s.xkbState, keycode, buffer, sizeof(buffer));
        break;
    }
  }
  else
  {
    xkb_state_key_get_utf8(s.xkbState, keycode, buffer, sizeof(buffer));
  }
  // Control characters are not typing.
  if ((unsigned char)buffer[0] < 0x20 || buffer[0] == 0x7f)
  {
    return std::string();
  }
  return buffer;
}

wp_cursor_shape_device_v1_shape cursorShapeOf(CursorShape shape)
{
  switch (shape)
  {
    case CursorShape::resizeHorizontal:
      return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE;
    case CursorShape::resizeVertical:
      return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE;
    case CursorShape::notAllowed:
      return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NOT_ALLOWED;
    case CursorShape::text:
      return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT;
    case CursorShape::grab:
      return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRAB;
    case CursorShape::grabbing:
      return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRABBING;
    case CursorShape::pointer:
      return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER;
    case CursorShape::arrow:
    case CursorShape::hidden:
      break;
  }
  return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
}

void applyCursor()
{
  if (s.pointer == nullptr || s.pointerSerial == 0)
  {
    return;
  }
  if (s.cursorShape == CursorShape::hidden || s.pointerLocked)
  {
    wl_pointer_set_cursor(s.pointer, s.pointerSerial, nullptr, 0, 0);
    return;
  }
  if (s.cursorShapeDevice == nullptr)
  {
    return;
  }
  wp_cursor_shape_device_v1_set_shape(
      s.cursorShapeDevice,
      s.pointerSerial,
      cursorShapeOf(s.cursorShape));
}

void ensureCursorDevice()
{
  if (s.cursorShapeDevice == nullptr && s.cursorShapeManager != nullptr &&
      s.pointer != nullptr)
  {
    s.cursorShapeDevice = wp_cursor_shape_manager_v1_get_pointer(
        s.cursorShapeManager,
        s.pointer);
  }
}

// --------------------------------------------------------------------------
// Frame callback
// --------------------------------------------------------------------------
void onFrameDone(void*, wl_callback* callback, uint32_t)
{
  wl_callback_destroy(callback);
  s.frameDue = true;
}
const wl_callback_listener kFrameListener = {onFrameDone};

// --------------------------------------------------------------------------
// Shell
// --------------------------------------------------------------------------
void onPing(void*, xdg_wm_base* base, uint32_t serial)
{
  xdg_wm_base_pong(base, serial);
}
const xdg_wm_base_listener kWmBaseListener = {onPing};

void onSurfaceConfigure(void*, xdg_surface* surface, uint32_t serial)
{
  xdg_surface_ack_configure(surface, serial);
  s.configured = true;
  if (s.sizeDirty)
  {
    s.sizeDirty = false;
    applySize();
  }
}
const xdg_surface_listener kXdgSurfaceListener = {onSurfaceConfigure};

void onToplevelConfigure(
    void*,
    xdg_toplevel*,
    int32_t width,
    int32_t height,
    wl_array*)
{
  if (width > 0 && height > 0 &&
      ((uint32_t)width != s.logicalWidth ||
       (uint32_t)height != s.logicalHeight))
  {
    s.logicalWidth = (uint32_t)width;
    s.logicalHeight = (uint32_t)height;
    s.sizeDirty = true;
  }
}
void onToplevelClose(void*, xdg_toplevel*)
{
  if (s.app == nullptr || s.app->onWindowClose(s.window))
  {
    s.running = false;
  }
}
void onToplevelBounds(void*, xdg_toplevel*, int32_t width, int32_t height)
{
  s.boundsWidth = width > 0 ? (uint32_t)width : 0;
  s.boundsHeight = height > 0 ? (uint32_t)height : 0;
}
void onToplevelCapabilities(void*, xdg_toplevel*, wl_array*) {}
void onIconSize(void*, xdg_toplevel_icon_manager_v1*, int32_t size)
{
  // The compositor's to invent, so only a size a buffer can hold is kept.
  if (size > 0 && size <= (int32_t)kMaxIconSize)
  {
    s.iconSizes.push_back(size);
  }
}
void onIconDone(void*, xdg_toplevel_icon_manager_v1*) {}
const xdg_toplevel_icon_manager_v1_listener kIconManagerListener = {
    onIconSize,
    onIconDone};

const xdg_toplevel_listener kToplevelListener = {
    onToplevelConfigure,
    onToplevelClose,
    onToplevelBounds,
    onToplevelCapabilities};

void onDecorationConfigure(void*, zxdg_toplevel_decoration_v1*, uint32_t) {}
const zxdg_toplevel_decoration_v1_listener kDecorationListener = {
    onDecorationConfigure};

void onPreferredScale(void*, wp_fractional_scale_v1*, uint32_t scale120)
{
  double scale = scale120 / 120.0;
  if (scale != s.scale)
  {
    s.scale = scale;
    applySize();
  }
}
const wp_fractional_scale_v1_listener kFractionalScaleListener = {
    onPreferredScale};

void onSurfaceEnter(void*, wl_surface*, wl_output*) {}
void onSurfaceLeave(void*, wl_surface*, wl_output*) {}
// wl_surface v6 (wayland 1.22). The listener struct is shorter on older
// libwayland, so the members only exist where the scanner emitted them.
#ifdef WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION
void onPreferredBufferScale(void*, wl_surface*, int32_t factor)
{
  // The fractional protocol is the finer source when the compositor
  // offers both.
  if (s.fractionalScale == nullptr && factor != (int32_t)s.scale)
  {
    s.scale = factor;
    applySize();
  }
}
void onPreferredBufferTransform(void*, wl_surface*, uint32_t) {}
#endif
const wl_surface_listener kSurfaceListener = {
    onSurfaceEnter,
    onSurfaceLeave,
#ifdef WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION
    onPreferredBufferScale,
    onPreferredBufferTransform,
#endif
};

// --------------------------------------------------------------------------
// Pointer
// --------------------------------------------------------------------------
PointerButton translateButton(uint32_t button)
{
  switch (button)
  {
    case BTN_LEFT:
      return PointerButton::Left;
    case BTN_RIGHT:
      return PointerButton::Right;
    case BTN_MIDDLE:
      return PointerButton::Middle;
    default:
      return PointerButton::None;
  }
}

void endPointerLock()
{
  destroy(s.relativePointer, zwp_relative_pointer_v1_destroy);
  destroy(s.lockedPointer, zwp_locked_pointer_v1_destroy);
  s.pointerLocked = false;
  applyCursor();
}
void losePointerLock()
{
  if (s.lockedPointer == nullptr)
  {
    return;
  }
  endPointerLock();
  if (s.app != nullptr)
  {
    s.app->onPointerLockLost(s.window);
  }
}
void onPointerLocked(void*, zwp_locked_pointer_v1*)
{
  s.pointerLocked = true;
  applyCursor();
}
void onPointerUnlocked(void*, zwp_locked_pointer_v1*) { losePointerLock(); }
const zwp_locked_pointer_v1_listener kLockedPointerListener = {
    onPointerLocked,
    onPointerUnlocked};

void onRelativeMotion(
    void*,
    zwp_relative_pointer_v1*,
    uint32_t,
    uint32_t,
    wl_fixed_t dx,
    wl_fixed_t dy,
    wl_fixed_t,
    wl_fixed_t)
{
  if (s.app != nullptr)
  {
    s.app->onPointerMove(
        s.window,
        PointerEvent{
            .x = (float)s.pointerX,
            .y = (float)s.pointerY,
            .modifiers = modifiers(),
            .movementX = (float)wl_fixed_to_double(dx),
            .movementY = (float)wl_fixed_to_double(dy)});
  }
}
const zwp_relative_pointer_v1_listener kRelativePointerListener = {
    onRelativeMotion};

void onPointerLeave(void*, wl_pointer*, uint32_t, wl_surface*)
{
  if (s.app != nullptr)
  {
    s.app->onPointerExit(s.window);
  }
}
void onPointerMotion(void*, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y)
{
  s.pointerX = wl_fixed_to_double(x);
  s.pointerY = wl_fixed_to_double(y);
  // Until a lock is granted both arrive, and onRelativeMotion reports it.
  if (s.app != nullptr && s.relativePointer == nullptr)
  {
    s.app->onPointerMove(
        s.window,
        PointerEvent{
            .x = (float)s.pointerX,
            .y = (float)s.pointerY,
            .modifiers = modifiers()});
  }
}
void onPointerEnter(
    void*,
    wl_pointer*,
    uint32_t serial,
    wl_surface*,
    wl_fixed_t x,
    wl_fixed_t y)
{
  s.pointerSerial = serial;
  s.inputSerial = serial;
  // The shape is per enter, so the compositor forgets it on leave.
  applyCursor();
  onPointerMotion(nullptr, nullptr, 0, x, y);
}
void onPointerButton(
    void*,
    wl_pointer*,
    uint32_t serial,
    uint32_t,
    uint32_t button,
    uint32_t state)
{
  s.inputSerial = serial;
  if (s.app == nullptr)
  {
    return;
  }
  PointerEvent event{
      .x = (float)s.pointerX,
      .y = (float)s.pointerY,
      .button = translateButton(button),
      .modifiers = modifiers()};
  if (state == WL_POINTER_BUTTON_STATE_PRESSED)
  {
    s.app->onPointerDown(s.window, event);
  }
  else
  {
    s.app->onPointerUp(s.window, event);
  }
}
// Wayland's axis values grow downward and rightward, evi's scroll deltas
// grow upward and leftward like macOS.
void onPointerAxis(
    void*,
    wl_pointer*,
    uint32_t,
    uint32_t axis,
    wl_fixed_t value)
{
  // Kept in surface pixels: whether these are notches or real pixels
  // depends on axis_source, which only the frame handler knows.
  double amount = wl_fixed_to_double(value);
  if (amount != 0)
  {
    s.axisActive |= 1u << axis;
    s.axisStopped &= ~(1u << axis);
  }
  if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
    s.pixelY -= amount;
  else
    s.pixelX -= amount;
}
void onPointerFrame(void*, wl_pointer*)
{
  // A diagonal gesture stops one axis before the other; the gesture is
  // only over once every axis it moved has lifted.
  bool stopped = s.axisActive != 0 &&
                 (s.axisStopped & s.axisActive) == s.axisActive;
  // Nothing here generates kinetic scrolling, so a release means the
  // consumer owns the fling, which is what end asks for.
  bool precise = s.axisSource == WL_POINTER_AXIS_SOURCE_FINGER ||
                 s.axisSource == WL_POINTER_AXIS_SOURCE_CONTINUOUS;
  // A precise source is already in pixels; a wheel reports notches.
  bool steps = s.stepX != 0 || s.stepY != 0;
  double rawX = steps ? s.stepX
                      : (precise ? s.pixelX : s.pixelX / kPixelsPerNotch);
  double rawY = steps ? s.stepY
                      : (precise ? s.pixelY : s.pixelY / kPixelsPerNotch);
  float scrollX = (float)rawX;
  float scrollY = (float)rawY;
  s.stepX = s.stepY = s.pixelX = s.pixelY = 0;
  // A wheel never stops an axis, so don't let its bits outlive it.
  if (stopped || !precise)
  {
    s.axisActive = 0;
    s.axisStopped = 0;
  }
  if (s.app == nullptr)
  {
    return;
  }
  if (scrollX != 0 || scrollY != 0)
  {
    s.app->onScroll(
        s.window,
        PointerEvent{
            .x = (float)s.pointerX,
            .y = (float)s.pointerY,
            .scrollX = scrollX,
            .scrollY = scrollY,
            .modifiers = modifiers(),
            .scrollPhase = ScrollPhase::update,
            .preciseScroll = precise});
  }
  if (stopped && precise)
  {
    // Its own event: end carries no delta, so folding it in would drop one.
    s.app->onScroll(
        s.window,
        PointerEvent{
            .x = (float)s.pointerX,
            .y = (float)s.pointerY,
            .modifiers = modifiers(),
            .scrollPhase = ScrollPhase::end,
            .preciseScroll = true});
  }
}
void onPointerAxisSource(void*, wl_pointer*, uint32_t source)
{
  s.axisSource = source;
}
void onPointerAxisStop(void*, wl_pointer*, uint32_t, uint32_t axis)
{
  s.axisStopped |= 1u << axis;
}
void onPointerAxisDiscrete(void*, wl_pointer*, uint32_t axis, int32_t discrete)
{
  if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
    s.stepY -= discrete;
  else
    s.stepX -= discrete;
}
// wl_pointer v8 (wayland 1.21).
#ifdef WL_POINTER_AXIS_VALUE120_SINCE_VERSION
void onPointerAxisValue120(void*, wl_pointer*, uint32_t axis, int32_t value120)
{
  double steps = value120 / 120.0;
  if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
    s.stepY -= steps;
  else
    s.stepX -= steps;
}
#endif
// wl_pointer v9 (wayland 1.22).
#ifdef WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION
void onPointerAxisDirection(void*, wl_pointer*, uint32_t, uint32_t) {}
#endif
const wl_pointer_listener kPointerListener = {
    onPointerEnter,
    onPointerLeave,
    onPointerMotion,
    onPointerButton,
    onPointerAxis,
    onPointerFrame,
    onPointerAxisSource,
    onPointerAxisStop,
    onPointerAxisDiscrete,
#ifdef WL_POINTER_AXIS_VALUE120_SINCE_VERSION
    onPointerAxisValue120,
#endif
#ifdef WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION
    onPointerAxisDirection,
#endif
};

// --------------------------------------------------------------------------
// Keyboard. Wayland sends no repeats of its own, so a held key repeats from
// the loop at the rate the compositor announced.
// --------------------------------------------------------------------------
void onKeymap(void*, wl_keyboard*, uint32_t format, int32_t fd, uint32_t size)
{
  if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && s.xkb != nullptr)
  {
    void* map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map != MAP_FAILED)
    {
      xkb_keymap* keymap = xkb_keymap_new_from_string(
          s.xkb,
          static_cast<const char*>(map),
          XKB_KEYMAP_FORMAT_TEXT_V1,
          XKB_KEYMAP_COMPILE_NO_FLAGS);
      munmap(map, size);
      if (keymap != nullptr)
      {
        if (s.xkbState != nullptr)
          xkb_state_unref(s.xkbState);
        if (s.keymap != nullptr)
          xkb_keymap_unref(s.keymap);
        s.keymap = keymap;
        s.xkbState = xkb_state_new(keymap);
      }
    }
  }
  close(fd);
}
void onKeyboardEnter(
    void*,
    wl_keyboard*,
    uint32_t serial,
    wl_surface*,
    wl_array*)
{
  s.inputSerial = serial;
  if (s.textInput != nullptr)
  {
    zwp_text_input_v3_enable(s.textInput);
    zwp_text_input_v3_commit(s.textInput);
  }
  if (s.app != nullptr)
  {
    s.app->onWindowFocus(s.window, true);
  }
}
void onKeyboardLeave(void*, wl_keyboard*, uint32_t serial, wl_surface*)
{
  s.inputSerial = serial;
  s.repeatArmed = false;
  if (s.textInput != nullptr)
  {
    zwp_text_input_v3_disable(s.textInput);
    zwp_text_input_v3_commit(s.textInput);
  }
  if (s.app != nullptr)
  {
    // Releases while unfocused never arrive.
    s.heldKeys.releaseAll(s.app, s.window);
    s.app->onWindowFocus(s.window, false);
  }
}
void onKey(
    void*,
    wl_keyboard*,
    uint32_t serial,
    uint32_t,
    uint32_t key,
    uint32_t state)
{
  s.inputSerial = serial;
  if (s.xkbState == nullptr || s.app == nullptr)
  {
    return;
  }
  // evdev codes sit eight below the xkb ones.
  uint32_t keycode = key + 8;
  xkb_keysym_t sym = xkb_state_key_get_one_sym(s.xkbState, keycode);
  KeyboardEvent event{.key = translateKeysym(sym), .modifiers = modifiers()};
  if (state == WL_KEYBOARD_KEY_STATE_PRESSED)
  {
    s.heldKeys.press(keycode, event.key);
    s.app->onKeyDown(s.window, event);
    std::string text = composeText(keycode, sym);
    if (!text.empty() && !(event.modifiers & ModifierKeys::Control))
    {
      s.app->onTextInput(s.window, text.c_str());
    }
    else
    {
      text.clear();
    }
    if (s.repeatRate > 0 && xkb_keymap_key_repeats(s.keymap, keycode))
    {
      s.repeatArmed = true;
      s.repeatKeycode = keycode;
      s.repeatEvent = event;
      s.repeatEvent.isRepeat = true;
      s.repeatText = text;
      s.repeatDue = now() + s.repeatDelay / 1000.0;
    }
  }
  else
  {
    if (keycode == s.repeatKeycode)
    {
      s.repeatArmed = false;
    }
    std::optional<KeyCode> pressed = s.heldKeys.release(keycode);
    if (pressed)
    {
      event.key = *pressed;
      s.app->onKeyUp(s.window, event);
    }
  }
}
void onModifiers(
    void*,
    wl_keyboard*,
    uint32_t,
    uint32_t depressed,
    uint32_t latched,
    uint32_t locked,
    uint32_t group)
{
  if (s.xkbState != nullptr)
  {
    xkb_state_update_mask(s.xkbState, depressed, latched, locked, 0, 0, group);
  }
}
void onRepeatInfo(void*, wl_keyboard*, int32_t rate, int32_t delay)
{
  s.repeatRate = rate;
  s.repeatDelay = delay;
}
const wl_keyboard_listener kKeyboardListener = {
    onKeymap,
    onKeyboardEnter,
    onKeyboardLeave,
    onKey,
    onModifiers,
    onRepeatInfo};

void tickRepeat()
{
  if (!s.repeatArmed || s.app == nullptr)
  {
    return;
  }
  double time = now();
  while (time >= s.repeatDue)
  {
    s.app->onKeyDown(s.window, s.repeatEvent);
    if (!s.repeatText.empty())
    {
      s.app->onTextInput(s.window, s.repeatText.c_str());
    }
    s.repeatDue += 1.0 / s.repeatRate;
  }
}

// --------------------------------------------------------------------------
// Seat
// --------------------------------------------------------------------------
void onSeatCapabilities(void*, wl_seat* seat, uint32_t capabilities)
{
  bool hasPointer = (capabilities & WL_SEAT_CAPABILITY_POINTER) != 0;
  if (hasPointer && s.pointer == nullptr)
  {
    s.pointer = wl_seat_get_pointer(seat);
    wl_pointer_add_listener(s.pointer, &kPointerListener, nullptr);
    ensureCursorDevice();
  }
  else if (!hasPointer && s.pointer != nullptr)
  {
    losePointerLock();
    if (s.cursorShapeDevice != nullptr)
    {
      wp_cursor_shape_device_v1_destroy(s.cursorShapeDevice);
      s.cursorShapeDevice = nullptr;
    }
    wl_pointer_release(s.pointer);
    s.pointer = nullptr;
  }
  bool hasKeyboard = (capabilities & WL_SEAT_CAPABILITY_KEYBOARD) != 0;
  if (hasKeyboard && s.keyboard == nullptr)
  {
    s.keyboard = wl_seat_get_keyboard(seat);
    wl_keyboard_add_listener(s.keyboard, &kKeyboardListener, nullptr);
  }
  else if (!hasKeyboard && s.keyboard != nullptr)
  {
    wl_keyboard_release(s.keyboard);
    s.keyboard = nullptr;
  }
}
void onSeatName(void*, wl_seat*, const char*) {}
const wl_seat_listener kSeatListener = {onSeatCapabilities, onSeatName};

// --------------------------------------------------------------------------
// Clipboard
// --------------------------------------------------------------------------
// Reads what the offer holds, bounded so a stalled source cannot hang the
// frame. False when it does not all come.
bool receive(wl_data_offer* offer, const char* mime, std::string& text)
{
  int fds[2];
  if (pipe2(fds, O_CLOEXEC) != 0)
  {
    return false;
  }
  wl_data_offer_receive(offer, mime, fds[1]);
  close(fds[1]);
  wl_display_flush(s.display);
  bool whole = false;
  char buffer[4096];
  double deadline = now() + kClipboardTimeout;
  for (;;)
  {
    int remaining = (int)((deadline - now()) * 1000);
    pollfd readable = {fds[0], POLLIN, 0};
    if (remaining <= 0 || poll(&readable, 1, remaining) <= 0)
    {
      break;
    }
    ssize_t n = read(fds[0], buffer, sizeof(buffer));
    if (n <= 0)
    {
      whole = n == 0;
      break;
    }
    text.append(buffer, (size_t)n);
  }
  close(fds[0]);
  return whole;
}

void onOfferMime(void*, wl_data_offer* offer, const char* mime)
{
  uintptr_t flags = (uintptr_t)wl_data_offer_get_user_data(offer);
  if (strcmp(mime, "text/plain;charset=utf-8") == 0)
    flags |= kOfferUtf8;
  else if (strcmp(mime, "text/plain") == 0)
    flags |= kOfferPlain;
  else if (strcmp(mime, kUriListMime) == 0)
    flags |= kOfferFiles;
  wl_data_offer_set_user_data(offer, (void*)flags);
}
void onOfferSourceActions(void*, wl_data_offer*, uint32_t) {}
void onOfferAction(void*, wl_data_offer* offer, uint32_t action)
{
  if (offer == s.dragOffer)
  {
    s.dragAction = action;
  }
}
const wl_data_offer_listener kOfferListener = {
    onOfferMime,
    onOfferSourceActions,
    onOfferAction};

void onDataOffer(void*, wl_data_device*, wl_data_offer* offer)
{
  wl_data_offer_set_user_data(offer, nullptr);
  wl_data_offer_add_listener(offer, &kOfferListener, nullptr);
}
bool dragsFiles()
{
  return s.app != nullptr && s.dragOffer != nullptr &&
         ((uintptr_t)wl_data_offer_get_user_data(s.dragOffer) & kOfferFiles) !=
             0;
}
void onDragMotion(void*, wl_data_device*, uint32_t, wl_fixed_t x, wl_fixed_t y)
{
  if (!dragsFiles())
  {
    return;
  }
  s.dragX = wl_fixed_to_double(x);
  s.dragY = wl_fixed_to_double(y);
  const bool accepts = s.app->acceptsFileDrop(
      s.window,
      (float)s.dragX,
      (float)s.dragY);
  s.dragAccepted = accepts;
  wl_data_offer_accept(
      s.dragOffer,
      s.dragSerial,
      accepts ? kUriListMime : nullptr);
  if (wl_data_offer_get_version(s.dragOffer) >=
      WL_DATA_OFFER_SET_ACTIONS_SINCE_VERSION)
  {
    uint32_t action = accepts ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY
                              : WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
    wl_data_offer_set_actions(s.dragOffer, action, action);
  }
}
void onDragEnter(
    void*,
    wl_data_device* device,
    uint32_t serial,
    wl_surface*,
    wl_fixed_t x,
    wl_fixed_t y,
    wl_data_offer* offer)
{
  s.dragOffer = offer;
  s.dragSerial = serial;
  s.dragAction = 0;
  s.dragAccepted = false;
  onDragMotion(nullptr, device, 0, x, y);
}
void onDragLeave(void*, wl_data_device*)
{
  if (dragsFiles())
  {
    s.app->onFileDragEnd(s.window);
  }
  destroy(s.dragOffer, wl_data_offer_destroy);
}
void onDragDrop(void*, wl_data_device*)
{
  const bool files = dragsFiles();
  std::string list;
  // The drop may cross our refusal of where it landed.
  const bool came = files && s.dragAccepted &&
                    receive(s.dragOffer, kUriListMime, list);
  // Finishing a drag that settled on no action is a protocol error.
  if (came && s.dragAction != 0)
  {
    wl_data_offer_finish(s.dragOffer);
  }
  destroy(s.dragOffer, wl_data_offer_destroy);
  if (files)
  {
    dropFiles(
        *s.app,
        s.window,
        came ? list : std::string(),
        (float)s.dragX,
        (float)s.dragY);
  }
}
void onSelection(void*, wl_data_device*, wl_data_offer* offer)
{
  if (s.offer != nullptr)
  {
    wl_data_offer_destroy(s.offer);
  }
  s.offer = offer;
}
const wl_data_device_listener kDataDeviceListener = {
    onDataOffer,
    onDragEnter,
    onDragLeave,
    onDragMotion,
    onDragDrop,
    onSelection};

void onSourceTarget(void*, wl_data_source*, const char*) {}
// Writes our text to the requester, bounded so a stalled reader cannot
// hang the frame.
void onSourceSend(void*, wl_data_source*, const char*, int32_t fd)
{
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
  const std::string& text = s.ownedText;
  size_t written = 0;
  double deadline = now() + kClipboardTimeout;
  while (written < text.size())
  {
    pollfd waiting = {fd, POLLOUT, 0};
    int remaining = (int)((deadline - now()) * 1000);
    if (remaining <= 0 || poll(&waiting, 1, remaining) <= 0)
    {
      break;
    }
    ssize_t n = write(fd, text.data() + written, text.size() - written);
    if (n < 0)
    {
      if (errno == EAGAIN || errno == EINTR)
        continue;
      break;
    }
    written += (size_t)n;
  }
  close(fd);
}
void onSourceCancelled(void*, wl_data_source* source)
{
  if (source == s.source)
  {
    s.source = nullptr;
  }
  wl_data_source_destroy(source);
}
void onSourceDropPerformed(void*, wl_data_source*) {}
void onSourceFinished(void*, wl_data_source*) {}
void onSourceAction(void*, wl_data_source*, uint32_t) {}
const wl_data_source_listener kSourceListener = {
    onSourceTarget,
    onSourceSend,
    onSourceCancelled,
    onSourceDropPerformed,
    onSourceFinished,
    onSourceAction};

// --------------------------------------------------------------------------
// Text input. Input methods commit whole strings, batched until done.
// --------------------------------------------------------------------------
void onTextInputEnter(void*, zwp_text_input_v3* input, wl_surface*)
{
  zwp_text_input_v3_enable(input);
  zwp_text_input_v3_set_content_type(
      input,
      ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE,
      ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
  zwp_text_input_v3_commit(input);
}
void onTextInputLeave(void*, zwp_text_input_v3* input, wl_surface*)
{
  zwp_text_input_v3_disable(input);
  zwp_text_input_v3_commit(input);
}
void onPreedit(void*, zwp_text_input_v3*, const char*, int32_t, int32_t) {}
void onCommitString(void*, zwp_text_input_v3*, const char* text)
{
  s.commitText = text != nullptr ? text : "";
  s.commitPending = true;
}
void onDeleteSurrounding(void*, zwp_text_input_v3*, uint32_t, uint32_t) {}
void onTextInputDone(void*, zwp_text_input_v3*, uint32_t)
{
  if (s.commitPending)
  {
    s.commitPending = false;
    if (!s.commitText.empty() && s.app != nullptr)
    {
      s.app->onTextInput(s.window, s.commitText.c_str());
    }
  }
}
const zwp_text_input_v3_listener kTextInputListener = {
    onTextInputEnter,
    onTextInputLeave,
    onPreedit,
    onCommitString,
    onDeleteSurrounding,
    onTextInputDone};

// --------------------------------------------------------------------------
// Registry
// --------------------------------------------------------------------------
template <typename T>
T* bind(
    wl_registry* registry,
    uint32_t name,
    const wl_interface& interface,
    uint32_t version)
{
  return static_cast<T*>(wl_registry_bind(registry, name, &interface, version));
}

// Highest version whose events we have handlers for. libwayland dispatches
// by indexing the listener, so binding past the compiled-in members reads
// off the end -- these must track the #ifdefs on the listeners above.
// wl_surface v6 adds preferred_buffer_scale/transform, via wl_compositor.
#ifdef WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION
constexpr uint32_t kCompositorVersion = 6;
#else
constexpr uint32_t kCompositorVersion = 5;
#endif
// wl_pointer v8 adds axis_value120, via wl_seat.
#ifdef WL_POINTER_AXIS_VALUE120_SINCE_VERSION
constexpr uint32_t kSeatVersion = 8;
#else
constexpr uint32_t kSeatVersion = 7;
#endif

// Bind version: what the compositor advertises, what we have handlers for,
// and what the local libwayland knows. The interface version is resolved
// from libwayland-client at runtime, so it is not the same ceiling as the
// headers we built against.
uint32_t bindVersion(
    uint32_t advertised,
    uint32_t wanted,
    const wl_interface& interface)
{
  return std::min({advertised, wanted, (uint32_t)interface.version});
}

void onGlobal(
    void*,
    wl_registry* registry,
    uint32_t name,
    const char* interface,
    uint32_t version)
{
  auto is = [&](const wl_interface& candidate) {
    return strcmp(interface, candidate.name) == 0;
  };
  if (is(wl_compositor_interface))
  {
    s.compositorVersion = bindVersion(
        version,
        kCompositorVersion,
        wl_compositor_interface);
    s.compositor = bind<wl_compositor>(
        registry,
        name,
        wl_compositor_interface,
        s.compositorVersion);
  }
  else if (is(xdg_wm_base_interface))
  {
    s.wmBase = bind<xdg_wm_base>(
        registry,
        name,
        xdg_wm_base_interface,
        std::min(version, 6u));
    xdg_wm_base_add_listener(s.wmBase, &kWmBaseListener, nullptr);
  }
  else if (is(wl_seat_interface))
  {
    s.seat = bind<wl_seat>(
        registry,
        name,
        wl_seat_interface,
        bindVersion(version, kSeatVersion, wl_seat_interface));
    wl_seat_add_listener(s.seat, &kSeatListener, nullptr);
  }
  else if (is(wl_data_device_manager_interface))
  {
    s.dataDeviceManager = bind<wl_data_device_manager>(
        registry,
        name,
        wl_data_device_manager_interface,
        std::min(version, 3u));
  }
  else if (is(zxdg_decoration_manager_v1_interface))
  {
    s.decorationManager = bind<zxdg_decoration_manager_v1>(
        registry,
        name,
        zxdg_decoration_manager_v1_interface,
        1);
  }
  else if (is(wp_fractional_scale_manager_v1_interface))
  {
    s.fractionalScaleManager = bind<wp_fractional_scale_manager_v1>(
        registry,
        name,
        wp_fractional_scale_manager_v1_interface,
        1);
  }
  else if (is(wp_viewporter_interface))
  {
    s.viewporter = bind<wp_viewporter>(
        registry,
        name,
        wp_viewporter_interface,
        1);
  }
  else if (is(wp_cursor_shape_manager_v1_interface))
  {
    s.cursorShapeManager = bind<wp_cursor_shape_manager_v1>(
        registry,
        name,
        wp_cursor_shape_manager_v1_interface,
        1);
  }
  else if (is(zwp_pointer_constraints_v1_interface))
  {
    s.pointerConstraints = bind<zwp_pointer_constraints_v1>(
        registry,
        name,
        zwp_pointer_constraints_v1_interface,
        1);
  }
  else if (is(zwp_relative_pointer_manager_v1_interface))
  {
    s.relativePointerManager = bind<zwp_relative_pointer_manager_v1>(
        registry,
        name,
        zwp_relative_pointer_manager_v1_interface,
        1);
  }
  else if (is(zwp_text_input_manager_v3_interface))
  {
    s.textInputManager = bind<zwp_text_input_manager_v3>(
        registry,
        name,
        zwp_text_input_manager_v3_interface,
        1);
  }
  else if (is(wl_shm_interface))
  {
    s.shm = bind<wl_shm>(registry, name, wl_shm_interface, 1);
  }
  else if (is(xdg_toplevel_icon_manager_v1_interface))
  {
    s.iconManager = bind<xdg_toplevel_icon_manager_v1>(
        registry,
        name,
        xdg_toplevel_icon_manager_v1_interface,
        1);
    xdg_toplevel_icon_manager_v1_add_listener(
        s.iconManager,
        &kIconManagerListener,
        nullptr);
  }
}
void onGlobalRemove(void*, wl_registry*, uint32_t) {}
const wl_registry_listener kRegistryListener = {onGlobal, onGlobalRemove};

// Reads what the compositor sent without blocking, so the loop keeps
// drawing when nothing arrives.
void pump()
{
  while (wl_display_prepare_read(s.display) != 0)
  {
    wl_display_dispatch_pending(s.display);
  }
  wl_display_flush(s.display);
  pollfd readable = {wl_display_get_fd(s.display), POLLIN, 0};
  if (poll(&readable, 1, 0) > 0)
  {
    wl_display_read_events(s.display);
  }
  else
  {
    wl_display_cancel_read(s.display);
  }
  wl_display_dispatch_pending(s.display);
  if (wl_display_get_error(s.display) != 0)
  {
    s.running = false;
  }
}

// One primary window and no secondaries; what it hosts is the icon the
// taskbar and window switcher show for it.
class WaylandWindowHost : public WindowHost
{
public:
  WindowCapabilities capabilities() const override { return {}; }
  Window* createWindow(const WindowDesc&) override { return nullptr; }
  void closeWindow(Window*) override {}

  // Through xdg-toplevel-icon where the compositor offers it; elsewhere
  // the desktop keeps whatever it finds for the app id.
  void setProcessIcon(const uint8_t* rgba, uint32_t width, uint32_t height)
      override
  {
    if (rgba == nullptr || width == 0 || height == 0 ||
        s.iconManager == nullptr || s.shm == nullptr || s.toplevel == nullptr)
    {
      return;
    }
    // The compositor asks in surface-local pixels, so a HiDPI window
    // also gets each size at its scale.
    std::vector<std::pair<uint32_t, int32_t>> sizes;
    size_t bytes = 0;
    const int32_t scale = (int32_t)std::ceil(s.scale);
    // The compositor names the sizes, so each is bounded before it can
    // size a pool whose offsets are int32.
    auto add = [&](uint32_t size, int32_t bufferScale) {
      const size_t needed = (size_t)size * size * 4;
      if (size == 0 || size > kMaxIconSize || bytes + needed > kMaxIconBytes)
      {
        return;
      }
      sizes.push_back({size, bufferScale});
      bytes += needed;
    };
    auto addScaled = [&](uint32_t size) {
      add(size, 1);
      if (scale > 1)
      {
        add(size * (uint32_t)scale, scale);
      }
    };
    if (s.iconSizes.empty())
    {
      for (uint32_t size : kIconSizes)
      {
        addScaled(size);
      }
    }
    for (int32_t size : s.iconSizes)
    {
      addScaled((uint32_t)size);
    }
    if (sizes.empty())
    {
      return;
    }
    int fd = memfd_create("evi-icon", MFD_CLOEXEC);
    if (fd < 0)
    {
      return;
    }
    uint8_t* map = nullptr;
    if (ftruncate(fd, (off_t)bytes) == 0)
    {
      map = (uint8_t*)
          mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    }
    if (map == nullptr || map == MAP_FAILED)
    {
      close(fd);
      return;
    }
    wl_shm_pool* pool = wl_shm_create_pool(s.shm, fd, (int32_t)bytes);
    close(fd);
    xdg_toplevel_icon_v1* icon = xdg_toplevel_icon_manager_v1_create_icon(
        s.iconManager);
    std::vector<wl_buffer*> buffers;
    size_t offset = 0;
    for (auto [size, bufferScale] : sizes)
    {
      std::vector<uint8_t> pixels = resampleIcon(rgba, width, height, size);
      // ARGB8888 is premultiplied, little endian.
      uint8_t* out = map + offset;
      for (size_t i = 0; i < pixels.size(); i += 4)
      {
        const uint32_t alpha = pixels[i + 3];
        out[i] = (uint8_t)(pixels[i + 2] * alpha / 255);
        out[i + 1] = (uint8_t)(pixels[i + 1] * alpha / 255);
        out[i + 2] = (uint8_t)(pixels[i] * alpha / 255);
        out[i + 3] = (uint8_t)alpha;
      }
      wl_buffer* buffer = wl_shm_pool_create_buffer(
          pool,
          (int32_t)offset,
          (int32_t)size,
          (int32_t)size,
          (int32_t)size * 4,
          WL_SHM_FORMAT_ARGB8888);
      xdg_toplevel_icon_v1_add_buffer(icon, buffer, bufferScale);
      buffers.push_back(buffer);
      offset += pixels.size();
    }
    munmap(map, bytes);
    wl_shm_pool_destroy(pool);
    xdg_toplevel_icon_manager_v1_set_icon(s.iconManager, s.toplevel, icon);
    xdg_toplevel_icon_v1_destroy(icon);
    // Double buffered, and a scene that fails to build presents no
    // frame to carry it.
    wl_surface_commit(s.surface);
    for (wl_buffer* old : s.iconBuffers)
    {
      wl_buffer_destroy(old);
    }
    s.iconBuffers = std::move(buffers);
    wl_display_flush(s.display);
  }
};

class WaylandWindowOps : public NativeWindowOps
{
public:
  void setTitle(const char* title) override
  {
    if (s.toplevel != nullptr && title != nullptr)
    {
      xdg_toplevel_set_title(s.toplevel, title);
      wl_display_flush(s.display);
    }
  }
  float dpiScale() const override { return (float)s.scale; }
  bool surfaceSize(uint32_t* width, uint32_t* height) const override
  {
    const uint64_t size = publishedBufferSize;
    *width = (uint32_t)(size >> 32);
    *height = (uint32_t)size;
    return true;
  }
  bool pacesFrames() const override { return true; }

  void setSize(uint32_t width, uint32_t height) override
  {
    if (width == 0 || height == 0 || s.toplevel == nullptr)
    {
      return;
    }
    if (s.boundsWidth != 0 && width > s.boundsWidth)
    {
      width = s.boundsWidth;
    }
    if (s.boundsHeight != 0 && height > s.boundsHeight)
    {
      height = s.boundsHeight;
    }
    if (width == s.logicalWidth && height == s.logicalHeight)
    {
      return;
    }
    // A wayland client sizes itself by committing a new buffer; the
    // compositor only vetoes it through a later configure.
    s.logicalWidth = width;
    s.logicalHeight = height;
    applySize();
    wl_surface_commit(s.surface);
    wl_display_flush(s.display);
  }
};

void teardownProtocol()
{
  for (wl_buffer* buffer : s.iconBuffers)
  {
    wl_buffer_destroy(buffer);
  }
  s.iconBuffers.clear();
  destroy(s.textInput, zwp_text_input_v3_destroy);
  destroy(s.relativePointer, zwp_relative_pointer_v1_destroy);
  destroy(s.lockedPointer, zwp_locked_pointer_v1_destroy);
  destroy(s.cursorShapeDevice, wp_cursor_shape_device_v1_destroy);
  destroy(s.viewport, wp_viewport_destroy);
  destroy(s.fractionalScale, wp_fractional_scale_v1_destroy);
  destroy(s.decoration, zxdg_toplevel_decoration_v1_destroy);
  destroy(s.toplevel, xdg_toplevel_destroy);
  destroy(s.xdgSurface, xdg_surface_destroy);
  destroy(s.surface, wl_surface_destroy);
  destroy(s.source, wl_data_source_destroy);
  destroy(s.offer, wl_data_offer_destroy);
  destroy(s.dragOffer, wl_data_offer_destroy);
  destroy(s.dataDevice, wl_data_device_destroy);
  destroy(s.pointer, wl_pointer_release);
  destroy(s.keyboard, wl_keyboard_release);
  destroy(s.iconManager, xdg_toplevel_icon_manager_v1_destroy);
  destroy(s.shm, wl_shm_destroy);
  destroy(s.textInputManager, zwp_text_input_manager_v3_destroy);
  destroy(s.cursorShapeManager, wp_cursor_shape_manager_v1_destroy);
  destroy(s.relativePointerManager, zwp_relative_pointer_manager_v1_destroy);
  destroy(s.pointerConstraints, zwp_pointer_constraints_v1_destroy);
  destroy(s.viewporter, wp_viewporter_destroy);
  destroy(s.fractionalScaleManager, wp_fractional_scale_manager_v1_destroy);
  destroy(s.decorationManager, zxdg_decoration_manager_v1_destroy);
  destroy(s.dataDeviceManager, wl_data_device_manager_destroy);
  destroy(s.seat, wl_seat_release);
  destroy(s.wmBase, xdg_wm_base_destroy);
  destroy(s.compositor, wl_compositor_destroy);
  destroy(s.registry, wl_registry_destroy);
  destroy(s.compose, xkb_compose_state_unref);
  destroy(s.composeTable, xkb_compose_table_unref);
  destroy(s.xkbState, xkb_state_unref);
  destroy(s.keymap, xkb_keymap_unref);
  destroy(s.xkb, xkb_context_unref);
  destroy(s.display, wl_display_disconnect);
  s = State{};
}
} // namespace

bool waylandActive() { return s.display != nullptr; }

void waylandSetCursor(CursorShape shape)
{
  s.cursorShape = shape;
  applyCursor();
  if (s.display != nullptr)
  {
    wl_display_flush(s.display);
  }
}

bool waylandSetPointerLock(bool locked)
{
  if (!locked)
  {
    endPointerLock();
  }
  else if (s.lockedPointer == nullptr)
  {
    // Only the shape device can bring back the cursor the lock hides.
    if (s.pointerConstraints == nullptr ||
        s.relativePointerManager == nullptr || s.cursorShapeDevice == nullptr ||
        s.surface == nullptr)
    {
      return false;
    }
    s.lockedPointer = zwp_pointer_constraints_v1_lock_pointer(
        s.pointerConstraints,
        s.surface,
        s.pointer,
        nullptr,
        ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT);
    zwp_locked_pointer_v1_add_listener(
        s.lockedPointer,
        &kLockedPointerListener,
        nullptr);
    s.relativePointer = zwp_relative_pointer_manager_v1_get_relative_pointer(
        s.relativePointerManager,
        s.pointer);
    zwp_relative_pointer_v1_add_listener(
        s.relativePointer,
        &kRelativePointerListener,
        nullptr);
  }
  wl_display_flush(s.display);
  return true;
}

void waylandSetClipboardText(const std::string& text)
{
  s.ownedText = text;
  if (s.dataDeviceManager == nullptr || s.dataDevice == nullptr)
  {
    return;
  }
  destroy(s.source, wl_data_source_destroy);
  s.source = wl_data_device_manager_create_data_source(s.dataDeviceManager);
  wl_data_source_add_listener(s.source, &kSourceListener, nullptr);
  wl_data_source_offer(s.source, "text/plain;charset=utf-8");
  wl_data_source_offer(s.source, "text/plain");
  wl_data_device_set_selection(s.dataDevice, s.source, s.inputSerial);
  wl_display_flush(s.display);
}

std::string waylandClipboardText()
{
  if (s.source != nullptr)
  {
    return s.ownedText;
  }
  if (s.offer == nullptr)
  {
    return std::string();
  }
  uintptr_t flags = (uintptr_t)wl_data_offer_get_user_data(s.offer);
  const char* mime = (flags & kOfferUtf8) != 0    ? "text/plain;charset=utf-8"
                     : (flags & kOfferPlain) != 0 ? "text/plain"
                                                  : nullptr;
  if (mime == nullptr)
  {
    return std::string();
  }
  std::string text;
  receive(s.offer, mime, text);
  return text;
}

int runWayland(
    EviArgs& args,
    App* app,
    std::unique_ptr<GraphicsContext>& vulkan)
{
  s.display = wl_display_connect(nullptr);
  if (s.display == nullptr)
  {
    return -1;
  }
  s.registry = wl_display_get_registry(s.display);
  wl_registry_add_listener(s.registry, &kRegistryListener, nullptr);
  // Globals first, then what binding them sends back.
  wl_display_roundtrip(s.display);
  wl_display_roundtrip(s.display);
  if (s.compositor == nullptr || s.wmBase == nullptr)
  {
    fprintf(stderr, "Wayland compositor offers no xdg_wm_base\n");
    teardownProtocol();
    return 1;
  }
  ensureCursorDevice();
  if (s.dataDeviceManager != nullptr && s.seat != nullptr)
  {
    s.dataDevice = wl_data_device_manager_get_data_device(
        s.dataDeviceManager,
        s.seat);
    wl_data_device_add_listener(s.dataDevice, &kDataDeviceListener, nullptr);
  }

  s.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  const char* locale = setlocale(LC_CTYPE, nullptr);
  s.composeTable = xkb_compose_table_new_from_locale(
      s.xkb,
      locale != nullptr ? locale : "C",
      XKB_COMPOSE_COMPILE_NO_FLAGS);
  if (s.composeTable != nullptr)
  {
    s.compose = xkb_compose_state_new(
        s.composeTable,
        XKB_COMPOSE_STATE_NO_FLAGS);
  }

  s.surface = wl_compositor_create_surface(s.compositor);
  wl_surface_add_listener(s.surface, &kSurfaceListener, nullptr);
  s.xdgSurface = xdg_wm_base_get_xdg_surface(s.wmBase, s.surface);
  xdg_surface_add_listener(s.xdgSurface, &kXdgSurfaceListener, nullptr);
  s.toplevel = xdg_surface_get_toplevel(s.xdgSurface);
  xdg_toplevel_add_listener(s.toplevel, &kToplevelListener, nullptr);
  xdg_toplevel_set_title(s.toplevel, app->windowTitle());
  xdg_toplevel_set_app_id(s.toplevel, "rive");
  if (s.decorationManager != nullptr)
  {
    s.decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(
        s.decorationManager,
        s.toplevel);
    zxdg_toplevel_decoration_v1_add_listener(
        s.decoration,
        &kDecorationListener,
        nullptr);
    zxdg_toplevel_decoration_v1_set_mode(
        s.decoration,
        ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
  }
  if (app->wantsFullscreen())
  {
    xdg_toplevel_set_fullscreen(s.toplevel, nullptr);
  }
  if (s.fractionalScaleManager != nullptr && s.viewporter != nullptr)
  {
    s.fractionalScale = wp_fractional_scale_manager_v1_get_fractional_scale(
        s.fractionalScaleManager,
        s.surface);
    wp_fractional_scale_v1_add_listener(
        s.fractionalScale,
        &kFractionalScaleListener,
        nullptr);
    s.viewport = wp_viewporter_get_viewport(s.viewporter, s.surface);
  }
  if (s.textInputManager != nullptr && s.seat != nullptr)
  {
    s.textInput = zwp_text_input_manager_v3_get_text_input(
        s.textInputManager,
        s.seat);
    zwp_text_input_v3_add_listener(s.textInput, &kTextInputListener, nullptr);
  }
  wl_surface_commit(s.surface);
  while (!s.configured && wl_display_dispatch(s.display) != -1)
  {
  }

  WaylandWindowOps windowOps;
  std::unique_ptr<GraphicsContext> gc = std::move(vulkan);
  std::unique_ptr<Window> window;
  EGLDisplay eglDisplay = EGL_NO_DISPLAY;
  EGLSurface eglSurface = EGL_NO_SURFACE;
  EGLContext eglContext = EGL_NO_CONTEXT;
  if (gc != nullptr)
  {
#if defined(EVI_BACKEND_VK)
    applySize();
    auto* vkGC = static_cast<VulkanGraphicsContext*>(gc.get());
    auto* instance = vkGC->vulkanInstance();
    auto createSurface = instance
                             ->loadInstanceFunc<PFN_vkCreateWaylandSurfaceKHR>(
                                 "vkCreateWaylandSurfaceKHR");
    VkWaylandSurfaceCreateInfoKHR info = {
        VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR,
        nullptr,
        0,
        s.display,
        s.surface,
    };
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (createSurface == nullptr ||
        createSurface(instance->vkInstance(), &info, nullptr, &surface) !=
            VK_SUCCESS)
    {
      teardownProtocol();
      if (args.backend != Backend::Vulkan)
      {
        return kRunAgainWithGL;
      }
      // Vulkan may still have an X11 surface to offer through Xwayland.
      vulkan = std::move(gc);
      return -1;
    }
    window = vkGC->createWindowWithSurface(
        surface,
        (uint32_t)bufferWidth(),
        (uint32_t)bufferHeight(),
        &windowOps);
    if (!window)
    {
      gc.reset();
      teardownProtocol();
      if (args.backend != Backend::Vulkan)
      {
        return kRunAgainWithGL;
      }
      fprintf(stderr, "Failed to create a Vulkan window.\n");
      return 1;
    }
#endif
  }
  else
  {
    auto getPlatformDisplay = (PFNEGLGETPLATFORMDISPLAYEXTPROC)
        eglGetProcAddress("eglGetPlatformDisplayEXT");
    eglDisplay = getPlatformDisplay != nullptr ? getPlatformDisplay(
                                                     EGL_PLATFORM_WAYLAND_EXT,
                                                     s.display,
                                                     nullptr)
                                               : EGL_NO_DISPLAY;
    if (eglDisplay == EGL_NO_DISPLAY)
    {
      eglDisplay = eglGetDisplay((EGLNativeDisplayType)s.display);
    }
    if (eglDisplay == EGL_NO_DISPLAY ||
        !eglInitialize(eglDisplay, nullptr, nullptr))
    {
      fprintf(stderr, "eglInitialize failed on the Wayland display\n");
      teardownProtocol();
      return 1;
    }
    EGLChoice choice;
    if (!chooseEGLConfig(eglDisplay, choice))
    {
      fprintf(stderr, "eglChooseConfig found no window config\n");
      teardownProtocol();
      return 1;
    }
    s.eglWindow = wl_egl_window_create(
        s.surface,
        bufferWidth(),
        bufferHeight());
    eglSurface = eglCreateWindowSurface(
        eglDisplay,
        choice.config,
        (EGLNativeWindowType)s.eglWindow,
        nullptr);
    if (eglSurface == EGL_NO_SURFACE)
    {
      fprintf(stderr, "eglCreateWindowSurface failed (0x%x)\n", eglGetError());
      teardownProtocol();
      return 1;
    }
    eglContext = createEGLContext(eglDisplay, choice);
    if (eglContext == EGL_NO_CONTEXT ||
        !eglMakeCurrent(eglDisplay, eglSurface, eglSurface, eglContext))
    {
      fprintf(stderr, "eglCreateContext failed (0x%x)\n", eglGetError());
      teardownProtocol();
      return 1;
    }
    // Frame callbacks pace the loop, so a swap must never block on one.
    eglSwapInterval(eglDisplay, 0);
#ifdef RIVE_DESKTOP_GL
    if (!gladLoadCustomLoader(
            reinterpret_cast<GLADloadfunc>(eglGetProcAddress)))
    {
      fprintf(stderr, "gladLoadCustomLoader failed\n");
      teardownProtocol();
      return 1;
    }
#endif
    applySize();

    gc = GraphicsContext::make(Backend::GL);
    if (!gc)
    {
      fprintf(stderr, "Failed to create GL graphics context.\n");
      teardownProtocol();
      return 1;
    }
    auto* glGC = static_cast<GLGraphicsContext*>(gc.get());
    window = glGC->createWindowWithEGL(
        eglDisplay,
        eglSurface,
        eglContext,
        s.eglWindow,
        (uint32_t)bufferWidth(),
        (uint32_t)bufferHeight(),
        &windowOps);
  }
  if (!loadResourcesSync(app))
  {
    fprintf(stderr, "Failed to load resources.\n");
    // Vulkan lets go of the surface while the display is still connected.
    window.reset();
    gc.reset();
    teardownProtocol();
    return 1;
  }
  WaylandWindowHost windowHost;
  app->setWindowHost(&windowHost);
  applyLaunchIcon(*app, windowHost);
  s.app = app;
  s.window = window.get();
  app->onCreate(gc.get(), window.get());

  timespec lastTime;
  clock_gettime(CLOCK_MONOTONIC, &lastTime);
  uint32_t framesDrawn = 0;
  installMainThreadWaker();
  // The app wanted no frame last tick, so wait for something to change.
  bool idle = false;
  while (s.running)
  {
    if (idle)
    {
      wl_display_flush(s.display);
      double timeout = app->idleTimeout();
      // Key repeat is ours to run, so a held key bounds the sleep.
      if (s.repeatArmed)
      {
        double untilRepeat = std::max(0.0, s.repeatDue - now());
        timeout = timeout < 0 ? untilRepeat : std::min(timeout, untilRepeat);
      }
      sleepUntilReadable(wl_display_get_fd(s.display), timeout);
    }
    pump();
    if (!s.running)
    {
      break;
    }
    pollGamepads(app, s.window);
    tickRepeat();
    runMainThreadTasks();

    idle = !app->appDrivesFrames() && !app->needsFrame(window.get());
    if (idle)
    {
      continue;
    }
    double time = now();
    if (!s.frameDue && time - s.frameRequested < kHiddenTickInterval)
    {
      pollfd readable = {wl_display_get_fd(s.display), POLLIN, 0};
      poll(&readable, 1, 1);
      continue;
    }
    s.frameDue = false;
    s.frameRequested = time;
    wl_callback* callback = wl_surface_frame(s.surface);
    wl_callback_add_listener(callback, &kFrameListener, nullptr);

    timespec nowSpec;
    clock_gettime(CLOCK_MONOTONIC, &nowSpec);
    double elapsed = (nowSpec.tv_sec - lastTime.tv_sec) +
                     (nowSpec.tv_nsec - lastTime.tv_nsec) / 1e9;
    lastTime = nowSpec;
    if (app->appDrivesFrames())
    {
      app->onDraw(window.get(), nullptr, elapsed);
    }
    else if (auto* frame = window->beginFrame())
    {
      app->onDraw(window.get(), frame, elapsed);
      window->endFrame(frame);
    }
    if (args.frames != 0 && ++framesDrawn >= args.frames)
    {
      break;
    }
  }

  app->onDestroy();
  app->setWindowHost(nullptr);
  s.app = nullptr;
  app->onWindowDestroyed(window.get());
  s.window = nullptr;
  window.reset();
  gc.reset();
  if (eglDisplay != EGL_NO_DISPLAY)
  {
    eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(eglDisplay, eglSurface);
    eglDestroyContext(eglDisplay, eglContext);
    eglTerminate(eglDisplay);
    destroy(s.eglWindow, wl_egl_window_destroy);
  }
  teardownProtocol();
  return 0;
}
} // namespace evi

#endif // EVI_PLATFORM_LINUX && !TESTING
