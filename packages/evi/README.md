# evi

Cross-platform host layer that boots a Rive renderer + Lua/Ore scripting VM on
macOS, iOS, Android, Linux, Windows and Web. Every target shares
one `App` virtual, one `GraphicsContext` backend, and one asset-bundling
workflow.

## Layout

- [include/evi/](include/evi/) — public headers (`App`, `Window`, `GraphicsContext`, `Resource`, `FontResource`).
- [src/backend/](src/backend/) — `metal`, `gl`, `vulkan`, `d3d11`, `d3d12` graphics-context implementations.
- [src/platform/](src/platform/) — `macos`, `ios`, `android`, `linux`, `windows`, `web` main files (CADisplayLink / NativeActivity / requestAnimationFrame / etc.).
- [src/resource.cpp](src/resource.cpp) — `loadResourcesSync` implementation of the Resource abstraction.
- [apps/](apps/) — example apps that link evi (notably `rive_runner`).
- [bin/evi](bin/evi) — build + run CLI. Run from inside an app directory (one with `evi.yml`).

## Quick start

From an app directory (e.g. [apps/rive_runner/](apps/rive_runner/)):

```sh
# macOS interactive
../../bin/evi macos run

# iOS device, pass any .riv
EVI_IOS_DEVICE=iPad ../../bin/evi --riv=/path/to/foo.riv ios run

# Android (needs adb + Android SDK)
../../bin/evi --riv=/path/to/foo.riv android run

# Web (stages to out/wasm_debug/web/)
../../bin/evi wasm run
```

`../../bin/evi` is deliberate — the CLI anchors off your cwd (`$APP_DIR`).
Aliasing `evi` globally is fine too as long as the alias doesn't shadow a
different checkout.

## CLI flags

Command-line positional tokens select the target and action:

| Token       | Meaning                                     |
|-------------|---------------------------------------------|
| `macos`     | macOS build (default if omitted)            |
| `ios`       | iOS device (universal)                      |
| `simulator` | iOS simulator                               |
| `android`   | Android, 64 and 32 bit ARM; `EVI_ANDROID_ARCHS=arm64` or `arm` builds one alone |
| `wasm`      | Emscripten / web                            |
| `run`       | Build, then install + launch                |
| `package`   | Build with no device: an APK on Android; an archive and App Store `.ipa` on iOS (`out/ios/build/ipa/`) |
| `bundle`    | Android: build an `.aab` for Google Play (`out/android_apk/`), signed with `EVI_ANDROID_KEYSTORE` if set |
| `xcode`     | Generate + open `.xcodeproj`                |
| `test`      | Build + run the test binary                 |
| `clean`     | Wipe premake caches                         |
| `release`   | Switch `CONFIG=release`                     |
| `lldb`      | Prefix the run command with `lldb`          |
| `verbose`   | Show pushd/popd                             |
| `compdb`    | Generate `compile_commands.json`            |

Anything of the form `--<option>` that isn't listed below is forwarded to
premake / the underlying Rive build (`--with_rive_test_signature`,
`--with_vulkan`, etc.).

### Asset flags

The app's `resources/` directory (if present) is always staged into the
bundle. Additional assets can be supplied on the command line:

| Flag              | Behaviour                                                                                           |
|-------------------|-----------------------------------------------------------------------------------------------------|
| `--asset=<path>`  | Stage one file or one directory into the bundle. Repeatable. Directories preserve their top-level name (`--asset=./fonts/inter.ttf` → `fonts/inter.ttf`). |
| `--riv=<path>`    | Sugar for `--asset=<path>` plus `--riv=<basename>` prepended to the app launch args.                |

The evi script stages everything into one per-target directory
(`out/ios/assets/`, `out/android_apk/assets/`, `out/wasm_*/web/resources/`)
and the platform layer makes it available to the app via
`loadResourcesSync` (see "Resource abstraction" below). On desktop
(`macos` / `linux`), `--riv=<host-path>` is forwarded verbatim to the
binary — no bundling needed.

Examples:

```sh
# Single .riv plus a fonts directory, iOS
EVI_IOS_DEVICE=iPad ../../bin/evi --riv=~/Downloads/dusty.riv --asset=./fonts ios run

# Multiple individual files
../../bin/evi --asset=bg.png --asset=overlay.svg --asset=./localization macos run

# Desktop: the --riv path is just passed to the binary
../../bin/evi --riv=/tmp/foo.riv macos run
```

### Environment variables

| Variable                     | Meaning                                                                                      |
|------------------------------|----------------------------------------------------------------------------------------------|
| `EVI_IOS_DEVICE`             | UUID (from `xcrun devicectl list devices`) **or** a name substring (case-insensitive, e.g. `iPad`, `Luigi's iPhone`). Unset picks the first connected device. |
| `EVI_IOS_SIGNING_IDENTITY`   | Team ID for `DEVELOPMENT_TEAM`. Defaults to the first keychain codesigning identity.         |
| `EVI_APP_BUILD`              | Build number stores compare (positive integer up to 2,100,000,000): Android `versionCode`, iOS `CFBundleVersion`. Each store upload needs a higher one, so release tooling sets it (a CI run number, say). Unset, Android keeps the manifest's `versionCode` and iOS uses `EVI_APP_VERSION`. |
| `EVI_IOS_PROVISIONING_PROFILE` | An App Store `.mobileprovision`. `ios package` then signs manually with it and the Apple Distribution certificate in the keychain (CI). Unset, Xcode signs automatically. |
| `EVI_ASC_KEY_PATH`, `EVI_ASC_KEY_ID`, `EVI_ASC_KEY_ISSUER_ID` | App Store Connect API key for automatic signing (`ios run` and `ios package`) on a machine with no Apple account signed into Xcode. Also what registers an app id with capabilities from `ios/App.entitlements` there. |
| `EVI_IOS_UPLOAD`             | Set, `ios package` uploads the build to App Store Connect, for TestFlight, instead of exporting an `.ipa`. The app must already exist there. |
| `EVI_IOS_PLIST`              | A plist whose keys win over every other Info.plist: `EVI_IOS_APP_FILES`' `Info.plist`, then the app's `ios/Info.plist`, then evi's generated one. |
| `EVI_IOS_APP_FILES`          | A folder laid over the app's `ios/` folder: sources, `Assets.xcassets`, `PrivacyInfo.xcprivacy` and `App.entitlements` replace or join the app's, and its `Info.plist` is merged. rive-cli passes a project's `ios/` folder this way. |
| `EVI_IOS_ADD_ENTITLEMENTS`   | Entitlement keys, space separated, set to true on top of the app's `App.entitlements`. rive-cli adds `com.apple.developer.kernel.extended-virtual-addressing` for `--hardware-bounds`. |
| `EVI_PREBUILT`               | Set, skips building the libraries, which already sit in the out dir. The iOS player kit a released rive-cli fetches runs this way. |
| `EVI_IOS_ICON`               | A 1024x1024 PNG with no transparency, the iOS app icon in place of the one in the app's `ios/Assets.xcassets`. |
| `EVI_ANDROID_LIBS` | A folder of more libraries for the app, one subfolder per ABI (`arm64-v8a`, `armeabi-v7a`). |
| `EVI_ANDROID_KEYSTORE`, `EVI_ANDROID_KEYSTORE_PASSWORD` | The app's keystore and its password. Signs the APK and the `.aab` (Play's upload key). Unset, the APK gets a debug key and the `.aab` stays unsigned. |
| `EVI_ANDROID_KEY_ALIAS`, `EVI_ANDROID_KEY_PASSWORD` | The key in that keystore (default: its first) and the key's password (default: the keystore's). |
| `EVI_APP_ARGS`               | Space-separated args forwarded to the app launch (iOS `devicectl process launch`).           |
| `VERBOSE`                    | Not an env var — pass `verbose` as a CLI token.                                              |

## Integrated title bar (macOS)

`WindowDesc::titleBar` (or `Window::setTitleBar` after creation, which is
what a host that reads its settings after the window opens uses) selects how
the OS title bar relates to the content:

| `TitleBarStyle` | Window |
|---|---|
| `Standard` (default) | A separate title bar strip above the content. |
| `Integrated` | The content spans the whole window and draws under the native close/minimize/zoom controls; the title text is hidden. macOS only, other platforms keep `Standard`. |

The controls stay the real AppKit buttons, so hover, VoiceOver and full screen
are the system's. `TitleBarDesc::controlsX`/`controlsY` place them in points
from the window's top-left corner; negative keeps the stock placement. AppKit
has no supported API for this, so evi moves the buttons (from
`standardWindowButton:`) and re-applies after every layout AppKit does; a `y`
deeper than the stock strip grows the strip so the buttons stay inside it.

Three things the app needs in return:

- `Window::chrome()` reports the native chrome overlapping the content, in
  the same points pointer events use: the title bar strip's height and the
  controls' rectangle. Everything is zero under `Standard`, in full screen
  (the controls hide) and on other platforms. Re-read it from `onResize`,
  which also fires on full-screen transitions.
- `App::onWindowDragHitTest` is asked on each primary press before
  `onPointerDown`. Return `true` to hand the press to the OS as a window
  drag (a double click there zooms); the app then sees no down/move/up for
  it. Answer for your own drag regions and say no over anything interactive,
  since a drag swallows the press. The content view never lets AppKit start a
  drag on its own, so a button drawn in the header keeps its click.
- Pointer coordinates and `Window::width()/height()` cover the full window,
  strip included, so layout needs no offset: content that must stay clear of
  the controls insets itself by `chrome()`.

The Rive CLI's `rive.yaml` `window` block is the reference host, and
`packages/rive-cli/samples/integrated_titlebar` a runnable example.
[examples/titlebar_smoke](examples/titlebar_smoke) is the evi-level one: it
drives a live window through the style switch, a resize and full screen,
checks the chrome against AppKit and captures the window at each stage. It
builds as `evi_titlebar_smoke` from `packages/rive-cli/build.sh` (the
standalone `bin/evi` app build predates the core sources it needs).

## Keyboard input

Every platform reports keys through `App::onKeyDown`/`onKeyUp` and typed text
through `App::onTextInput`. On Android and iOS that covers both a hardware
keyboard and the on-screen one, which the app opens while a text field has
focus:

```cpp
#include "evi/on_screen_keyboard.hpp"

evi::setOnScreenKeyboardVisible(true);   // a text field took focus
evi::setOnScreenKeyboardVisible(false);  // it lost focus
```

It does nothing on desktop and web. The on-screen keyboard sends Backspace
and Enter as key presses and everything else as text, with no
autocapitalisation, autocorrection or suggestions.

On macOS typed text goes through the system's input methods, so the emoji
picker (Ctrl+Cmd+Space or the Globe key), dead keys and Chinese, Japanese or
Korean input reach `onTextInput` once they commit. While one composes,
`App::onTextComposition` hands over its text for the app to draw at its
caret, and the keys pressed meanwhile go to the input method instead of
`onKeyDown`. `App::textInputRect` says where the caret is, so the picker
and candidate windows open beside it. Other platforms send commits only.

## Backend and render mode

`--backend=` picks the GPU backend; without it evi asks
`App::preferredBackend()` after `onArgs`, so an app can choose from its own
settings, keeping to what `isBackendBuilt` allows. How the Rive renderer
fills paths can change from one frame to the next:

```cpp
// default, atomics, clockwise, msaa or inkbleed; see evi/backend.hpp.
graphics()->setRenderMode(evi::RenderMode::Inkbleed);
```

Inkbleed draws without multisampling, fills every path clockwise and
antialiases edges by bleeding them half a pixel out. A mode the GPU cannot
do falls back to one it can; Metal has no clockwise mode, so `clockwise`
draws as the default there. Deferred frames replay in the mode they were
recorded in.

## Frames on demand

By default every window gets a frame every display refresh. An app that only
changes in response to input, such as an editor, can answer
`App::needsFrame(window)` instead: returning false skips that window's frame
outright, with no drawable acquired and no `onDraw`, and the window keeps
what it shows. While no window wants a frame the loop sleeps in the OS event
wait until input arrives, `App::idleTimeout()` passes, or another thread
posts work:

```cpp
#include "evi/main_thread.hpp"

// From any thread; runs on the UI thread at the start of the next tick.
evi::postToMainThread([this]() { m_dirty = true; });
```

Honored on macOS, Windows and Linux (X11 and Wayland). iOS, Android and the
web draw every frame and run posted work each tick. Gamepads are polled only
while the loop is awake.

## Resource abstraction

Apps declare load-time resources by subclassing `evi::Resource` (or using the
built-in `evi::FontResource`) and giving a relative path. The constructor
auto-registers; every platform main calls `loadResourcesSync(app)` before
`App::onCreate`.

```cpp
// In your app's static init:
evi::FontResource kInter{"fonts/inter.ttf"};
// ...

void MyApp::onCreate(evi::GraphicsContext* gc, evi::Window* w) {
    auto font = kInter.font(); // already loaded
}
```

At runtime `loadResourcesSync` reads `resources/<path>`:
- **macOS / Linux / Windows**: direct filesystem.
- **Android**: `main_android.cpp` extracts the APK `assets/` tree into
  `internalDataPath` at startup, so the same `fopen` works.
- **iOS**: currently also uses `fopen` — relies on cwd being bundle root.
  Moving it to `NSBundle pathForResource:` is a known follow-up.
- **Web**: the sync-fopen loader is not yet wired under Emscripten MEMFS.
  Files are staged alongside the wasm but an async-fetch variant of
  `loadResourcesSync` is still TODO.

## Platform status

| Target    | Build   | Windowed run | Headless run | Assets staged          | Notes                                          |
|-----------|---------|--------------|--------------|------------------------|------------------------------------------------|
| macOS     | ✅      | ✅           | ✅           | n/a (direct fs)        | Metal backend                                  |
| iOS       | ✅      | ✅           | ✅           | `out/ios/assets/`      | Requires Apple Development cert in keychain     |
| Android   | ✅      | ✅           | ✅           | APK `assets/`          | GL; optional Vulkan with `--with_vulkan`       |
| Linux     | ✅      | ✅           | ✅           | n/a                    | GL; optional Vulkan; Wayland or X11 (`EVI_X11=1` forces X11); clipboard, cursor, evdev gamepads |
| Windows   | ✅      | ✅           | ✅           | n/a                    | D3D11 + D3D12                                  |
| Web       | ✅      | ✅           | ❌           | `out/wasm_*/web/`      | WebGL2 on `#canvas`; no threads, so no deferred replay; `loadResourcesSync` still unwired under MEMFS |

On Linux and Windows a debug rive-cli build also produces `evi_smoke`, a
clear-only window that quits after `--frames=N`. It is the quickest check that
the display path works on a machine. `examples/window_smoke` has tests that
drag files onto it: `drag_test.py` runs in CI, on X11 and Wayland, and
`drag_test.ps1` by hand, as it moves the real mouse.

## Evi app manifest (`evi.yml`)

Every app directory needs `evi.yml` at the root. Minimal example:

```yaml
id: app.example.my_app
title: My App
version: "1.0"
```

Fields feed `EVI_APP_ID`, `EVI_APP_TITLE`, `EVI_APP_VERSION` in the script
and downstream into Info.plist / AndroidManifest / Web HTML.

An optional `scripting: luau | wasm | both` picks the app's script VM, as
`--scripting_vm` does; the flag wins when both are given.

### iOS app files (`ios/`)

An app can ship its own iOS files in an `ios/` folder next to `evi.yml`. All
are optional, and an app without them builds as before.

| File                              | Effect                                                                                                   |
|-----------------------------------|----------------------------------------------------------------------------------------------------------|
| `ios/Assets.xcassets`             | Compiled into the app. An `AppIcon.appiconset` in it becomes the app icon (a single 1024 px image works). |
| `ios/PrivacyInfo.xcprivacy`       | Bundled as the app's privacy manifest.                                                                   |
| `ios/Info.plist`                  | Keys merged over the generated Info.plist; the app's win. Use it for `ITSAppUsesNonExemptEncryption`, orientations, `UILaunchScreen` (which replaces the generated empty launch storyboard) and so on. |
| `ios/App.entitlements`            | The app's entitlements (`CODE_SIGN_ENTITLEMENTS`), such as `com.apple.developer.game-center`. Automatic signing adds the capabilities to the app's profile. |
| `ios/*.m`, `*.mm`, `*.swift`, …   | Compiled into the app target beside `main_ios.mm`, Swift as 5.0. Module imports link their frameworks, so `@import GameKit;` or `import GameKit` needs no list. |

Every other file in the folder joins the target too, so keep sources for the icon and the like elsewhere.

## Tests

```sh
# macOS only; Catch2-based
../../bin/evi macos test
```

## Troubleshooting

- **"premake5 arguments for current build do not match previous arguments"** —
  the ninja cache disagrees with the flags you passed. Run
  `../../bin/evi clean`, or add the missing `--with_*` flag this time.
- **iOS "Unable to log in with account / No profiles for app.example..."** —
  Xcode's keychain is missing an "Apple Development" cert. Fix in
  *Xcode → Settings → Accounts → Manage Certificates → +Apple Development*.
- **iOS magenta window with no geometry** — the app isn't calling
  `Artboard::drawCanvases()` + `GraphicsContext::beginOreFrame/endOreFrame`
  around scripted shader pre-passes. See `apps/rive_runner/rive_runner.cpp`
  for the pattern.
- **`--asset=<dir>` files missing on iOS** — xcodegen resolves source
  `path:` relative to CWD, not the spec file. The evi script handles this
  by `pushd`ing into the spec directory first; if you generate projects by
  hand, `cd out/ios/` before running `xcodegen generate`.
