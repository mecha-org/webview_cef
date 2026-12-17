# Patched CEF for Linux arm64

On Linux arm64 (eLinux, e.g. i.MX8MP with the etnaviv GPU) the plugin uses a
build of CEF 152.0.6 with the patches in this folder. They make off-screen
rendering fast enough to scroll sharp pages: about 47 fps on Comet at full
2.75 scale (CEF 1080×1141), against 27–29 fps with the official build. `third/download.cmake` downloads the
build from a GitHub release and checks its SHA-256. All other platforms use the
official CEF builds.

The patches change no CEF API, so the official CEF 152.0.6 headers match this
libcef.

## Patches

Each speed-up patch is on by default. Set its environment variable to `0` in
the app's environment to turn it off. The bug fixes (marked "always on") have no
switch.

| Patch | What it does | Turn off with |
|---|---|---|
| `chromium/0001-viz-capture-native-handle-buffers` | The video capturer accepts GPU-only (native-handle) buffers. They come in the GPU's tiled layout, and viz delivers frames without waiting for the GPU to finish the copy | `CEF_OSR_NATIVE_HANDLE=0` |
| `chromium/0002-viz-finish-draw-before-blit-copy` | viz finishes the page draw on the GPU before starting the capture copy, which keeps the GPU busy instead of idle between the two. Matters only for frames that are still copied (see 0003) | `CEF_OSR_SPLIT_COPY=0` |
| `chromium/0003-viz-draw-root-into-capture-buffer` | viz draws the page straight into the capture buffer instead of drawing it and then copying it, which saves about 8 ms of GPU time per frame. Frames it can't handle this way (scaled or partial captures, other formats) are copied as before | `CEF_OSR_DIRECT_DRAW=0` |
| `chromium/0004-blink-ack-unused-begin-frames` | Workers answer every begin frame, including ones they skip. With external begin frames CEF waits for every frame sink to answer, so a worker that stayed silent froze the whole page | always on |
| `cef/0001-osr-root-capture-and-native-handle-buffers` | CEF captures the root frame sink, so the page is drawn once instead of twice, and asks for native-handle buffers | `CEF_OSR_CAPTURE_ROOT=0` (root capture), `CEF_OSR_NATIVE_HANDLE=0` (buffers) |
| `cef/0002-osr-external-begin-frame-deadline` | External begin frames carry a real deadline (frame time + interval) instead of a null one, which workers dropped as late. `requestAnimationFrame` in workers and OffscreenCanvas now runs, so Google Maps pans with touch | always on |

The `chromium/` patches apply to `chromium/src`, the `cef/` patches to
`chromium/src/cef`.

## Rebuilding

`build-cef.sh` cross-compiles the release on an x64 Ubuntu 24.04 host. It
needs about 150 GB of free disk (set `BUILD_ROOT`, default `~/cef-src`) and
takes several hours. Run the stages in order:

```bash
./build-cef.sh sync      # check out Chromium + CEF at the pinned commit
./build-cef.sh deps      # once: system packages (sudo)
./build-cef.sh patch     # apply patches/chromium and patches/cef
./build-cef.sh build     # compile the minimal arm64 distribution
./build-cef.sh package   # tarball + .sha256 in $BUILD_ROOT/release/
```

## Releasing a new build

1. Change the patches, then bump `CEF_RELEASE` in `build-cef.sh`
   (for example `152.0.6-mecha.2` → `152.0.6-mecha.3`).
2. Run the `patch`, `build` and `package` stages.
3. Create a GitHub release with tag `cef-<CEF_RELEASE>` and attach the tarball
   and its `.sha256`. The latest `release-notes-*.md` is the template for the
   description.
4. In `third/download.cmake`, update `CEF_MECHA_RELEASE` and
   `CEF_MECHA_SHA256`.
