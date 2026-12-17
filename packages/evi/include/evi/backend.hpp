#ifndef _EVI_BACKEND_HPP_
#define _EVI_BACKEND_HPP_

namespace evi
{

enum class Backend
{
  Default,
  Metal,
  Vulkan,
  GL,
  D3D11,
  D3D12,
};

/// Returns the default backend for the current platform at compile time.
constexpr Backend platformDefaultBackend()
{
#if defined(EVI_BACKEND_METAL)
  return Backend::Metal;
#elif defined(EVI_BACKEND_D3D12)
  return Backend::D3D12;
#elif defined(EVI_BACKEND_D3D11)
  return Backend::D3D11;
#elif defined(EVI_BACKEND_VK)
  return Backend::Vulkan;
#elif defined(EVI_BACKEND_GL)
  return Backend::GL;
#else
  return Backend::GL;
#endif
}

/// Returns the backend name as a string.
inline const char* backendName(Backend b)
{
  switch (b)
  {
    case Backend::Metal:
      return "metal";
    case Backend::Vulkan:
      return "vulkan";
    case Backend::GL:
      return "gl";
    case Backend::D3D11:
      return "d3d11";
    case Backend::D3D12:
      return "d3d12";
    case Backend::Default:
      return backendName(platformDefaultBackend());
  }
  return "unknown";
}

/// Whether this build has the backend; Default always counts.
constexpr bool isBackendBuilt(Backend b)
{
  switch (b)
  {
    case Backend::Default:
      return true;
    case Backend::Metal:
#if defined(EVI_BACKEND_METAL)
      return true;
#else
      return false;
#endif
    case Backend::Vulkan:
#if defined(EVI_BACKEND_VK)
      return true;
#else
      return false;
#endif
    case Backend::GL:
#if defined(EVI_BACKEND_GL)
      return true;
#else
      return false;
#endif
    case Backend::D3D11:
#if defined(EVI_BACKEND_D3D11)
      return true;
#else
      return false;
#endif
    case Backend::D3D12:
#if defined(EVI_BACKEND_D3D12)
      return true;
#else
      return false;
#endif
  }
  return false;
}

/// Case-insensitive name comparison for the parsers below.
inline bool sameName(const char* a, const char* b)
{
  while (*a && *b)
  {
    char ca = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a;
    char cb = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
    if (ca != cb)
      return false;
    ++a;
    ++b;
  }
  return *a == *b;
}

/// Parse a backend name string. Returns Default if unrecognized.
inline Backend parseBackend(const char* name)
{
  if (!name)
    return Backend::Default;
  if (sameName(name, "metal"))
    return Backend::Metal;
  if (sameName(name, "vulkan") || sameName(name, "vk"))
    return Backend::Vulkan;
  if (sameName(name, "gl") || sameName(name, "gles") || sameName(name, "gles3"))
    return Backend::GL;
  if (sameName(name, "d3d11"))
    return Backend::D3D11;
  if (sameName(name, "d3d12"))
    return Backend::D3D12;
  return Backend::Default;
}

/// How the Rive renderer draws paths. Each leans on different GPU features,
/// and one the GPU cannot do falls back to one it can.
enum class RenderMode
{
  /// Raster ordering where the GPU has it, else atomics.
  Default,
  Atomics,
  /// Every path filled clockwise.
  Clockwise,
  /// 4x multisampling.
  MSAA,
  /// No multisampling: every path filled clockwise, its edges antialiased
  /// by bleeding half a pixel out.
  Inkbleed,
};

inline const char* renderModeName(RenderMode mode)
{
  switch (mode)
  {
    case RenderMode::Default:
      return "default";
    case RenderMode::Atomics:
      return "atomics";
    case RenderMode::Clockwise:
      return "clockwise";
    case RenderMode::MSAA:
      return "msaa";
    case RenderMode::Inkbleed:
      return "inkbleed";
  }
  return "unknown";
}

/// False for a name it does not know.
inline bool parseRenderMode(const char* name, RenderMode& out)
{
  const RenderMode modes[] = {
      RenderMode::Default,
      RenderMode::Atomics,
      RenderMode::Clockwise,
      RenderMode::MSAA,
      RenderMode::Inkbleed,
  };
  for (RenderMode mode : modes)
  {
    if (name != nullptr && sameName(name, renderModeName(mode)))
    {
      out = mode;
      return true;
    }
  }
  return false;
}

} // namespace evi
#endif
