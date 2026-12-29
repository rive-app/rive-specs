#include "rive_cli/player/app_runtime_extensions.hpp"

#include "rive/wasm/runtime_extension.hpp"
#include "rive_cli/player/app_file.hpp"
#include "rive_cli/player/log_sink.hpp"

#include <atomic>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#if defined(RIVE_PLAYER_RUNTIME_EXTENSIONS) && defined(__ANDROID__)
#include "evi/android.hpp"
#endif

namespace rive::cli
{
namespace
{
#ifdef RIVE_PLAYER_RUNTIME_EXTENSIONS
std::atomic<uint32_t> s_grants{0};

bool isOwnFile(const std::string& rivPath)
{
#if defined(__ANDROID__)
  ANativeActivity* activity = evi::android::activity();
  return activity != nullptr && isAppFile(
                                    activity->internalDataPath,
                                    kAppRuntimeExtensionFile,
                                    rivPath);
#elif defined(EVI_PLATFORM_IOS)
  return isAppFile(
      decomposed(appBundleDirectory()),
      decomposed(kAppRuntimeExtensionFile),
      decomposed(rivPath));
#else
  return false;
#endif
}
#endif
} // namespace

void startAppRuntimeExtensions(LogSink& log)
{
#ifdef RIVE_PLAYER_RUNTIME_EXTENSIONS
  static std::once_flag once;
  std::call_once(once, [&log]() {
    std::vector<std::string> registered;
    for (size_t i = 0; i < kAppRuntimeExtensionCount; i++)
    {
      const AppRuntimeExtension& extension = kAppRuntimeExtensions[i];
      if (extension.attach != nullptr)
      {
#if defined(__ANDROID__)
        ANativeActivity* activity = evi::android::activity();
        if (activity == nullptr)
        {
          log.appendSystem(
              std::string("runtime extension ") + extension.name +
              " left out: no Android activity to attach to");
          continue;
        }
        extension.attach(activity->vm, activity->clazz);
#else
        extension.attach();
#endif
      }
      RuntimeExtension descriptor(extension.descriptor());
      ffi::RegisterResult result = registerRuntimeExtension(descriptor);
      if (!result)
      {
        log.appendSystem(
            std::string("runtime extension ") + extension.name +
            " did not register: " + result.message());
        continue;
      }
      registered.push_back(descriptor.name());
    }
    if (registered.empty())
    {
      return;
    }
    std::vector<std::string_view> names(registered.begin(), registered.end());
    // Kept for the life of the app; every file it imports retains it too.
    s_grants.store(grantRuntimeExtensions(
        Span<const std::string_view>(names.data(), names.size())));
  });
#else
  (void)log;
#endif
}

uint32_t appRuntimeExtensionGrants(const std::string& rivPath)
{
#ifdef RIVE_PLAYER_RUNTIME_EXTENSIONS
  return isOwnFile(rivPath) ? s_grants.load() : 0;
#else
  (void)rivPath;
  return 0;
#endif
}
} // namespace rive::cli
