#if defined(EVI_PLATFORM_WEB) && !defined(TESTING)

#include "evi/app.hpp"
#include "evi/backend.hpp"
#include "../../backend/gl/graphics_context_gl.h"
#include "../evi_args.hpp"
#include "../held_keys.hpp"
#include "../main_thread_tasks.hpp"

#include <emscripten/emscripten.h>
#include <emscripten/html5.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

extern bool loadResourcesSync(evi::App* app);

namespace
{
constexpr const char* kCanvas = "#canvas";
// Browsers report a page scroll in whole viewports; this is the usual
// line count one stands in for.
constexpr double kLinesPerPage = 16.0;

struct WebState
{
  std::unique_ptr<evi::App> app;
  std::unique_ptr<evi::GraphicsContext> gc;
  std::unique_ptr<evi::Window> window;
  evi::HeldKeys heldKeys;
  double lastTime = 0;
  int cssWidth = 0;
  int cssHeight = 0;
};

WebState g_state;
// Owns the strings the app's argv points at.
std::vector<std::string> g_argStorage;

evi::ModifierKeys modifiers(bool shift, bool ctrl, bool alt, bool meta)
{
  uint32_t bits = 0;
  bits |= shift ? (uint32_t)evi::ModifierKeys::Shift : 0;
  bits |= ctrl ? (uint32_t)evi::ModifierKeys::Control : 0;
  bits |= alt ? (uint32_t)evi::ModifierKeys::Alt : 0;
  bits |= meta ? (uint32_t)evi::ModifierKeys::Super : 0;
  return (evi::ModifierKeys)bits;
}

// Legacy DOM keyCodes already agree with evi (GLFW) for letters and digits;
// everything else needs the table.
evi::KeyCode toKeyCode(unsigned long which)
{
  if ((which >= 'A' && which <= 'Z') || (which >= '0' && which <= '9'))
  {
    return (evi::KeyCode)which;
  }
  switch (which)
  {
    case 8:
      return evi::KeyCode::Backspace;
    case 9:
      return evi::KeyCode::Tab;
    case 13:
      return evi::KeyCode::Enter;
    case 16:
      return evi::KeyCode::LeftShift;
    case 17:
      return evi::KeyCode::LeftControl;
    case 18:
      return evi::KeyCode::LeftAlt;
    case 20:
      return evi::KeyCode::CapsLock;
    case 27:
      return evi::KeyCode::Escape;
    case 32:
      return evi::KeyCode::Space;
    case 33:
      return evi::KeyCode::PageUp;
    case 34:
      return evi::KeyCode::PageDown;
    case 35:
      return evi::KeyCode::End;
    case 36:
      return evi::KeyCode::Home;
    case 37:
      return evi::KeyCode::Left;
    case 38:
      return evi::KeyCode::Up;
    case 39:
      return evi::KeyCode::Right;
    case 40:
      return evi::KeyCode::Down;
    case 45:
      return evi::KeyCode::Insert;
    case 46:
      return evi::KeyCode::Delete;
    case 91:
    case 93:
      return evi::KeyCode::LeftSuper;
    case 186:
      return evi::KeyCode::Semicolon;
    case 187:
      return evi::KeyCode::Equal;
    case 188:
      return evi::KeyCode::Comma;
    case 189:
      return evi::KeyCode::Minus;
    case 190:
      return evi::KeyCode::Period;
    case 191:
      return evi::KeyCode::Slash;
    case 192:
      return evi::KeyCode::GraveAccent;
    case 219:
      return evi::KeyCode::LeftBracket;
    case 220:
      return evi::KeyCode::Backslash;
    case 221:
      return evi::KeyCode::RightBracket;
    case 222:
      return evi::KeyCode::Apostrophe;
    default:
      if (which >= 112 && which <= 123)
      {
        return (evi::KeyCode)((uint32_t)evi::KeyCode::F1 + (which - 112));
      }
      return evi::KeyCode::Unknown;
  }
}

evi::PointerButton toButton(unsigned short button)
{
  switch (button)
  {
    case 0:
      return evi::PointerButton::Left;
    case 1:
      return evi::PointerButton::Middle;
    case 2:
      return evi::PointerButton::Right;
    default:
      return evi::PointerButton::None;
  }
}

evi::PointerEvent toPointerEvent(const EmscriptenMouseEvent* event)
{
  evi::PointerEvent out;
  out.x = (float)event->targetX;
  out.y = (float)event->targetY;
  out.button = toButton(event->button);
  out.modifiers = modifiers(
      event->shiftKey,
      event->ctrlKey,
      event->altKey,
      event->metaKey);
  return out;
}

// The canvas backing store must track its CSS box times the device pixel
// ratio, or everything renders soft and pointer mapping drifts.
void syncCanvasSize()
{
  double cssWidth = 0, cssHeight = 0;
  if (emscripten_get_element_css_size(kCanvas, &cssWidth, &cssHeight) !=
      EMSCRIPTEN_RESULT_SUCCESS)
  {
    return;
  }
  double ratio = emscripten_get_device_pixel_ratio();
  int width = (int)(cssWidth * ratio);
  int height = (int)(cssHeight * ratio);
  if (width == g_state.cssWidth && height == g_state.cssHeight)
  {
    return;
  }
  g_state.cssWidth = width;
  g_state.cssHeight = height;
  emscripten_set_canvas_element_size(kCanvas, width, height);
  if (g_state.app != nullptr && g_state.window != nullptr)
  {
    evi::ResizeEvent resize;
    resize.width = (uint32_t)width;
    resize.height = (uint32_t)height;
    g_state.app->onResize(g_state.window.get(), resize);
  }
}

EM_BOOL onMouseDown(int, const EmscriptenMouseEvent* event, void*)
{
  g_state.app->onPointerDown(g_state.window.get(), toPointerEvent(event));
  return EM_TRUE;
}

EM_BOOL onMouseUp(int, const EmscriptenMouseEvent* event, void*)
{
  g_state.app->onPointerUp(g_state.window.get(), toPointerEvent(event));
  return EM_TRUE;
}

EM_BOOL onMouseMove(int, const EmscriptenMouseEvent* event, void*)
{
  g_state.app->onPointerMove(g_state.window.get(), toPointerEvent(event));
  return EM_TRUE;
}

// A leave with a button held is a drag wandering off the canvas: the exit
// waits for the release, which the window sees wherever it happens.
bool g_leavePending = false;

EM_BOOL onMouseLeave(int, const EmscriptenMouseEvent* event, void*)
{
  if (event->buttons != 0)
  {
    g_leavePending = true;
    return EM_TRUE;
  }
  g_leavePending = false;
  g_state.app->onPointerExit(g_state.window.get());
  return EM_TRUE;
}

EM_BOOL onMouseEnter(int, const EmscriptenMouseEvent*, void*)
{
  g_leavePending = false;
  return EM_TRUE;
}

EM_BOOL onWindowMouseUp(int, const EmscriptenMouseEvent* event, void*)
{
  if (g_leavePending && event->buttons == 0)
  {
    g_leavePending = false;
    g_state.app->onPointerExit(g_state.window.get());
  }
  return EM_FALSE;
}

EM_BOOL onWheel(int, const EmscriptenWheelEvent* event, void*)
{
  evi::PointerEvent out = toPointerEvent(&event->mouse);
  // The DOM never says whether a pixel delta came from a trackpad, so it
  // counts as precise either way, as it does in the browser's own scrolling.
  out.preciseScroll = event->deltaMode == DOM_DELTA_PIXEL;
  double toLines = event->deltaMode == DOM_DELTA_PAGE ? kLinesPerPage : 1.0;
  // DOM deltas grow downward and rightward, evi's grow the other way.
  out.scrollX = (float)(-event->deltaX * toLines);
  out.scrollY = (float)(-event->deltaY * toLines);
  g_state.app->onScroll(g_state.window.get(), out);
  return EM_TRUE;
}

// `code` names the physical key ("ShiftRight", "Numpad1"); keyCode and
// location stand in where a browser leaves it empty.
uint32_t physicalKey(const EmscriptenKeyboardEvent* event)
{
  if (event->code[0] == '\0')
  {
    return ((uint32_t)event->keyCode << 2) | (uint32_t)event->location;
  }
  // FNV-1a
  uint32_t hash = 2166136261u;
  for (const char* c = event->code; *c != '\0'; c++)
  {
    hash = (hash ^ (unsigned char)*c) * 16777619u;
  }
  return hash;
}

EM_BOOL onKeyDown(int, const EmscriptenKeyboardEvent* event, void*)
{
  evi::KeyboardEvent out;
  out.key = toKeyCode(event->keyCode);
  out.modifiers = modifiers(
      event->shiftKey,
      event->ctrlKey,
      event->altKey,
      event->metaKey);
  // A key still down when focus returns resumes as a repeat the app never
  // saw the down for, so held tracking says what repeats.
  out.isRepeat = !g_state.heldKeys.press(physicalKey(event), out.key);
  g_state.app->onKeyDown(g_state.window.get(), out);

  // Composed text is exactly one code point. Named keys ("Tab", "Alt",
  // "Dead") are several bytes too, so length alone would type them.
  size_t length = strlen(event->key);
  unsigned char lead = (unsigned char)event->key[0];
  size_t codePointLength = lead < 0x80    ? 1
                           : lead >= 0xF0 ? 4
                           : lead >= 0xE0 ? 3
                           : lead >= 0xC0 ? 2
                                          : 0;
  if (length > 0 && length == codePointLength && lead >= 0x20 &&
      !event->ctrlKey && !event->metaKey)
  {
    g_state.app->onTextInput(g_state.window.get(), event->key);
  }
  return EM_TRUE;
}

EM_BOOL onKeyUp(int, const EmscriptenKeyboardEvent* event, void*)
{
  std::optional<evi::KeyCode> key = g_state.heldKeys.release(
      physicalKey(event));
  if (key)
  {
    evi::KeyboardEvent out;
    out.key = *key;
    out.modifiers = modifiers(
        event->shiftKey,
        event->ctrlKey,
        event->altKey,
        event->metaKey);
    g_state.app->onKeyUp(g_state.window.get(), out);
  }
  return EM_TRUE;
}

EM_BOOL onBlur(int, const EmscriptenFocusEvent*, void*)
{
  g_state.heldKeys.releaseAll(g_state.app.get(), g_state.window.get());
  return EM_FALSE;
}

void tick()
{
  syncCanvasSize();

  double now = emscripten_get_now();
  double elapsed = g_state.lastTime == 0 ? 0 : (now - g_state.lastTime) / 1000;
  g_state.lastTime = now;
  evi::runMainThreadTasks();

  // An app that drives its own frames (deferred replay) acquires and
  // presents inside onDraw; opening one here too would flush a frame the
  // render context never began.
  if (g_state.app->appDrivesFrames())
  {
    g_state.app->onDraw(g_state.window.get(), nullptr, elapsed);
    return;
  }

  evi::Frame* frame = g_state.window->beginFrame();
  if (frame == nullptr)
  {
    return;
  }
  g_state.app->onDraw(g_state.window.get(), frame, elapsed);
  g_state.window->endFrame(frame);
}

// Query string doubles as the command line: ?host=10.0.0.4&port=9640&immediate
// becomes --host=10.0.0.4 --port=9640 --immediate.
std::vector<std::string> argsFromLocation()
{
  std::vector<std::string> args;
  // Copied a byte at a time into our own buffer: the build runs with
  // DYNAMIC_EXECUTION=0, so no eval and no runtime string helpers.
  char query[1024];
  EM_ASM(
      {
        var search = location.search;
        var limit = $1 - 1;
        var count = 0;
        for (var i = 0; i < search.length && count < limit; i++)
        {
          var code = search.charCodeAt(i);
          if (code < 128)
          {
            HEAPU8[$0 + count] = code;
            count++;
          }
        }
        HEAPU8[$0 + count] = 0;
      },
      query,
      (int)sizeof(query));

  std::string all(query);
  if (!all.empty() && all[0] == '?')
  {
    all.erase(0, 1);
  }
  for (size_t start = 0; start < all.size();)
  {
    size_t end = all.find('&', start);
    if (end == std::string::npos)
    {
      end = all.size();
    }
    std::string pair = all.substr(start, end - start);
    start = end + 1;
    if (pair.empty())
    {
      continue;
    }
    size_t equals = pair.find('=');
    args.push_back(
        equals == std::string::npos
            ? "--" + pair
            : "--" + pair.substr(0, equals) + "=" + pair.substr(equals + 1));
  }
  return args;
}
} // namespace

int main(int argc, const char* argv[])
{
  g_argStorage = argsFromLocation();
  std::vector<const char*> argv2;
  argv2.push_back(argc > 0 ? argv[0] : "rive");
  for (const std::string& arg : g_argStorage)
  {
    argv2.push_back(arg.c_str());
  }
  evi::EviArgs eviArgs = evi::parseEviArgs((int)argv2.size(), argv2.data());

  // WebGL first: the GL graphics context builds Rive's render context in
  // its constructor, which needs a current context.
  EmscriptenWebGLContextAttributes attributes;
  emscripten_webgl_init_context_attributes(&attributes);
  attributes.majorVersion = 2;
  attributes.minorVersion = 0;
  // RGBA8: the renderer resolves its multisampled target into the default
  // framebuffer, and a blit between differing formats is an error.
  attributes.alpha = EM_TRUE;
  attributes.depth = EM_TRUE;
  attributes.stencil = EM_TRUE;
  attributes.antialias = EM_FALSE;
  attributes.preserveDrawingBuffer = EM_FALSE;
  attributes.powerPreference = EM_WEBGL_POWER_PREFERENCE_HIGH_PERFORMANCE;
  EMSCRIPTEN_WEBGL_CONTEXT_HANDLE context = emscripten_webgl_create_context(
      kCanvas,
      &attributes);
  if (context <= 0)
  {
    fprintf(stderr, "evi: no WebGL2 context on %s\n", kCanvas);
    return 1;
  }
  emscripten_webgl_make_context_current(context);

  g_state.app = evi_make_app();
  if (!g_state.app->onArgs(rive::Span<const char*>(
          eviArgs.appArgs.data(),
          eviArgs.appArgs.size())))
  {
    return 1;
  }

  g_state.gc = evi::GraphicsContext::make(evi::Backend::GL);
  if (g_state.gc == nullptr)
  {
    fprintf(stderr, "evi: failed to create the GL graphics context\n");
    return 1;
  }

  syncCanvasSize();
  g_state.window = g_state.gc->createWindow(evi::WindowDesc{});
  if (g_state.window == nullptr)
  {
    fprintf(stderr, "evi: failed to create the canvas window\n");
    return 1;
  }

  if (!loadResourcesSync(g_state.app.get()))
  {
    fprintf(stderr, "evi: failed to load resources\n");
    return 1;
  }
  g_state.app->onCreate(g_state.gc.get(), g_state.window.get());

  emscripten_set_mousedown_callback(kCanvas, nullptr, EM_TRUE, onMouseDown);
  emscripten_set_mouseup_callback(kCanvas, nullptr, EM_TRUE, onMouseUp);
  emscripten_set_mousemove_callback(kCanvas, nullptr, EM_TRUE, onMouseMove);
  emscripten_set_mouseleave_callback(kCanvas, nullptr, EM_TRUE, onMouseLeave);
  emscripten_set_mouseenter_callback(kCanvas, nullptr, EM_TRUE, onMouseEnter);
  emscripten_set_mouseup_callback(
      EMSCRIPTEN_EVENT_TARGET_WINDOW,
      nullptr,
      EM_TRUE,
      onWindowMouseUp);
  emscripten_set_wheel_callback(kCanvas, nullptr, EM_TRUE, onWheel);
  emscripten_set_keydown_callback(
      EMSCRIPTEN_EVENT_TARGET_WINDOW,
      nullptr,
      EM_TRUE,
      onKeyDown);
  emscripten_set_keyup_callback(
      EMSCRIPTEN_EVENT_TARGET_WINDOW,
      nullptr,
      EM_TRUE,
      onKeyUp);
  emscripten_set_blur_callback(
      EMSCRIPTEN_EVENT_TARGET_WINDOW,
      nullptr,
      EM_TRUE,
      onBlur);

  // fps 0 = requestAnimationFrame. Never returns.
  emscripten_set_main_loop(tick, 0, true);
  return 0;
}

#endif // EVI_PLATFORM_WEB && !TESTING
