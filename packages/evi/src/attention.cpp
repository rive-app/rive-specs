#include "evi/attention.hpp"

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#if !defined(__APPLE__) || !TARGET_OS_OSX

namespace evi
{
void setBadge(const std::string&) {}
void requestAttention() {}
} // namespace evi

#endif
