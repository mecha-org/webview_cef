CEF 152.0.6 (Chromium 152.0.7977.83) for **Linux arm64**, built with the Mechanix off-screen rendering patches. Used by webview_cef on eLinux (i.MX8MP / etnaviv); other platforms keep the official CEF builds.

**Base:** `cef_binary_152.0.6+g708dc14+chromium-152.0.7977.83_linuxarm64_minimal` (CEF commit 708dc14), Release only. `Debug/` is a link to `Release/`.

**Patches** (no CEF API change; apps built against the official 152.0.6 headers work unchanged):

| Patch | Effect | Turn off with |
|---|---|---|
| chromium/0001-viz-capture-native-handle-buffers | Video capturer accepts GPU-only (tiled) dmabuf buffers; frames are delivered without waiting for the GPU | `CEF_OSR_NATIVE_HANDLE=0` |
| chromium/0002-viz-finish-draw-before-blit-copy | Finishes the page draw on the GPU before the capture copy | `CEF_OSR_SPLIT_COPY=0` |
| cef/0001-osr-root-capture-and-native-handle-buffers | Captures the root frame sink (page drawn once, not twice); requests native-handle buffers | `CEF_OSR_CAPTURE_ROOT=0` |

**Measured on Comet** (1080×1168 page, scrolling): about 41 fps on screen, against 27–29 with the official build in the same setup.

**Build:** `build-cef.sh` (stages sync, deps, patch, build, package) on an x64 Ubuntu 24.04 host, cross-compiling for arm64.

SHA-256 (`cef_binary_152.0.6-mecha.1_linuxarm64_minimal.tar.bz2`):
`75458768ad485ea834293374bdca3ad5d3ad851a233d50aac224ff44a3e4a54f`
