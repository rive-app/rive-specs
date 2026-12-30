#if defined(EVI_PLATFORM_ANDROID) && !defined(TESTING)

#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#include <android/configuration.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <atomic>
#include <jni.h>
#include <pthread.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "evi/app.hpp"
#include "evi/android.hpp"
#include "evi/backend.hpp"
#include "evi/on_screen_keyboard.hpp"
#include "../../backend/gl/graphics_context_gl.h"
#include "../../backend/native_window_ops.h"
#include "input_android.h"
#include "../hold_audio.hpp"
#include "../main_thread_tasks.hpp"
#if defined(EVI_BACKEND_VK)
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <vulkan/vulkan.h>
#include "../../backend/vulkan/graphics_context_vulkan.h"
#include "rive_vk_bootstrap/vulkan_instance.hpp"
#endif

extern bool loadResourcesSync(evi::App* app);

#define LOG_TAG "evi"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// --------------------------------------------------------------------------
// EGL setup
// --------------------------------------------------------------------------
struct EGLState
{
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLSurface surface = EGL_NO_SURFACE;
  EGLContext context = EGL_NO_CONTEXT;
  EGLConfig config = nullptr;
  int32_t width = 0;
  int32_t height = 0;
};

// A surface for window on the context eglInit makes.
static bool eglAttach(EGLState& state, ANativeWindow* window)
{
  EGLint format;
  eglGetConfigAttrib(
      state.display,
      state.config,
      EGL_NATIVE_VISUAL_ID,
      &format);
  ANativeWindow_setBuffersGeometry(window, 0, 0, format);

  state.surface = eglCreateWindowSurface(
      state.display,
      state.config,
      window,
      nullptr);

  if (eglMakeCurrent(
          state.display,
          state.surface,
          state.surface,
          state.context) == EGL_FALSE)
  {
    LOGE("eglMakeCurrent failed");
    return false;
  }

  eglQuerySurface(state.display, state.surface, EGL_WIDTH, &state.width);
  eglQuerySurface(state.display, state.surface, EGL_HEIGHT, &state.height);

  LOGI("EGL initialized: %dx%d", state.width, state.height);
  return true;
}

static bool eglInit(EGLState& state, ANativeWindow* window)
{
  state.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  eglInitialize(state.display, nullptr, nullptr);

  const EGLint configAttribs[] = {
      EGL_SURFACE_TYPE,
      EGL_WINDOW_BIT,
      EGL_RED_SIZE,
      8,
      EGL_GREEN_SIZE,
      8,
      EGL_BLUE_SIZE,
      8,
      EGL_ALPHA_SIZE,
      8,
      EGL_DEPTH_SIZE,
      24,
      EGL_STENCIL_SIZE,
      8,
      EGL_RENDERABLE_TYPE,
      EGL_OPENGL_ES3_BIT,
      EGL_NONE,
  };

  EGLint numConfigs;
  eglChooseConfig(state.display, configAttribs, &state.config, 1, &numConfigs);
  if (numConfigs == 0)
  {
    LOGE("eglChooseConfig returned 0 configs");
    return false;
  }

  const EGLint contextAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  state.context = eglCreateContext(
      state.display,
      state.config,
      EGL_NO_CONTEXT,
      contextAttribs);
  return eglAttach(state, window);
}

// The context stays current without a surface, which Android has from API
// 24, so GL work while the app is off screen still has somewhere to go.
static void eglDetach(EGLState& state)
{
  eglMakeCurrent(state.display, EGL_NO_SURFACE, EGL_NO_SURFACE, state.context);
  eglDestroySurface(state.display, state.surface);
  state.surface = EGL_NO_SURFACE;
}

static void eglTeardown(EGLState& state)
{
  if (state.display != EGL_NO_DISPLAY)
  {
    eglMakeCurrent(
        state.display,
        EGL_NO_SURFACE,
        EGL_NO_SURFACE,
        EGL_NO_CONTEXT);
    if (state.surface != EGL_NO_SURFACE)
      eglDestroySurface(state.display, state.surface);
    if (state.context != EGL_NO_CONTEXT)
      eglDestroyContext(state.display, state.context);
    eglTerminate(state.display);
  }
  state = {};
}

// --------------------------------------------------------------------------
// Activity state
// --------------------------------------------------------------------------
class AndroidWindowOps : public evi::NativeWindowOps
{
public:
  void setTitle(const char*) override {}
  float dpiScale() const override { return m_scale; }

  void readDensity(ANativeActivity* activity)
  {
    AConfiguration* config = AConfiguration_new();
    AConfiguration_fromAssetManager(config, activity->assetManager);
    int32_t density = AConfiguration_getDensity(config);
    AConfiguration_delete(config);
    m_scale = density > 0 && density != ACONFIGURATION_DENSITY_ANY &&
                      density != ACONFIGURATION_DENSITY_NONE
                  ? density / float(ACONFIGURATION_DENSITY_MEDIUM)
                  : 1.f;
  }

private:
  float m_scale = 1.f;
};

struct ActivityState
{
  ANativeActivity* activity = nullptr;
  ANativeWindow* nativeWindow = nullptr;
  std::unique_ptr<evi::App> app;
  std::unique_ptr<evi::GraphicsContext> gc;
  std::unique_ptr<evi::Window> window;
  AndroidWindowOps windowOps;
  EGLState egl;
  bool running = false;
  bool hasFocus = false;
  bool hasWindow = false;
  pthread_t renderThread;
  pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
  bool requestInit = false;
  bool requestTeardown = false;
  bool requestDestroy = false;
  bool headless = false;
  bool headlessDone = false;
  AInputQueue* inputQueue = nullptr;
  std::vector<evi::android::InputRecord> pendingInput;
};

static bool hasAsset(ANativeActivity* activity, const char* name)
{
  AAsset* asset = AAssetManager_open(
      activity->assetManager,
      name,
      AASSET_MODE_UNKNOWN);
  if (asset == nullptr)
    return false;
  AAsset_close(asset);
  return true;
}

// Read a string intent extra from the NativeActivity. Returns empty string
// if the extra is absent, the JNI call fails or the app is a store build.
//
// Equivalent Java:
//   String v = activity.getIntent().getStringExtra(name);
static std::string getIntentStringExtra(
    ANativeActivity* activity,
    const char* name)
{
  std::string result;
  // Any app on the device can start a store build with extras it chose.
  if (hasAsset(activity, "evi_store_build"))
    return result;
  JNIEnv* env = nullptr;
  if (activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK)
    return result;

  jclass activityClass = env->GetObjectClass(activity->clazz);
  jmethodID getIntent = env->GetMethodID(
      activityClass,
      "getIntent",
      "()Landroid/content/Intent;");
  if (getIntent == nullptr)
    goto done;
  {
    jobject intent = env->CallObjectMethod(activity->clazz, getIntent);
    if (intent == nullptr)
      goto done;
    jclass intentClass = env->GetObjectClass(intent);
    jmethodID getStringExtra = env->GetMethodID(
        intentClass,
        "getStringExtra",
        "(Ljava/lang/String;)Ljava/lang/String;");
    if (getStringExtra == nullptr)
      goto done;
    jstring key = env->NewStringUTF(name);
    jstring val = (jstring)env->CallObjectMethod(intent, getStringExtra, key);
    env->DeleteLocalRef(key);
    if (val != nullptr)
    {
      const char* s = env->GetStringUTFChars(val, nullptr);
      if (s != nullptr)
      {
        result = s;
        env->ReleaseStringUTFChars(val, s);
      }
      env->DeleteLocalRef(val);
    }
  }
done:
  // Exceptions from CallObjectMethod would propagate through the JVM;
  // clear so we don't abort.
  if (env->ExceptionCheck())
    env->ExceptionClear();
  activity->vm->DetachCurrentThread();
  return result;
}

// Extract every file in the APK's assets/ to the activity's internalDataPath
// so the app can read them via normal stdio. Returns the full path to a file
// named `defaultRivBaseName`, or with an empty name the first .riv, else
// empty.
static std::string extractAssets(
    ANativeActivity* activity,
    const char* defaultRivBaseName,
    std::vector<std::string>& extractedPaths)
{
  std::string foundRiv;
  AAssetManager* mgr = activity->assetManager;
  if (!mgr)
    return foundRiv;
  AAssetDir* dir = AAssetManager_openDir(mgr, "");
  if (!dir)
    return foundRiv;

  // Ensure internalDataPath exists.
  mkdir(activity->internalDataPath, 0770);

  // A reinstall keeps app data, so assets the new APK dropped must go.
  std::string dataPath = activity->internalDataPath;
  std::string manifestPath = dataPath + "/.extracted_assets";
  if (FILE* previous = fopen(manifestPath.c_str(), "r"))
  {
    char line[1024];
    while (fgets(line, sizeof(line), previous))
    {
      line[strcspn(line, "\n")] = '\0';
      unlink((dataPath + "/" + line).c_str());
    }
    fclose(previous);
  }
  FILE* manifest = fopen(manifestPath.c_str(), "w");

  const char* name;
  while ((name = AAssetDir_getNextFileName(dir)) != nullptr)
  {
    AAsset* asset = AAssetManager_open(mgr, name, AASSET_MODE_BUFFER);
    if (!asset)
      continue;
    off_t size = AAsset_getLength(asset);
    const void* buf = AAsset_getBuffer(asset);
    std::string outPath = dataPath + "/" + name;
    FILE* fp = fopen(outPath.c_str(), "wb");
    if (fp)
    {
      fwrite(buf, 1, static_cast<size_t>(size), fp);
      fclose(fp);
      extractedPaths.push_back(outPath);
      if (manifest)
        fprintf(manifest, "%s\n", name);
      LOGI(
          "extracted asset: %s (%lld bytes) -> %s",
          name,
          static_cast<long long>(size),
          outPath.c_str());
      size_t length = strlen(name);
      if (length > 4 && strcmp(name + length - 4, ".aot") == 0)
      {
        // Scripts compiled for a bundled file, which the runtime looks for
        // here.
        setenv("RIVE_WASM_AOT_CACHE", dataPath.c_str(), 0);
      }
      bool isRiv = length > 4 && strcmp(name + length - 4, ".riv") == 0;
      if (defaultRivBaseName[0] == '\0' ? isRiv && foundRiv.empty()
                                        : strcmp(name, defaultRivBaseName) == 0)
      {
        foundRiv = outPath;
      }
    }
    AAsset_close(asset);
  }
  AAssetDir_close(dir);
  if (manifest)
    fclose(manifest);
  return foundRiv;
}

static bool eglInitSurfaceless(EGLState& state)
{
  state.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (state.display == EGL_NO_DISPLAY)
    return false;
  if (!eglInitialize(state.display, nullptr, nullptr))
    return false;
  const EGLint configAttribs[] = {
      EGL_SURFACE_TYPE,
      EGL_PBUFFER_BIT,
      EGL_RED_SIZE,
      8,
      EGL_GREEN_SIZE,
      8,
      EGL_BLUE_SIZE,
      8,
      EGL_ALPHA_SIZE,
      8,
      EGL_DEPTH_SIZE,
      24,
      EGL_STENCIL_SIZE,
      8,
      EGL_RENDERABLE_TYPE,
      EGL_OPENGL_ES3_BIT,
      EGL_NONE,
  };
  EGLint numConfigs = 0;
  if (!eglChooseConfig(
          state.display,
          configAttribs,
          &state.config,
          1,
          &numConfigs) ||
      numConfigs == 0)
    return false;
  const EGLint contextAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  state.context = eglCreateContext(
      state.display,
      state.config,
      EGL_NO_CONTEXT,
      contextAttribs);
  if (state.context == EGL_NO_CONTEXT)
    return false;
  if (!eglMakeCurrent(
          state.display,
          EGL_NO_SURFACE,
          EGL_NO_SURFACE,
          state.context))
  {
    // Android devices support EGL_KHR_surfaceless_context by spec
    // from API 24; if make_current fails anyway, fall back to a
    // 1x1 pbuffer.
    const EGLint pbufferAttribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    state.surface = eglCreatePbufferSurface(
        state.display,
        state.config,
        pbufferAttribs);
    if (state.surface == EGL_NO_SURFACE || !eglMakeCurrent(
                                               state.display,
                                               state.surface,
                                               state.surface,
                                               state.context))
      return false;
  }
  return true;
}

static bool initGL(ActivityState* state)
{
  if (!eglInit(state->egl, state->nativeWindow))
  {
    LOGE("EGL init failed");
    return false;
  }

  state->gc = evi::GraphicsContext::make(evi::Backend::GL);
  if (!state->gc)
  {
    LOGE("Failed to create GL graphics context");
    return false;
  }

  auto* glGC = static_cast<evi::GLGraphicsContext*>(state->gc.get());
  state->window = glGC->createWindowWithEGL(
      state->egl.display,
      state->egl.surface,
      state->egl.context,
      state->nativeWindow,
      static_cast<uint32_t>(state->egl.width),
      static_cast<uint32_t>(state->egl.height),
      &state->windowOps);
  return state->window != nullptr;
}

// Headless GL: surfaceless EGL context + OffscreenGLWindow (FBO + readback).
static bool initGLHeadless(
    ActivityState* state,
    uint32_t width,
    uint32_t height)
{
  if (!eglInitSurfaceless(state->egl))
  {
    LOGE("surfaceless EGL init failed");
    return false;
  }
  state->gc = evi::GraphicsContext::make(evi::Backend::GL);
  if (!state->gc)
    return false;
  evi::OffscreenWindowDesc desc;
  desc.width = width;
  desc.height = height;
  state->window = state->gc->createOffscreenWindow(desc);
  return state->window != nullptr;
}

#if defined(EVI_BACKEND_VK)
// Headless Vulkan: no surface, no swapchain — the context is created with
// wantPresentation=false, and the app uses createOffscreenWindow which
// backs itself with a VulkanHeadlessFrameSynchronizer (FBO-like VkImage +
// CB ring + image→buffer readback).
static bool initVulkanHeadless(
    ActivityState* state,
    uint32_t width,
    uint32_t height,
    evi::VulkanContextOptions opts = {},
    bool readback = true)
{
  opts.wantPresentation = false;
  state->gc = evi::VulkanGraphicsContext::Make(opts);
  if (!state->gc)
    return false;
  evi::OffscreenWindowDesc desc;
  desc.width = width;
  desc.height = height;
  desc.readback = readback;
  state->window = state->gc->createOffscreenWindow(desc);
  return state->window != nullptr;
}

static bool initVulkan(ActivityState* state)
{
  state->gc = evi::GraphicsContext::make(evi::Backend::Vulkan);
  if (!state->gc)
  {
    LOGE("Failed to create Vulkan graphics context");
    return false;
  }
  auto* vkGC = static_cast<evi::VulkanGraphicsContext*>(state->gc.get());

  // Create VkSurfaceKHR from ANativeWindow.
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  VkAndroidSurfaceCreateInfoKHR info = {
      VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
      nullptr,
      0,
      state->nativeWindow,
  };
  // VK_NO_PROTOTYPES is defined for rive's vulkan builds, so load the
  // extension proc via the VulkanInstance's vkGetInstanceProcAddr.
  auto vkGetInstanceProcAddrPtr = vkGC->vulkanInstance()
                                      ->getVkGetInstanceProcAddrPtr();
  auto
      createAndroidSurfaceKHR = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(
          vkGetInstanceProcAddrPtr(
              vkGC->vulkanInstance()->vkInstance(),
              "vkCreateAndroidSurfaceKHR"));
  if (!createAndroidSurfaceKHR || createAndroidSurfaceKHR(
                                      vkGC->vulkanInstance()->vkInstance(),
                                      &info,
                                      nullptr,
                                      &surface) != VK_SUCCESS)
  {
    LOGE("vkCreateAndroidSurfaceKHR failed");
    return false;
  }

  uint32_t w = static_cast<uint32_t>(
      ANativeWindow_getWidth(state->nativeWindow));
  uint32_t h = static_cast<uint32_t>(
      ANativeWindow_getHeight(state->nativeWindow));
  state->window = vkGC->createWindowWithSurface(
      surface,
      w,
      h,
      &state->windowOps);
  return state->window != nullptr;
}
#endif

// Set once the app has said it shows through a headset.
static bool headsetHost = false;

#if defined(EVI_BACKEND_VK)
// Defined by an app that shows through a headset's compositor. It adds the
// runtime's Vulkan extensions and returns true to skip the swapchain.
extern "C" bool evi_android_xr_vulkan(
    ANativeActivity* activity,
    evi::VulkanContextOptions* options) __attribute__((weak));
#endif

static void initGraphics(ActivityState* state)
{
  // Intent extras: `backend` = gl | vulkan (default vulkan when compiled
  //                in), also taken from a --backend= flag in `args`;
  //                `headless` = true (default false, i.e. windowed);
  //                `frames`   = N frame count for headless (default 15);
  //                `viewport` = WxH viewport size for headless (default
  //                512x512);
  //                `riv`      = basename of a bundled .riv to load
  //                (default: the first bundled .riv);
  //                `args`     = space separated app flags, passed through;
  //                `env`      = KEY=VALUE pairs joined by ';', exported
  //                before the app boots (a device has no shell env).
  std::string backendReq = getIntentStringExtra(state->activity, "backend");
  std::string headlessReq = getIntentStringExtra(state->activity, "headless");
  std::string framesReq = getIntentStringExtra(state->activity, "frames");
  std::string viewportReq = getIntentStringExtra(state->activity, "viewport");
  std::string rivReq = getIntentStringExtra(state->activity, "riv");
  std::string argsReq = getIntentStringExtra(state->activity, "args");
  std::string envReq = getIntentStringExtra(state->activity, "env");
  for (size_t start = 0; start < envReq.size();)
  {
    size_t end = envReq.find(';', start);
    if (end == std::string::npos)
      end = envReq.size();
    std::string pair = envReq.substr(start, end - start);
    size_t eq = pair.find('=');
    if (eq != std::string::npos && eq > 0)
      setenv(pair.substr(0, eq).c_str(), pair.substr(eq + 1).c_str(), 1);
    start = end + 1;
  }

  std::vector<std::string> appArgs;
  for (size_t start = 0; start < argsReq.size();)
  {
    size_t end = argsReq.find(' ', start);
    if (end == std::string::npos)
      end = argsReq.size();
    if (end > start)
      appArgs.emplace_back(argsReq.substr(start, end - start));
    start = end + 1;
  }
  for (const std::string& arg : appArgs)
  {
    if (arg.compare(0, 10, "--backend=") == 0)
      backendReq = arg.substr(10);
  }

  evi::Backend backend = evi::parseBackend(backendReq.c_str());
  if (backend == evi::Backend::Default)
    backend = evi::platformDefaultBackend();

  bool headless = (headlessReq == "true" || headlessReq == "1");
  uint32_t vpW = 512, vpH = 512;
  if (!viewportReq.empty())
    sscanf(viewportReq.c_str(), "%ux%u", &vpW, &vpH);

  bool ok = false;
#if defined(EVI_BACKEND_VK)
  evi::VulkanContextOptions xrOptions;
  if (evi_android_xr_vulkan != nullptr &&
      evi_android_xr_vulkan(state->activity, &xrOptions))
  {
    // The window here is the flat panel's surface, sized as a screen.
    if (viewportReq.empty())
    {
      vpW = 1280;
      vpH = 720;
    }
    backend = evi::Backend::Vulkan;
    // The headset shows the frames, so the window's own picture is never
    // read back.
    ok = initVulkanHeadless(state, vpW, vpH, xrOptions, /*readback=*/false);
    headsetHost = ok;
    if (!ok)
      LOGE("vulkan init for the headset failed");
  }
#endif
  if (!ok && headless)
  {
    LOGI(
        "headless mode: backend=%s viewport=%ux%u",
        evi::backendName(backend),
        vpW,
        vpH);
    if (backend == evi::Backend::Vulkan)
    {
#if defined(EVI_BACKEND_VK)
      ok = initVulkanHeadless(state, vpW, vpH);
      if (!ok)
        LOGE("vulkan headless init failed; falling back to GL");
#else
      LOGE("vulkan requested but EVI_BACKEND_VK not compiled in");
#endif
    }
    if (!ok)
    {
      backend = evi::Backend::GL;
      ok = initGLHeadless(state, vpW, vpH);
    }
  }
  else if (!ok)
  {
    if (backend == evi::Backend::Vulkan)
    {
#if defined(EVI_BACKEND_VK)
      LOGI("requested backend: vulkan");
      ok = initVulkan(state);
      if (!ok)
        LOGE("vulkan init failed; falling back to GL");
#else
      LOGE("vulkan requested but EVI_BACKEND_VK not compiled in");
#endif
    }
    if (!ok)
    {
      LOGI("using backend: gl");
      backend = evi::Backend::GL;
      ok = initGL(state);
    }
  }
  if (!ok)
  {
    LOGE("all backends failed to initialize");
    return;
  }

  state->headless = headless;
  // Android sets no TMPDIR, so apps writing scratch files have nowhere to.
  setenv("TMPDIR", state->activity->internalDataPath, 0);
  state->app = evi_make_app();

  // Extract anything in assets/ to internalDataPath so the app can read
  // via normal stdio (std::ifstream). Honour the `riv` intent extra when
  // set, otherwise show the first bundled .riv, as a launcher start does.
  std::vector<std::string> extracted;
  std::string rivPath = extractAssets(
      state->activity,
      rivReq.c_str(),
      extracted);
  std::vector<std::string> argStrings;
  std::vector<const char*> argv;
  if (!rivPath.empty())
  {
    argStrings.emplace_back("--riv=" + rivPath);
    LOGI("default --riv=%s", rivPath.c_str());
  }
  if (headless)
  {
    argStrings.emplace_back("--headless");
    // Write frames to internalDataPath so they can be adb-pulled.
    argStrings.emplace_back(
        std::string("--out-dir=") + state->activity->internalDataPath);
    if (!framesReq.empty())
      argStrings.emplace_back("--frames=" + framesReq);
    if (!viewportReq.empty())
      argStrings.emplace_back("--viewport=" + viewportReq);
  }
  argStrings.insert(argStrings.end(), appArgs.begin(), appArgs.end());
  for (auto& s : argStrings)
    argv.push_back(s.c_str());
  if (!state->app->onArgs(rive::Span<const char*>(argv.data(), argv.size())))
  {
    LOGE("App rejected arguments");
    return;
  }

  if (!loadResourcesSync(state->app.get()))
  {
    LOGE("Failed to load resources");
    return;
  }

  state->app->onCreate(state->gc.get(), state->window.get());
  state->running = true;
  LOGI("Graphics initialized");
}

static void destroyGraphics(ActivityState* state)
{
  if (state->app)
  {
    state->app->onDestroy();
    state->app.reset();
  }
  evi::android::setHandlesBack(false);
  state->window.reset();
  state->gc.reset();
  eglTeardown(state->egl);
  state->running = false;
  state->pendingInput.clear();
  evi::android::forgetGamepads();
}

// The surface goes each time the app leaves the screen (home, the app
// switcher, the screen turning off) while the activity, and so the app,
// lives on. On GL only the surface is rebuilt, as on iOS: the context, and
// everything the app made on it, carries over. Vulkan still rebuilds the
// whole app: an app can present from a thread of its own (rive_player's
// threaded replay), and frames it has queued can't yet be held while there
// is no surface.
static bool keepsApp(ActivityState* state)
{
  if (!state->running)
    return false;
#if defined(EVI_BACKEND_VK)
  if (state->gc->backend() == evi::Backend::Vulkan)
    return false;
#endif
  return true;
}

// A headless run never drew to the surface.
static void detachWindow(ActivityState* state)
{
  if (!state->headless)
    eglDetach(state->egl);
}

static void attachWindow(ActivityState* state)
{
  if (state->headless)
    return;
  eglAttach(state->egl, state->nativeWindow);
  static_cast<evi::GLGraphicsContext*>(state->gc.get())
      ->setEGLSurface(
          state->window.get(),
          state->egl.surface,
          state->nativeWindow);
}

// --------------------------------------------------------------------------
// Render thread
// --------------------------------------------------------------------------
static void* renderThreadFunc(void* arg)
{
  auto* state = static_cast<ActivityState*>(arg);
  struct timespec lastTime;
  clock_gettime(CLOCK_MONOTONIC, &lastTime);
  // Idle and rebuilt frames start from zero elapsed rather than the pause.
  bool clockFresh = false;
  double sincePadPoll = 0;

  while (true)
  {
    pthread_mutex_lock(&state->mutex);
    if (state->requestDestroy)
    {
      destroyGraphics(state);
      state->requestDestroy = false;
      pthread_cond_signal(&state->cond);
      pthread_mutex_unlock(&state->mutex);
      // The gamepad poll attached this thread to the VM.
      state->activity->vm->DetachCurrentThread();
      break;
    }
    // A start that failed tries again from scratch with the next window.
    if (state->requestTeardown)
    {
      if (keepsApp(state))
        detachWindow(state);
      else
        destroyGraphics(state);
      state->requestTeardown = false;
      pthread_cond_signal(&state->cond);
    }
    if (state->requestInit && state->nativeWindow)
    {
      if (state->running)
        attachWindow(state);
      else
        initGraphics(state);
      state->requestInit = false;
      pthread_cond_signal(&state->cond);
    }
    // A headset's compositor shows the app whether or not its window has
    // the focus.
    bool canRender = state->running && state->hasWindow &&
                     (state->hasFocus || headsetHost);
    pthread_mutex_unlock(&state->mutex);

    if (!canRender)
    {
      clockFresh = false;
      usleep(16000); // ~60fps idle sleep
      continue;
    }

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double elapsed = clockFresh ? (now.tv_sec - lastTime.tv_sec) +
                                      (now.tv_nsec - lastTime.tv_nsec) / 1e9
                                : 0.0;
    clockFresh = true;
    lastTime = now;
    evi::runMainThreadTasks();

    // Headless: drive the app's own frame loop once (rive_runner sees
    // frame==nullptr and runs its own beginFrame/endFrame pairs,
    // emitting PNGs to --out-dir), then idle until destroy.
    if (state->headless)
    {
      if (!state->headlessDone)
      {
        state->app->onDraw(state->window.get(), nullptr, elapsed);
        state->headlessDone = true;
        LOGI(
            "headless render complete; PNGs at %s",
            state->activity->internalDataPath);
      }
      usleep(100000);
      continue;
    }

    std::vector<evi::android::InputRecord> input;
    pthread_mutex_lock(&state->mutex);
    input.swap(state->pendingInput);
    pthread_mutex_unlock(&state->mutex);
    sincePadPoll += elapsed;
    if (sincePadPoll >= 1.0)
    {
      sincePadPoll = 0;
      evi::android::pollGamepadRemovals(state->activity, input);
    }
    evi::android::dispatchInput(
        state->activity,
        state->app.get(),
        state->window.get(),
        input);

    if (state->app->appDrivesFrames())
    {
      state->app->onDraw(state->window.get(), nullptr, elapsed);
      continue;
    }

    auto* frame = state->window->beginFrame();
    if (frame != nullptr)
    {
      state->app->onDraw(state->window.get(), frame, elapsed);
      state->window->endFrame(frame);
    }
  }
  return nullptr;
}

// --------------------------------------------------------------------------
// NativeActivity callbacks
// --------------------------------------------------------------------------
static void onNativeWindowCreated(
    ANativeActivity* activity,
    ANativeWindow* window)
{
  auto* state = static_cast<ActivityState*>(activity->instance);
  pthread_mutex_lock(&state->mutex);
  state->nativeWindow = window;
  state->hasWindow = true;
  state->requestInit = true;
  while (state->requestInit)
    pthread_cond_wait(&state->cond, &state->mutex);
  pthread_mutex_unlock(&state->mutex);
}

static void onNativeWindowDestroyed(
    ANativeActivity* activity,
    ANativeWindow* window)
{
  auto* state = static_cast<ActivityState*>(activity->instance);
  pthread_mutex_lock(&state->mutex);
  state->hasWindow = false;
  state->nativeWindow = nullptr;
  // Nothing may name the window once this returns.
  state->requestTeardown = true;
  while (state->requestTeardown)
    pthread_cond_wait(&state->cond, &state->mutex);
  pthread_mutex_unlock(&state->mutex);
}

static void onWindowFocusChanged(ANativeActivity* activity, int hasFocus)
{
  auto* state = static_cast<ActivityState*>(activity->instance);
  pthread_mutex_lock(&state->mutex);
  state->hasFocus = (hasFocus != 0);
  pthread_mutex_unlock(&state->mutex);

  evi::holdAudio(hasFocus == 0);
  if (state->app)
  {
    state->app->onLifecycle(
        hasFocus ? evi::LifecycleEvent::Resume : evi::LifecycleEvent::Suspend);
  }
}

// Runs on the activity thread; events are translated here and handed to the
// render thread, which owns the app.
static int onInputEvent(int fd, int events, void* data)
{
  auto* state = static_cast<ActivityState*>(data);
  std::vector<evi::android::InputRecord> records;
  AInputEvent* event = nullptr;
  while (state->inputQueue != nullptr &&
         AInputQueue_getEvent(state->inputQueue, &event) >= 0)
  {
    if (AInputQueue_preDispatchEvent(state->inputQueue, event))
      continue;
    bool handled = evi::android::translateInputEvent(
        state->activity,
        event,
        records);
    AInputQueue_finishEvent(state->inputQueue, event, handled ? 1 : 0);
  }
  if (!records.empty())
  {
    pthread_mutex_lock(&state->mutex);
    state->pendingInput.insert(
        state->pendingInput.end(),
        records.begin(),
        records.end());
    pthread_mutex_unlock(&state->mutex);
  }
  return 1;
}

static void onInputQueueCreated(ANativeActivity* activity, AInputQueue* queue)
{
  auto* state = static_cast<ActivityState*>(activity->instance);
  state->inputQueue = queue;
  ALooper* looper = ALooper_forThread();
  if (looper == nullptr)
    looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
  AInputQueue_attachLooper(queue, looper, 0, onInputEvent, state);
}

static void onInputQueueDestroyed(ANativeActivity* activity, AInputQueue* queue)
{
  auto* state = static_cast<ActivityState*>(activity->instance);
  AInputQueue_detachLooper(queue);
  state->inputQueue = nullptr;
}

static std::atomic<ANativeActivity*> s_activity{nullptr};

static jobject s_backCallback = nullptr;
static jmethodID s_backSetEnabled = nullptr;
static bool s_handlesBack = false;
static bool s_backByCallback = false;

static void JNICALL onBackInvoked(JNIEnv*, jclass)
{
  ANativeActivity* activity = s_activity.load();
  if (activity == nullptr)
    return;
  auto* state = static_cast<ActivityState*>(activity->instance);
  pthread_mutex_lock(&state->mutex);
  state->pendingInput.push_back(
      evi::android::InputRecord{evi::android::InputRecord::Kind::back});
  pthread_mutex_unlock(&state->mutex);
}

static int targetSdkVersion(ANativeActivity* activity)
{
  JNIEnv* env = activity->env;
  jobject info = env->CallObjectMethod(
      activity->clazz,
      env->GetMethodID(
          env->GetObjectClass(activity->clazz),
          "getApplicationInfo",
          "()Landroid/content/pm/ApplicationInfo;"));
  return env->GetIntField(
      info,
      env->GetFieldID(env->GetObjectClass(info), "targetSdkVersion", "I"));
}

// Classes in the APK only load through the activity's class loader. Null,
// with an error logged, when the APK doesn't carry the class.
jclass evi::android::loadClassFromApk(
    ANativeActivity* activity,
    JNIEnv* env,
    const char* name)
{
  jclass activityClass = env->GetObjectClass(activity->clazz);
  jobject loader = env->CallObjectMethod(
      activity->clazz,
      env->GetMethodID(
          activityClass,
          "getClassLoader",
          "()Ljava/lang/ClassLoader;"));
  jclass loaderClass = env->FindClass("java/lang/ClassLoader");
  auto cls = static_cast<jclass>(env->CallObjectMethod(
      loader,
      env->GetMethodID(
          loaderClass,
          "loadClass",
          "(Ljava/lang/String;)Ljava/lang/Class;"),
      env->NewStringUTF(name)));
  if (env->ExceptionCheck())
  {
    env->ExceptionClear();
    LOGE("%s is missing from the APK", name);
    return nullptr;
  }
  return cls;
}

static void createBackCallback(ANativeActivity* activity)
{
  // Android 16 sends back to the callback instead of as a key, but only to
  // apps that target it.
  constexpr int kAndroid16 = 36;
  if (activity->sdkVersion < kAndroid16 ||
      targetSdkVersion(activity) < kAndroid16)
    return;
  JNIEnv* env = activity->env;
  jclass cls = evi::android::loadClassFromApk(
      activity,
      env,
      "app.rive.evi.BackCallback");
  if (cls == nullptr)
  {
    return;
  }
  JNINativeMethod natives[] = {
      {"onBack", "()V", reinterpret_cast<void*>(onBackInvoked)}};
  env->RegisterNatives(cls, natives, 1);
  jobject callback = env->NewObject(
      cls,
      env->GetMethodID(cls, "<init>", "(Landroid/app/Activity;)V"),
      activity->clazz);
  s_backCallback = env->NewGlobalRef(callback);
  s_backSetEnabled = env->GetMethodID(cls, "setEnabled", "(Z)V");
  s_backByCallback = true;
}

namespace evi::android
{
void setHandlesBack(bool handles)
{
  if (handles == s_handlesBack)
    return;
  s_handlesBack = handles;
  ANativeActivity* activity = s_activity.load();
  JNIEnv* env = nullptr;
  if (activity == nullptr || s_backCallback == nullptr ||
      activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK)
    return;
  env->CallVoidMethod(s_backCallback, s_backSetEnabled, handles);
}

void releaseSplash()
{
  ANativeActivity* activity = s_activity.load();
  JNIEnv* env = nullptr;
  if (activity == nullptr ||
      activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK)
    return;
  env->CallVoidMethod(
      activity->clazz,
      env->GetMethodID(
          env->GetObjectClass(activity->clazz),
          "releaseSplash",
          "()V"));
}

bool appHandlesBack() { return s_handlesBack; }

bool backArrivesByCallback() { return s_backByCallback; }
} // namespace evi::android

static void queueLink(ANativeActivity* activity, JNIEnv* env, jstring link)
{
  auto* state = static_cast<ActivityState*>(activity->instance);
  evi::android::InputRecord record{evi::android::InputRecord::Kind::link};
  const char* utf8 = env->GetStringUTFChars(link, nullptr);
  record.text = utf8;
  env->ReleaseStringUTFChars(link, utf8);
  pthread_mutex_lock(&state->mutex);
  state->pendingInput.push_back(record);
  pthread_mutex_unlock(&state->mutex);
}

static void JNICALL onOpenLinkSent(JNIEnv* env, jclass, jstring link)
{
  ANativeActivity* activity = s_activity.load();
  if (activity == nullptr)
    return;
  queueLink(activity, env, link);
}

// Links reach the app as input: the one it was opened from, then any sent
// to EviActivity while it runs.
static void receiveLinks(ANativeActivity* activity)
{
  JNIEnv* env = activity->env;
  jclass cls = evi::android::loadClassFromApk(
      activity,
      env,
      "app.rive.evi.EviActivity");
  if (cls != nullptr)
  {
    JNINativeMethod natives[] = {
        {"onOpenLink",
         "(Ljava/lang/String;)V",
         reinterpret_cast<void*>(onOpenLinkSent)}};
    env->RegisterNatives(cls, natives, 1);
  }
  jobject intent = env->CallObjectMethod(
      activity->clazz,
      env->GetMethodID(
          env->GetObjectClass(activity->clazz),
          "getIntent",
          "()Landroid/content/Intent;"));
  auto link = static_cast<jstring>(env->CallObjectMethod(
      intent,
      env->GetMethodID(
          env->GetObjectClass(intent),
          "getDataString",
          "()Ljava/lang/String;")));
  if (link != nullptr)
    queueLink(activity, env, link);
}

static jobject s_onScreenKeyboard = nullptr;
static jmethodID s_onScreenKeyboardSetVisible = nullptr;

static void createOnScreenKeyboard(ANativeActivity* activity)
{
  JNIEnv* env = activity->env;
  jclass cls = evi::android::loadClassFromApk(
      activity,
      env,
      "app.rive.evi.OnScreenKeyboard");
  jobject keyboard = env->NewObject(
      cls,
      env->GetMethodID(cls, "<init>", "(Landroid/app/Activity;)V"),
      activity->clazz);
  s_onScreenKeyboard = env->NewGlobalRef(keyboard);
  s_onScreenKeyboardSetVisible = env->GetMethodID(cls, "setVisible", "(Z)V");
}

static void hideSystemBars(ANativeActivity* activity)
{
  JNIEnv* env = activity->env;
  jclass cls = evi::android::loadClassFromApk(
      activity,
      env,
      "app.rive.evi.SystemBars");
  env->CallStaticVoidMethod(
      cls,
      env->GetStaticMethodID(cls, "keepHidden", "(Landroid/app/Activity;)V"),
      activity->clazz);
}

void evi::setOnScreenKeyboardVisible(bool visible)
{
  JNIEnv* env = nullptr;
  s_activity.load()->vm->AttachCurrentThread(&env, nullptr);
  env->CallVoidMethod(
      s_onScreenKeyboard,
      s_onScreenKeyboardSetVisible,
      visible);
}

static void onDestroy(ANativeActivity* activity)
{
  auto* state = static_cast<ActivityState*>(activity->instance);
  pthread_mutex_lock(&state->mutex);
  state->requestDestroy = true;
  while (state->requestDestroy)
    pthread_cond_wait(&state->cond, &state->mutex);
  pthread_mutex_unlock(&state->mutex);

  pthread_join(state->renderThread, nullptr);
  s_activity.store(nullptr);
  activity->env->DeleteGlobalRef(s_backCallback);
  s_backCallback = nullptr;
  activity->env->DeleteGlobalRef(s_onScreenKeyboard);
  s_onScreenKeyboard = nullptr;
  pthread_mutex_destroy(&state->mutex);
  pthread_cond_destroy(&state->cond);
  delete state;
}

// --------------------------------------------------------------------------
// Entry point
// --------------------------------------------------------------------------
// The runtime reports through stdio, which Android discards; a pipe thread
// forwards both streams to logcat so those reports reach adb.
static void* stdioForwardThread(void* arg)
{
  int fd = (int)(intptr_t)arg;
  FILE* in = fdopen(fd, "r");
  if (in == nullptr)
    return nullptr;
  char line[1024];
  while (fgets(line, sizeof(line), in) != nullptr)
  {
    size_t len = strlen(line);
    if (len > 0 && line[len - 1] == '\n')
      line[len - 1] = '\0';
    __android_log_print(ANDROID_LOG_INFO, "evi-stdio", "%s", line);
  }
  fclose(in);
  return nullptr;
}

void forwardStdioToLogcat()
{
  static bool forwarded = false;
  if (forwarded)
    return;
  forwarded = true;
  int fds[2];
  if (pipe(fds) != 0)
    return;
  // A pipe nobody drains would block every later print, so only redirect
  // once the reader is running.
  pthread_t thread;
  if (pthread_create(
          &thread,
          nullptr,
          stdioForwardThread,
          (void*)(intptr_t)fds[0]) != 0)
  {
    close(fds[0]);
    close(fds[1]);
    return;
  }
  pthread_detach(thread);
  setvbuf(stdout, nullptr, _IOLBF, 0);
  setvbuf(stderr, nullptr, _IONBF, 0);
  dup2(fds[1], STDOUT_FILENO);
  dup2(fds[1], STDERR_FILENO);
  close(fds[1]);
}

namespace evi::android
{
ANativeActivity* activity() { return s_activity.load(); }
} // namespace evi::android

void ANativeActivity_onCreate(
    ANativeActivity* activity,
    void* savedState,
    size_t savedStateSize)
{
  forwardStdioToLogcat();
  LOGI("ANativeActivity_onCreate");
  s_activity.store(activity);
  createBackCallback(activity);
  createOnScreenKeyboard(activity);
  if (hasAsset(activity, "evi_hide_system_bars"))
    hideSystemBars(activity);

  auto* state = new ActivityState();
  state->activity = activity;
  state->windowOps.readDensity(activity);
  activity->instance = state;
  receiveLinks(activity);

  activity->callbacks->onNativeWindowCreated = onNativeWindowCreated;
  activity->callbacks->onNativeWindowDestroyed = onNativeWindowDestroyed;
  activity->callbacks->onWindowFocusChanged = onWindowFocusChanged;
  activity->callbacks->onInputQueueCreated = onInputQueueCreated;
  activity->callbacks->onInputQueueDestroyed = onInputQueueDestroyed;
  activity->callbacks->onDestroy = onDestroy;

  pthread_create(&state->renderThread, nullptr, renderThreadFunc, state);
}

#endif // EVI_PLATFORM_ANDROID && !TESTING
