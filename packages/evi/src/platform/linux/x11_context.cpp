#if defined(EVI_PLATFORM_LINUX)

#include "x11_context.hpp"

namespace evi
{
X11Context& x11Context()
{
  static X11Context s_context;
  return s_context;
}
} // namespace evi

#endif
