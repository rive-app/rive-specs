#define TESTING
#include "catch_amalgamated.hpp"
#include "evi/app.hpp"
#include "evi/backend.hpp"
#include "evi/event.hpp"
#include "evi/window.hpp"
#include "evi/graphics_context.hpp"

using namespace evi;

// --------------------------------------------------------------------------
// Title bar API defaults: what a window and an app that never opt in get.
// --------------------------------------------------------------------------
namespace
{
class DefaultWindow : public Window
{
public:
  uint32_t width() const override { return 0; }
  uint32_t height() const override { return 0; }
  Frame* beginFrame() override { return nullptr; }
  void endFrame(Frame*) override {}
};

class DefaultApp : public App
{};
} // namespace

TEST_CASE(
    "Title bar defaults to Standard with nothing overlapping",
    "[window][titlebar]")
{
  WindowDesc desc;
  REQUIRE(desc.titleBar.style == TitleBarStyle::Standard);
  REQUIRE(desc.titleBar.controlsX < 0.0f);
  REQUIRE(desc.titleBar.controlsY < 0.0f);

  WindowChrome chrome;
  REQUIRE_FALSE(chrome.overlapsContent());
  chrome.titleBarHeight = 52.0f;
  REQUIRE(chrome.overlapsContent());
  chrome = {};
  chrome.controlsWidth = 60.0f;
  REQUIRE(chrome.overlapsContent());

  DefaultWindow window;
  REQUIRE(window.titleBar().style == TitleBarStyle::Standard);
  REQUIRE_FALSE(window.chrome().overlapsContent());
  // A platform without the style accepts and ignores the request.
  TitleBarDesc integrated;
  integrated.style = TitleBarStyle::Integrated;
  window.setTitleBar(integrated);
  REQUIRE(window.titleBar().style == TitleBarStyle::Standard);

  DefaultApp app;
  PointerEvent press;
  REQUIRE_FALSE(app.onWindowDragHitTest(&window, press));
}

// --------------------------------------------------------------------------
// Backend enum tests
// --------------------------------------------------------------------------
TEST_CASE("Backend enum basics", "[backend]")
{
  SECTION("Default resolves to a real backend")
  {
    Backend b = platformDefaultBackend();
    REQUIRE(b != Backend::Default);
  }

  SECTION("backendName round-trips through parseBackend")
  {
    for (auto b :
         {Backend::Metal,
          Backend::Vulkan,
          Backend::GL,
          Backend::D3D11,
          Backend::D3D12})
    {
      const char* name = backendName(b);
      REQUIRE(name != nullptr);
      Backend parsed = parseBackend(name);
      REQUIRE(parsed == b);
    }
  }

  SECTION("parseBackend handles aliases")
  {
    REQUIRE(parseBackend("vk") == Backend::Vulkan);
    REQUIRE(parseBackend("gles") == Backend::GL);
    REQUIRE(parseBackend("gles3") == Backend::GL);
    REQUIRE(parseBackend("METAL") == Backend::Metal);
    REQUIRE(parseBackend(nullptr) == Backend::Default);
    REQUIRE(parseBackend("nonsense") == Backend::Default);
  }
}

// --------------------------------------------------------------------------
// Event struct tests
// --------------------------------------------------------------------------
TEST_CASE("Event structs are zero-initialized", "[event]")
{
  KeyboardEvent key{};
  REQUIRE(key.key == KeyCode::Unknown);
  REQUIRE(key.modifiers == ModifierKeys::None);
  REQUIRE(key.isRepeat == false);

  PointerEvent ptr{};
  REQUIRE(ptr.x == 0.0f);
  REQUIRE(ptr.y == 0.0f);
  REQUIRE(ptr.button == PointerButton::None);

  FileDropEvent drop{};
  REQUIRE(drop.filename == nullptr);
  REQUIRE(drop.data == nullptr);
  REQUIRE(drop.dataSize == 0);

  ResizeEvent resize{};
  REQUIRE(resize.width == 0);
  REQUIRE(resize.height == 0);
  REQUIRE(resize.dpiScale == 1.0f);
}

TEST_CASE("ModifierKeys bitwise ops", "[event]")
{
  ModifierKeys m = ModifierKeys::Shift | ModifierKeys::Control;
  REQUIRE((m & ModifierKeys::Shift));
  REQUIRE((m & ModifierKeys::Control));
  REQUIRE_FALSE((m & ModifierKeys::Alt));
}

// --------------------------------------------------------------------------
// Window and Frame interface tests (offscreen not yet implemented)
// --------------------------------------------------------------------------
TEST_CASE("WindowDesc defaults", "[window]")
{
  WindowDesc desc;
  REQUIRE(desc.width == 640);
  REQUIRE(desc.height == 480);
  REQUIRE(desc.highDPI == true);
  REQUIRE(desc.resizable == true);
  REQUIRE(desc.enableFileDrop == true);
}

TEST_CASE("OffscreenWindowDesc defaults", "[window]")
{
  OffscreenWindowDesc desc;
  REQUIRE(desc.width == 512);
  REQUIRE(desc.height == 512);
  REQUIRE(desc.colorFormat == PixelFormat::RGBA8_UNORM);
  REQUIRE(desc.sampleCount == 1);
  REQUIRE(desc.depthStencil == false);
  REQUIRE(desc.readback == true);
}

// --------------------------------------------------------------------------
// GraphicsContext factory test
// --------------------------------------------------------------------------
TEST_CASE("GraphicsContext::make with platform default", "[graphics]")
{
  auto gc = GraphicsContext::make(Backend::Default);
  // Should succeed on the test platform (macOS → Metal).
  REQUIRE(gc != nullptr);
  REQUIRE(gc->renderContext() != nullptr);
  REQUIRE(gc->factory() != nullptr);
  REQUIRE(gc->backend() == platformDefaultBackend());
}

TEST_CASE(
    "GraphicsContext::make with unsupported backend returns nullptr",
    "[graphics]")
{
  // On macOS, D3D11 is not compiled in.
#if defined(EVI_BACKEND_METAL) && !defined(EVI_BACKEND_D3D11)
  auto gc = GraphicsContext::make(Backend::D3D11);
  REQUIRE(gc == nullptr);
#endif
}

// --------------------------------------------------------------------------
// Resource registration test
// --------------------------------------------------------------------------
TEST_CASE("Resource registration", "[resource]")
{
  // Clear any leftover resources.
  Resource::pendingResources().clear();

  class TestResource : public Resource
  {
  public:
    TestResource() : Resource("test.bin") {}
    bool loaded(rive::Span<uint8_t> bytes) override
    {
      m_loaded = true;
      return bytes.size() > 0;
    }
    bool m_loaded = false;
  };

  TestResource r;
  REQUIRE(Resource::pendingResources().size() == 1);
  REQUIRE(Resource::pendingResources()[0] == &r);

  // Simulate loading.
  uint8_t data[] = {1, 2, 3};
  REQUIRE(r.loaded(rive::Span<uint8_t>(data, 3)));
  REQUIRE(r.m_loaded == true);
}

// --------------------------------------------------------------------------
// App subclass test
// --------------------------------------------------------------------------
TEST_CASE("App base class has safe defaults", "[app]")
{
  class TestApp : public App
  {};

  TestApp app;
  const char* args[] = {"--foo", "--bar"};
  REQUIRE(app.onArgs(rive::Span<const char*>(args, 2)) == true);

  REQUIRE(app.graphics() == nullptr);
  REQUIRE(app.primaryWindow() == nullptr);

  // Event methods should not crash when called on a base app.
  KeyboardEvent keyEvt{};
  app.onKeyDown(nullptr, keyEvt);
  app.onKeyUp(nullptr, keyEvt);

  PointerEvent ptrEvt{};
  app.onPointerDown(nullptr, ptrEvt);
  app.onPointerUp(nullptr, ptrEvt);
  app.onPointerMove(nullptr, ptrEvt);
  app.onScroll(nullptr, ptrEvt);

  FileDropEvent dropEvt{};
  app.onFileDrop(nullptr, dropEvt);

  ResizeEvent resizeEvt{};
  app.onResize(nullptr, resizeEvt);

  app.onLifecycle(LifecycleEvent::Suspend);
  app.onLifecycle(LifecycleEvent::Resume);

  app.onDestroy();
}
