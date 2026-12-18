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
  `rive <dir> --publish`.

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

This writes `out/rive_xr.spk`, signed with a developer key it makes once at
`out/dev_key.pem`. The file ships inside the package as `rive_xr.riv`, beside
the library, which is where the player looks for it. Set `RIVE_XR_FILE` on the
device to load another.

### Scripts compiled ahead of time

By default the player interprets a file's scripts. To ship them compiled as
well:

```bash
SPECS_NDK=~/specsndk ./package.sh --aot path/to/file.riv
```

This writes `out/rive_xr_aot.spk`, with a `.aot` file per script module
beside the `.riv`. It needs the `rive` CLI, from `RIVE_CLI` or the `PATH`,
and its `wamrc` (see `RIVE_WAMRC`). The player's log says which it runs:
`script tier: aot` or `script tier: interp`. Compiled code has to be mapped
as executable memory, which we have not yet seen the glasses allow; if they
refuse, the player falls back to interpreting.

The script prints the permissions it embedded in the library. Each one has to
be listed in `spk/manifest.json` too, or the device refuses the package.
`FOUND_TRACKERS` is what gives the player hand tracking.

## Install and run

```bash
adb push out/rive_xr.spk /tmp/
adb shell 'pkg install --filePath /tmp/rive_xr.spk'
adb shell 'app --appType OPENXR --appId app.rive.xr.debug start'
adb shell 'journalctl -b --no-pager | grep rive-xr'
```

## Where the code is

- `packages/runtime/src/xr/openxr_session.cpp`: the OpenXR session, shared
  with the Quest player.
- `packages/rive-cli/rive_xr_player/src/specs_main.cpp`: `start_xr` and
  `stop_xr`.
- `packages/rive-cli/rive_player`: the player itself.

## Not yet checked on the glasses

We build and sign the package but have not run it on a device. Things to look
at first:

- The log line `swapchain formats`. We ask for an sRGB swapchain that we write
  through a plain view. If the runtime refuses that, nothing shows.
- Colors, since the display is additive: black is transparent.
- A file that draws both eyes in one pass (multiview).
- Stopping and starting again.
