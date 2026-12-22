# Rive for Specs

Builds the Rive XR player as a package for Snap's Specs glasses. The player
loads a `.riv` and runs its `rive/xr` scripts, drawing through OpenXR.

A Specs package (an SPK) is a signed archive around one shared library,
`pkg.so`. The system loads it and calls `start_xr`, which starts the player on
its own thread, and later `stop_xr`. There is no window and no activity.

## What you need

- The Specs NDK, from
  https://docs.lensstudio.com/develop/specs-ndk/downloads. Unpack it with
  `tar -xJf` and point `SPECS_NDK` at the folder.
- macOS. The NDK's compilers are x86_64 and run under Rosetta on Apple silicon.
- A `.riv` to show. `xr_hands.riv` here is ready to use: axes on the floor, a
  cube ahead, and boxes on each tracked hand and controller. Its source is in
  `packages/rive-cli/examples/xr_hands`. Build your own with
  `rive <dir> --publish`. `packages/rive-cli/examples/xr_basic` is the least
  a scene can be, one cube with no multisampling and no panel, for telling
  what the device costs by itself.

## Build

```bash
SPECS_NDK=~/specsndk ./build.sh          # release, the default
SPECS_NDK=~/specsndk ./build.sh debug    # no optimization, with asserts
```

This writes `out/pkg.so`. The build fails if the library exports anything
besides `start_xr` and `stop_xr`.

## Package

```bash
SPECS_NDK=~/specsndk ./package.sh                  # ships xr_hands.riv
SPECS_NDK=~/specsndk ./package.sh path/to/file.riv
```

This writes `out/<name>.spk`, named after the file and with a package id of
its own, as `app.rive.xr.xrhands`, so several install side by side. It is
signed with a developer key it makes once at `out/dev_key.pem`. The file ships inside the package as `rive_xr.riv`, beside
the library, which is where the player looks for it. Set `RIVE_XR_FILE` on the
device to load another.

### Scripts compiled ahead of time

By default the player interprets a file's scripts. To ship them compiled as
well:

```bash
SPECS_NDK=~/specsndk ./package.sh --aot path/to/file.riv
```

This writes `out/<name>_aot.spk`, with a `.aot` file per script module
beside the `.riv`. It needs the `rive` CLI, from `RIVE_CLI` or the `PATH`,
and its `wamrc` (see `RIVE_WAMRC`). The player's log says which it runs:
`script tier: aot` or `script tier: interp`. Should a device refuse the
compiled code, the player falls back to interpreting.

### Drawing on a second thread

The player records and draws a frame on one thread. It can draw on a thread
of its own while the next frame records, as it does on other headsets, but
the glasses do not show those frames yet. To package a file that way, for
finding out why:

```bash
SPECS_NDK=~/specsndk ./package.sh --threaded path/to/file.riv
```

This writes `out/<name>_threaded.spk`. The player's log says which it runs:
`deferred replay: threaded` or `deferred replay: inline`.

### Plain images

The player draws into sRGB images, which keeps its colors right. The glasses
composite `R8G8B8A8_UNORM` images faster for now, at the cost of washed out
colors. To package a file that uses those, for measuring:

```bash
SPECS_NDK=~/specsndk ./package.sh --unorm path/to/file.riv
```

This writes `out/<name>_unorm.spk`.

The script prints the permissions it embedded in the library. Each one has to
be listed in `spk/manifest.json` too, or the device refuses the package.
`FOUND_TRACKERS` is what gives the player hand tracking.

## Install and run

```bash
adb push out/xr_hands.spk /tmp/
adb shell 'pkg install --filePath /tmp/xr_hands.spk'
adb shell 'app --appType OPENXR --appId app.rive.xr.xrhands.debug start'
adb shell 'journalctl -b --no-pager | grep rive-xr'
```

## Where the code is

- `packages/runtime/src/xr/openxr_session.cpp`: the OpenXR session, shared
  with the Quest player.
- `packages/rive-cli/rive_xr_player/src/specs_main.cpp`: `start_xr` and
  `stop_xr`.
- `packages/rive-cli/rive_player`: the player itself.

## Reading the frame rate

Every few seconds the player logs a line such as

    rive-xr: frame time mean 0.87 ms, worst 1.33 ms, of 13.89 ms; waited 12.79 ms; 72.0 fps

The frame time is ours, from the runtime letting a frame start to our
handing it back. The wait is how long the runtime held us before that. A low
rate with short frames and long waits is the runtime holding us back, as it
does when the GPU has not finished the frame before.

## On the glasses

Snap has run these packages on Specs, scripts compiled ahead of time
included. What is still open:

- Scenes heavier than `xr_basic` run below the display's rate. The log line
  above is for finding out why.
- A file that draws both eyes in one pass (multiview) has not been tried.
- Nor has stopping and starting again.
