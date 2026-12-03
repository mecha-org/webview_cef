CEF 152.0.6 (Chromium 152.0.7977.83) for **Linux arm64**, built with the Mechanix off-screen rendering patches. Used by webview_cef on eLinux (i.MX8MP / etnaviv); other platforms keep the official CEF builds.

**New in mecha.2:** `chromium/0003-viz-draw-root-into-capture-buffer`. viz draws the page straight into the capture buffer instead of drawing it and then copying it, saving about 8 ms of GPU time per frame. Turn off with `CEF_OSR_DIRECT_DRAW=0`.

**Base:** `cef_binary_152.0.6+g708dc14+chromium-152.0.7977.83_linuxarm64_minimal` (CEF commit 708dc14), Release only. `Debug/` is a link to `Release/`.

**Patches** (no CEF API change; apps built against the official 152.0.6 headers work unchanged):

| Patch | Effect | Turn off with |
|---|---|---|
| chromium/0001-viz-capture-native-handle-buffers | Video capturer accepts GPU-only (tiled) dmabuf buffers; frames are delivered without waiting for the GPU | `CEF_OSR_NATIVE_HANDLE=0` |
| chromium/0002-viz-finish-draw-before-blit-copy | Finishes the page draw on the GPU before the capture copy (only for frames still copied) | `CEF_OSR_SPLIT_COPY=0` |
| chromium/0003-viz-draw-root-into-capture-buffer | Draws the page straight into the capture buffer; frames it can't handle are copied as before | `CEF_OSR_DIRECT_DRAW=0` |
| cef/0001-osr-root-capture-and-native-handle-buffers | Captures the root frame sink (page drawn once, not twice); requests native-handle buffers | `CEF_OSR_CAPTURE_ROOT=0` |

**Measured on Comet** (display scale 2.75, page rendered at full scale, 1080×1141, scrolling long.html): about 47 fps on screen, against 36 with mecha.1. Rendering the page at 2.57 reaches 57 fps.

**Build:** `build-cef.sh` (stages sync, deps, patch, build, package) on an x64 Ubuntu 24.04 host, cross-compiling for arm64.

SHA-256 (`cef_binary_152.0.6-mecha.2_linuxarm64_minimal.tar.bz2`):
`a2c7c1b235aa9a327a718e4d2af368ff6c11eef61c80c21f529d102911181082`
