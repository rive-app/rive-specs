#ifndef _RIVE_CLI_APP_RUNTIME_EXTENSIONS_HPP_
#define _RIVE_CLI_APP_RUNTIME_EXTENSIONS_HPP_

// The Rive Runtime Extensions an app build ships. `rive build --android|--ios`
// compiles each enabled extension's native sources into the player and
// generates the table below
// (library/runtime_extension/app_runtime_extensions.hpp writes it); every other
// build has none.

#include "rive/wasm/ffi_abi.h"

#include <cstddef>
#include <cstdint>
#include <string>

#if defined(__ANDROID__)
#include <jni.h>
#endif

namespace rive::cli
{
class LogSink;

// An extension's platform hook, from extension.json's
// native.platforms.<platform>.attach: given the app's activity on Android,
// nothing on Apple platforms.
#if defined(__ANDROID__)
using AppRuntimeExtensionAttach = void (*)(JavaVM* vm, jobject activity);
#else
using AppRuntimeExtensionAttach = void (*)(void);
#endif

struct AppRuntimeExtension
{
  // extension.json's name, for messages.
  const char* name;
  const rive_ffi_extension_desc* (*descriptor)(void);
  // Null when the extension needs none.
  AppRuntimeExtensionAttach attach;
};

#ifdef RIVE_PLAYER_RUNTIME_EXTENSIONS
// Defined by the generated table.
extern const AppRuntimeExtension kAppRuntimeExtensions[];
extern const size_t kAppRuntimeExtensionCount;
// The file name of the app's own riv.
extern const char* const kAppRuntimeExtensionFile;
#endif

// Attaches and registers every extension the app was built with, once,
// before any script VM starts. One that fails to register says why on [log]
// and is left out of the grants.
void startAppRuntimeExtensions(LogSink& log);

// The grant set naming every extension startAppRuntimeExtensions registered,
// for FileImportOptions::ffiGrants; 0 when there are none, or when [rivPath] is
// not the app's own file.
uint32_t appRuntimeExtensionGrants(const std::string& rivPath);
} // namespace rive::cli
#endif
