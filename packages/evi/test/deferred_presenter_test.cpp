#include "catch_amalgamated.hpp"
#include "evi/deferred_presenter.hpp"
#include "evi/graphics_context.hpp"
#include "evi/window.hpp"
#include "rive/factory.hpp"
#include "rive/math/raw_path.hpp"
#include "rive/renderer.hpp"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

using namespace evi;

#if defined(EVI_BACKEND_METAL) || defined(EVI_BACKEND_D3D12)

namespace
{
constexpr uint32_t kSize = 64;
constexpr rive::ColorInt kBlack = 0xFF000000, kRed = 0xFFFF0000,
                         kBlue = 0xFF0000FF;

void setPaced(const char* paced)
{
#ifdef _WIN32
  _putenv_s("EVI_DEFERRED_PACED", paced == nullptr ? "" : paced);
#else
  paced == nullptr ? unsetenv("EVI_DEFERRED_PACED")
                   : setenv("EVI_DEFERRED_PACED", paced, 1);
#endif
}

std::atomic<int> s_wakes{0};
void countWake() { s_wakes++; }

// Waits for playback's wake, as the platform loop does once canAccept refuses.
bool wokenSince(int wakes)
{
  for (int i = 0; i < 5000 && s_wakes <= wakes; i++)
  {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return s_wakes > wakes;
}

struct Recorder
{
  std::unique_ptr<GraphicsContext> gc = GraphicsContext::make(Backend::Default);
  std::vector<std::unique_ptr<Window>> windows;
  DeferredPresenter* presenter = nullptr;
  const char* paced = "1";

  ~Recorder()
  {
    for (auto& window : windows)
    {
      presenter->removeWindow(window.get());
    }
    setPaced(nullptr);
  }

  Window* open()
  {
    setPaced(paced);
    REQUIRE((gc && gc->renderContext() && gc->enableDeferred()));
    presenter = gc->deferredPresenter();
    presenter->setWake(countWake);
    OffscreenWindowDesc desc;
    desc.width = desc.height = kSize;
    windows.push_back(gc->createOffscreenWindow(desc));
    REQUIRE(windows.back() != nullptr);
    return windows.back().get();
  }

  // A window's first frame, and its first after a drain, waits on no drawable.
  void recordAhead(Window* window, rive::ColorInt color)
  {
    REQUIRE(presenter->canAccept(window));
    record(window, color);
  }

  // Asks for a drawable and waits until playback holds one.
  void await(Window* window)
  {
    int wakes = s_wakes;
    REQUIRE_FALSE(presenter->canAccept(window));
    REQUIRE(wokenSince(wakes));
    REQUIRE(presenter->canAccept(window));
  }

  void record(Window* window, rive::ColorInt color)
  {
    Frame* frame = presenter->beginRecord(window);
    rive::Renderer* renderer = gc->beginRiveFrame(frame, kBlack);
    REQUIRE(renderer != nullptr);
    auto paint = gc->factory()->makeRenderPaint();
    paint->color(color);
    renderer->drawPath(makeSquare().get(), paint.get());
    presenter->endRecord(window);
  }

  rive::rcp<rive::RenderPath> makeSquare()
  {
    rive::RawPath raw;
    raw.addRect(rive::AABB(0, 0, kSize, kSize));
    return gc->factory()->makeRenderPath(raw, rive::FillRule::nonZero);
  }

  // Red and blue at the middle of what the window last showed.
  std::pair<int, int> shown(Window* window)
  {
    presenter->drain();
    std::vector<uint8_t> pixels(window->requiredReadbackBytes());
    REQUIRE(window->readPixels(pixels.data(), pixels.size()));
    const size_t middle = (size_t(kSize / 2) * kSize + kSize / 2) * 4;
    return {pixels[middle], pixels[middle + 2]};
  }
};

constexpr std::pair<int, int> kShowsRed{255, 0}, kShowsBlue{0, 255};
} // namespace

TEST_CASE(
    "A paced presenter takes a drawable before each recording",
    "[deferred]")
{
  Recorder recorder;
  Window* window = recorder.open();

  recorder.recordAhead(window, kRed);
  recorder.await(window);
  recorder.record(window, kBlue);
  // The drawable is spoken for, so the next recording has to wait for its own.
  CHECK_FALSE(recorder.presenter->canAccept(window));
  CHECK(recorder.shown(window) == kShowsBlue);
}

TEST_CASE("A drained presenter records the next frame ahead", "[deferred]")
{
  Recorder recorder;
  Window* window = recorder.open();

  recorder.recordAhead(window, kRed);
  recorder.await(window);
  recorder.presenter->drain();
  recorder.recordAhead(window, kBlue);

  // A request the drain drops still ends the loop's wait.
  int wakes = s_wakes;
  REQUIRE_FALSE(recorder.presenter->canAccept(window));
  recorder.presenter->drain();
  REQUIRE(wokenSince(wakes));
  CHECK(recorder.shown(window) == kShowsBlue);
}

TEST_CASE("A recording that opens no frame keeps its drawable", "[deferred]")
{
  Recorder recorder;
  Window* window = recorder.open();

  // Passing up the frame that records ahead leaves the window waiting on a
  // drawable with nothing recorded yet.
  REQUIRE(recorder.presenter->canAccept(window));
  recorder.await(window);
  recorder.presenter->beginRecord(window);
  recorder.presenter->endRecord(window);
  CHECK(recorder.presenter->canAccept(window));

  // Making a path is recorded work, yet draws nothing into the window.
  int wakes = s_wakes;
  recorder.presenter->beginRecord(window);
  auto path = recorder.makeSquare();
  recorder.presenter->endRecord(window);
  REQUIRE(wokenSince(wakes));
  REQUIRE(recorder.presenter->canAccept(window));
  recorder.record(window, kBlue);
  CHECK(recorder.shown(window) == kShowsBlue);
}

TEST_CASE("Each window records into its own drawable", "[deferred]")
{
  Recorder recorder;
  Window* first = recorder.open();
  Window* second = recorder.open();
  recorder.recordAhead(first, kRed);
  recorder.recordAhead(second, kBlue);

  int wakes = s_wakes;
  REQUIRE_FALSE(recorder.presenter->canAccept(first));
  REQUIRE_FALSE(recorder.presenter->canAccept(second));
  REQUIRE(wokenSince(wakes + 1));
  REQUIRE(recorder.presenter->canAccept(first));
  REQUIRE(recorder.presenter->canAccept(second));

  recorder.record(first, kBlue);
  recorder.record(second, kRed);
  CHECK_FALSE(recorder.presenter->canAccept(first));
  CHECK(recorder.shown(first) == kShowsBlue);
  CHECK(recorder.shown(second) == kShowsRed);
}

TEST_CASE("An unpaced presenter records ahead of playback", "[deferred]")
{
  Recorder recorder;
  recorder.paced = "0";
  Window* window = recorder.open();

  recorder.recordAhead(window, kRed);
  recorder.recordAhead(window, kBlue);
  CHECK(recorder.shown(window) == kShowsBlue);
}

#endif
