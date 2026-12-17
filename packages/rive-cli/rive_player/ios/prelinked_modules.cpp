// iOS maps no code at runtime, so --aot bakes modules in. The Xcode target
// compiles this, not the prebuilt player library, so each app bakes its own.
#include <TargetConditionals.h>

#if !TARGET_OS_SIMULATOR &&                                                    \
    __has_include("../../prelinked/prelinked_modules.inc")
#include "rive/wasm/prelinked_aot.hpp"
#include "../../prelinked/prelinked_modules.inc"
#endif
