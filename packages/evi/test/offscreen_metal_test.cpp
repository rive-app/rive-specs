#define TESTING
#include "catch_amalgamated.hpp"
#include "evi/graphics_context.hpp"

using namespace evi;

#if defined(EVI_BACKEND_METAL)

TEST_CASE("Offscreen Metal window creates and renders", "[offscreen][metal]")
{
  auto gc = GraphicsContext::make(Backend::Metal);
  REQUIRE(gc != nullptr);

  OffscreenWindowDesc desc;
  desc.width = 64;
  desc.height = 64;
  auto window = gc->createOffscreenWindow(desc);
  REQUIRE(window != nullptr);
  REQUIRE(window->isOffscreen());
  REQUIRE(window->width() == 64);
  REQUIRE(window->height() == 64);
  REQUIRE(window->requiredReadbackBytes() == 64 * 64 * 4);

  // Render a frame with a known clear color.
  auto* frame = window->beginFrame();
  REQUIRE(frame != nullptr);
  REQUIRE(frame->width() == 64);
  REQUIRE(frame->height() == 64);
  REQUIRE(frame->renderTarget() != nullptr);

  // Clear to bright red (0xFFFF0000 = AARRGGBB → R=255, G=0, B=0, A=255).
  auto* rc = gc->renderContext();
  rc->beginFrame({
      .renderTargetWidth = frame->width(),
      .renderTargetHeight = frame->height(),
      .loadAction = rive::gpu::LoadAction::clear,
      .clearColor = 0xFFFF0000,
  });
  // Don't flush — endFrame owns the flush.

  window->endFrame(frame);

  // Read pixels back.
  std::vector<uint8_t> pixels(window->requiredReadbackBytes());
  REQUIRE(window->readPixels(pixels.data(), pixels.size()));

  // Check the center pixel is red (RGBA order after BGRA→RGBA conversion).
  size_t centerIdx = (32 * 64 + 32) * 4;
  CHECK(pixels[centerIdx + 0] == 255); // R
  CHECK(pixels[centerIdx + 1] == 0);   // G
  CHECK(pixels[centerIdx + 2] == 0);   // B
  CHECK(pixels[centerIdx + 3] == 255); // A
}

TEST_CASE(
    "Offscreen Metal readPixels on unrendered window returns false",
    "[offscreen][metal]")
{
  auto gc = GraphicsContext::make(Backend::Metal);
  REQUIRE(gc != nullptr);

  OffscreenWindowDesc desc;
  desc.width = 16;
  desc.height = 16;
  auto window = gc->createOffscreenWindow(desc);
  REQUIRE(window != nullptr);

  // No frame rendered yet — readPixels should fail.
  std::vector<uint8_t> pixels(window->requiredReadbackBytes());
  REQUIRE_FALSE(window->readPixels(pixels.data(), pixels.size()));
}

TEST_CASE("Offscreen Metal multiple frames", "[offscreen][metal]")
{
  auto gc = GraphicsContext::make(Backend::Metal);
  REQUIRE(gc != nullptr);

  OffscreenWindowDesc desc;
  desc.width = 32;
  desc.height = 32;
  auto window = gc->createOffscreenWindow(desc);
  REQUIRE(window != nullptr);

  auto* rc = gc->renderContext();

  // Render two frames with different clear colors and verify each.
  uint32_t colors[] = {0xFF00FF00, 0xFF0000FF}; // Green, Blue
  uint8_t expected[][3] = {{0, 255, 0}, {0, 0, 255}};

  for (int i = 0; i < 2; ++i)
  {
    auto* frame = window->beginFrame();
    REQUIRE(frame != nullptr);

    rc->beginFrame({
        .renderTargetWidth = frame->width(),
        .renderTargetHeight = frame->height(),
        .loadAction = rive::gpu::LoadAction::clear,
        .clearColor = colors[i],
    });
    // Don't flush — endFrame owns the flush.
    window->endFrame(frame);

    std::vector<uint8_t> pixels(window->requiredReadbackBytes());
    REQUIRE(window->readPixels(pixels.data(), pixels.size()));

    size_t idx = (16 * 32 + 16) * 4;
    CHECK(pixels[idx + 0] == expected[i][0]); // R
    CHECK(pixels[idx + 1] == expected[i][1]); // G
    CHECK(pixels[idx + 2] == expected[i][2]); // B
    CHECK(pixels[idx + 3] == 255);            // A
  }
}

#endif // EVI_BACKEND_METAL
