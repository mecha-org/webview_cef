CEF 152.0.6 (Chromium 152.0.7977.83) for **Linux arm64**, built with the Mechanix off-screen rendering patches. Used by webview_cef on eLinux (i.MX8MP / etnaviv); other platforms keep the official CEF builds.

**New in mecha.3:** two fixes for external begin frames, the mode the plugin's pacer drives CEF in. Workers now get `requestAnimationFrame` callbacks, which they never did before. This makes Google Maps pan with touch in desktop mode.
- `cef/0002-osr-external-begin-frame-deadline`: external begin frames carried a null deadline, and workers drop every begin frame whose deadline has passed. They now carry frame time + interval, as Chromium's own begin frame sources do.
- `chromium/0004-blink-ack-unused-begin-frames`: workers answer every begin frame, including ones they skip. CEF waits for every frame sink to answer before the next frame, so with the deadline fix alone a silent worker froze the whole page.

**Base:** `cef_binary_152.0.6+g708dc14+chromium-152.0.7977.83_linuxarm64_minimal` (CEF commit 708dc14), Release only. `Debug/` is a link to `Release/`.

**Patches** (no CEF API change; apps built against the official 152.0.6 headers work unchanged):

| Patch | Effect | Turn off with |
|---|---|---|
| chromium/0001-viz-capture-native-handle-buffers | Video capturer accepts GPU-only (tiled) dmabuf buffers; frames are delivered without waiting for the GPU | `CEF_OSR_NATIVE_HANDLE=0` |
| chromium/0002-viz-finish-draw-before-blit-copy | Finishes the page draw on the GPU before the capture copy (only for frames still copied) | `CEF_OSR_SPLIT_COPY=0` |
| chromium/0003-viz-draw-root-into-capture-buffer | Draws the page straight into the capture buffer; frames it can't handle are copied as before | `CEF_OSR_DIRECT_DRAW=0` |
| chromium/0004-blink-ack-unused-begin-frames | Workers answer every begin frame, so a skipped one can't stall CEF's external begin frames | always on |
| cef/0001-osr-root-capture-and-native-handle-buffers | Captures the root frame sink (page drawn once, not twice); requests native-handle buffers | `CEF_OSR_CAPTURE_ROOT=0` |
| cef/0002-osr-external-begin-frame-deadline | External begin frames carry a real deadline, so worker `requestAnimationFrame` runs | always on |

**Measured on Comet** (desktop mode, maps.google.com): `requestAnimationFrame` in a worker drawing to an OffscreenCanvas went from 0 to about 58 callbacks a second, page frames are unchanged, and a touch drag pans the map.

**Build:** `build-cef.sh` (stages sync, deps, patch, build, package) on an x64 Ubuntu 24.04 host, cross-compiling for arm64.

SHA-256 (`cef_binary_152.0.6-mecha.3_linuxarm64_minimal.tar.bz2`):
`4e2a77cebed3f6454c44d2fff8b8a8f1c4183e4a3862819fcf2799ddf0940b55`
