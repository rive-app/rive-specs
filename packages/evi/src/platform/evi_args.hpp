#ifndef _EVI_ARGS_HPP_
#define _EVI_ARGS_HPP_

#include "evi/app.hpp"
#include "evi/graphics_context.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace evi
{

struct EviArgs
{
  Backend backend = Backend::Default;
  bool headless = false;
  uint32_t headlessWidth = 512;
  uint32_t headlessHeight = 512;
  bool viewportGiven = false;
  // Zero runs until the window closes.
  uint32_t frames = 0;
  std::vector<const char*> appArgs;
};

// The evi flags shared by every platform main; anything unrecognized passes
// through to the app. The help's backend list reflects what is compiled in.
inline EviArgs parseEviArgs(int argc, const char* argv[])
{
  EviArgs args;
  for (int i = 1; i < argc; ++i)
  {
    if (strncmp(argv[i], "--backend=", 10) == 0)
    {
      args.backend = parseBackend(argv[i] + 10);
      // Also pass through so a muxer can exec the payload with the
      // same flag (payload parseEviArgs consumes it again).
      args.appArgs.push_back(argv[i]);
    }
    else if (strcmp(argv[i], "--headless") == 0)
    {
      args.headless = true;
      // Also pass through to the app so it knows.
      args.appArgs.push_back(argv[i]);
    }
    else if (strncmp(argv[i], "--viewport=", 11) == 0)
    {
      sscanf(argv[i] + 11, "%ux%u", &args.headlessWidth, &args.headlessHeight);
      args.viewportGiven = true;
      args.appArgs.push_back(argv[i]);
    }
    else if (strncmp(argv[i], "--frames=", 9) == 0)
    {
      args.frames = (uint32_t)strtoul(argv[i] + 9, nullptr, 10);
    }
    else if (strcmp(argv[i], "--help-evi") == 0)
    {
      static const char backends[] =
#ifdef EVI_BACKEND_METAL
          "|metal"
#endif
#ifdef EVI_BACKEND_VK
          "|vulkan"
#endif
#ifdef EVI_BACKEND_GL
          "|gl"
#endif
#ifdef EVI_BACKEND_D3D11
          "|d3d11"
#endif
#ifdef EVI_BACKEND_D3D12
          "|d3d12"
#endif
          "";
      printf(
          "evi flags:\n"
          "  --backend=<%s>\n"
          "  --headless          Run without a window\n"
          "  --viewport=WxH      Headless viewport size\n"
          "  --frames=N          Quit after N windowed frames\n"
          "  --help-evi\n",
          backends[0] == '\0' ? backends : backends + 1);
      exit(0);
    }
    else
    {
      args.appArgs.push_back(argv[i]);
    }
  }
  return args;
}

// Folds in an offscreen run the app asked for from its own flags. Call after
// onArgs and before the headless branch. An explicit --viewport still wins.
inline void applyHeadlessRequest(EviArgs& args, const App& app)
{
  App::HeadlessRequest request = app.headlessRequest();
  if (!request.wanted)
  {
    return;
  }
  args.headless = true;
  if (!args.viewportGiven && request.width != 0 && request.height != 0)
  {
    args.headlessWidth = request.width;
    args.headlessHeight = request.height;
  }
}

// The backend the command line names, else the app's, else Default.
inline void applyPreferredBackend(EviArgs& args, const App& app)
{
  if (args.backend == Backend::Default)
  {
    args.backend = app.preferredBackend();
  }
}

} // namespace evi
#endif
