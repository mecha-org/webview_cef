#include "webview_subsurface.h"

#include <drm_fourcc.h>
#include <wayland-client.h>

#include <dlfcn.h>
#include <unistd.h>

#include <cstdlib>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>
#include <unordered_set>

#include "linux-dmabuf-v1-client-protocol.h"
#include "viewporter-client-protocol.h"

namespace webview_cef {

// Wayland objects shared by every webview of one Flutter view. All proxies
// live on a private event queue so the embedder's dispatch of the default
// queue never runs our listeners, and ours never runs the embedder's.
class WaylandSubsurfaceContext {
 public:
  static std::shared_ptr<WaylandSubsurfaceContext> Get(
      FlutterDesktopViewRef view);

  ~WaylandSubsurfaceContext();

  FlutterDesktopViewRef view = nullptr;
  wl_display* display = nullptr;
  wl_surface* parent = nullptr;
  wl_event_queue* queue = nullptr;
  wl_compositor* compositor = nullptr;
  wl_subcompositor* subcompositor = nullptr;
  zwp_linux_dmabuf_v1* dmabuf = nullptr;
  wp_viewporter* viewporter = nullptr;
  // Outputs, for their integer scale: with an embedder that does not report
  // its surface scale, Wayland surface coordinates are physical pixels / that
  // scale.
  std::vector<wl_output*> outputs;
  std::atomic<int32_t> output_scale{1};

  // Dispatches |queue| as events arrive, so buffer releases and frame
  // callbacks are handled even while CEF sends no frames.
  std::thread dispatch_thread;
  std::atomic<bool> stopping{false};

  // wl_registry_listener callbacks.
  static void OnGlobal(void* data,
                       wl_registry* registry,
                       uint32_t name,
                       const char* interface,
                       uint32_t version);
  static void OnGlobalRemove(void* data, wl_registry* registry, uint32_t name) {}

  // wl_output_listener (version 2).
  static void OnOutputGeometry(void*, wl_output*, int32_t, int32_t, int32_t,
                               int32_t, int32_t, const char*, const char*,
                               int32_t) {}
  static void OnOutputMode(void*, wl_output*, uint32_t, int32_t, int32_t,
                           int32_t) {}
  static void OnOutputDone(void*, wl_output*) {}
  static void OnOutputScale(void* data, wl_output*, int32_t factor);

 private:
  bool Init(const FlutterDesktopWaylandHandles& handles);

  wl_registry* registry_ = nullptr;
};

namespace {

// One lock for all subsurface state. It serialises the platform and CEF UI
// threads with the listeners, which run on the context's dispatch thread.
std::mutex& SubsurfaceMutex() {
  static std::mutex mutex;
  return mutex;
}

// Objects listeners may point at. A listener that runs after its object was
// destroyed (it was already being dispatched) finds it gone and does nothing.
std::unordered_set<const void*>& LiveObjects() {
  static std::unordered_set<const void*> objects;
  return objects;
}

bool IsLive(const void* object) {
  return LiveObjects().count(object) != 0;
}

// Pacing: every live subsurface, and whether CEF still owes us a frame.
std::unordered_set<webview_cef::WebviewSubsurface*>& Instances() {
  static std::unordered_set<webview_cef::WebviewSubsurface*> instances;
  return instances;
}
std::atomic<bool> g_awaiting_paint{false};
std::atomic<int64_t> g_begin_sent_ms{0};
// A begin frame on an unchanged page produces no paint: stop waiting then.
constexpr int64_t kPaintWaitMs = 50;
// CEF renders into a small pool and reuses a buffer once its paint callback
// returns. Asking for the next frame only while the compositor holds at most
// two of ours (the frame on screen and the one just committed) keeps CEF from
// writing into a buffer that is still shown, and keeps the GPU queue short.
constexpr int kMaxHeldBuffers = 2;

// FlutterDesktopViewGetWaylandHandles, looked up at run time so the plugin
// still loads (and falls back to the texture path) with an embedder that
// lacks it.
using GetWaylandHandlesFn = bool (*)(FlutterDesktopViewRef,
                                     FlutterDesktopWaylandHandles*);
GetWaylandHandlesFn GetWaylandHandles() {
  static const auto fn = reinterpret_cast<GetWaylandHandlesFn>(
      dlsym(RTLD_DEFAULT, "FlutterDesktopViewGetWaylandHandles"));
  return fn;
}

// FlutterDesktopViewGetWaylandSurfaceScale: physical pixels per surface
// coordinate unit of the Flutter window, fractional (e.g. 2.75) when the
// compositor's scale is. Newer embedders only.
using GetWaylandSurfaceScaleFn = double (*)(FlutterDesktopViewRef);
GetWaylandSurfaceScaleFn GetWaylandSurfaceScale() {
  static const auto fn = reinterpret_cast<GetWaylandSurfaceScaleFn>(
      dlsym(RTLD_DEFAULT, "FlutterDesktopViewGetWaylandSurfaceScale"));
  return fn;
}

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Commit anyway when the compositor sends no frame callback for this long,
// so a quirk there can't freeze the page.
constexpr int64_t kFrameCallbackTimeoutMs = 100;

// Past this many rects, damaging the whole buffer is simpler and as cheap.
constexpr size_t kMaxDamageRects = 16;

constexpr wl_registry_listener kRegistryListener = {
    &WaylandSubsurfaceContext::OnGlobal,
    &WaylandSubsurfaceContext::OnGlobalRemove,
};

// Returns a wrapper of |proxy| whose new objects are created on |queue|.
template <typename T>
T* WrapOnQueue(T* proxy, wl_event_queue* queue) {
  auto* wrapper = static_cast<T*>(
      wl_proxy_create_wrapper(reinterpret_cast<wl_proxy*>(proxy)));
  if (wrapper) {
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper), queue);
  }
  return wrapper;
}

template <typename T>
void DestroyWrapper(T*& wrapper) {
  if (wrapper) {
    wl_proxy_wrapper_destroy(wrapper);
    wrapper = nullptr;
  }
}

}  // namespace

void WaylandSubsurfaceContext::OnGlobal(void* data,
                                        wl_registry* registry,
                                        uint32_t name,
                                        const char* interface,
                                        uint32_t version) {
  auto* self = static_cast<WaylandSubsurfaceContext*>(data);
  if (!strcmp(interface, zwp_linux_dmabuf_v1_interface.name) && version >= 2) {
    self->dmabuf = static_cast<zwp_linux_dmabuf_v1*>(wl_registry_bind(
        registry, name, &zwp_linux_dmabuf_v1_interface, std::min(version, 3u)));
  } else if (!strcmp(interface, wp_viewporter_interface.name)) {
    self->viewporter = static_cast<wp_viewporter*>(
        wl_registry_bind(registry, name, &wp_viewporter_interface, 1));
  } else if (!strcmp(interface, wl_output_interface.name) && version >= 2) {
    static const wl_output_listener kOutputListener = {
        OnOutputGeometry, OnOutputMode, OnOutputDone, OnOutputScale};
    auto* output = static_cast<wl_output*>(
        wl_registry_bind(registry, name, &wl_output_interface, 2));
    wl_output_add_listener(output, &kOutputListener, self);
    self->outputs.push_back(output);
  }
}

void WaylandSubsurfaceContext::OnOutputScale(void* data,
                                             wl_output*,
                                             int32_t factor) {
  // One display on the devices we target; with several, the largest scale
  // matches the embedder's choice for the window's buffer.
  auto* self = static_cast<WaylandSubsurfaceContext*>(data);
  if (factor > self->output_scale) {
    self->output_scale = factor;
  }
}

std::shared_ptr<WaylandSubsurfaceContext> WaylandSubsurfaceContext::Get(
    FlutterDesktopViewRef view) {
  static std::mutex cache_mutex;
  static std::unordered_map<FlutterDesktopViewRef,
                            std::weak_ptr<WaylandSubsurfaceContext>>
      cache;
  std::lock_guard<std::mutex> lock(cache_mutex);
  if (auto existing = cache[view].lock()) {
    return existing;
  }

  FlutterDesktopWaylandHandles handles = {};
  const auto get_handles = GetWaylandHandles();
  if (!get_handles || !get_handles(view, &handles) || !handles.subcompositor) {
    return nullptr;
  }
  auto context = std::make_shared<WaylandSubsurfaceContext>();
  context->view = view;
  if (!context->Init(handles)) {
    return nullptr;
  }
  cache[view] = context;
  return context;
}

bool WaylandSubsurfaceContext::Init(
    const FlutterDesktopWaylandHandles& handles) {
  display = static_cast<wl_display*>(handles.display);
  parent = static_cast<wl_surface*>(handles.surface);
  queue = wl_display_create_queue(display);
  if (!queue) {
    return false;
  }
  compositor =
      WrapOnQueue(static_cast<wl_compositor*>(handles.compositor), queue);
  subcompositor =
      WrapOnQueue(static_cast<wl_subcompositor*>(handles.subcompositor), queue);

  wl_display* display_wrapper = WrapOnQueue(display, queue);
  if (!display_wrapper) {
    return false;
  }
  registry_ = wl_display_get_registry(display_wrapper);
  wl_proxy_wrapper_destroy(display_wrapper);
  wl_registry_add_listener(registry_, &kRegistryListener, this);
  wl_display_roundtrip_queue(display, queue);
  // A second roundtrip delivers the outputs' scale events.
  wl_display_roundtrip_queue(display, queue);

  if (!compositor || !subcompositor || !dmabuf || !viewporter) {
    std::cerr << "webview_cef: subsurface unavailable (dmabuf=" << !!dmabuf
              << " viewporter=" << !!viewporter << ")" << std::endl;
    return false;
  }
  // The embedder reads the display with prepare_read/read_events, so a second
  // thread can block on our queue alongside it.
  dispatch_thread = std::thread([this] {
    while (!stopping) {
      if (wl_display_dispatch_queue(display, queue) < 0) {
        break;
      }
    }
  });
  return true;
}

WaylandSubsurfaceContext::~WaylandSubsurfaceContext() {
  if (dispatch_thread.joinable()) {
    // Wake the dispatch thread with an event on our queue, then let it exit.
    stopping = true;
    wl_display* display_wrapper = WrapOnQueue(display, queue);
    wl_callback* wake = wl_display_sync(display_wrapper);
    wl_proxy_wrapper_destroy(display_wrapper);
    wl_display_flush(display);
    dispatch_thread.join();
    wl_callback_destroy(wake);
  }
  if (dmabuf) {
    zwp_linux_dmabuf_v1_destroy(dmabuf);
  }
  if (viewporter) {
    wp_viewporter_destroy(viewporter);
  }
  for (wl_output* output : outputs) {
    wl_output_destroy(output);
  }
  if (registry_) {
    wl_registry_destroy(registry_);
  }
  DestroyWrapper(compositor);
  DestroyWrapper(subcompositor);
  if (queue) {
    wl_display_flush(display);
    wl_event_queue_destroy(queue);
  }
}

// ── WebviewSubsurface ───────────────────────────────────────────────────────

bool WebviewSubsurface::Supported(FlutterDesktopViewRef view) {
  FlutterDesktopWaylandHandles handles = {};
  const auto get_handles = GetWaylandHandles();
  return view && get_handles && get_handles(view, &handles) &&
         handles.subcompositor;
}

std::unique_ptr<WebviewSubsurface> WebviewSubsurface::Create(
    FlutterDesktopViewRef view) {
  auto context = WaylandSubsurfaceContext::Get(view);
  if (!context) {
    return nullptr;
  }
  auto subsurface =
      std::unique_ptr<WebviewSubsurface>(new WebviewSubsurface(context));
  if (!subsurface->view_.viewport || !subsurface->popup_.viewport) {
    return nullptr;
  }
  return subsurface;
}

WebviewSubsurface::WebviewSubsurface(
    std::shared_ptr<WaylandSubsurfaceContext> context)
    : context_(std::move(context)) {
  std::lock_guard<std::mutex> lock(SubsurfaceMutex());
  LiveObjects().insert(this);
  LiveObjects().insert(&view_);
  LiveObjects().insert(&popup_);
  Instances().insert(this);
  InitLayer(view_, context_->parent);
  // Below Flutter's surface, which leaves the webview's rect transparent, so
  // Flutter UI drawn over the page (menus, sheets, the bottom bar) stays on
  // top.
  wl_subsurface_place_below(view_.subsurface, context_->parent);
  // A new subsurface stacks above its parent, so the popup sits over the page.
  InitLayer(popup_, view_.surface);
  wl_surface_commit(popup_.surface);
  wl_surface_commit(view_.surface);
  wl_display_flush(context_->display);
}

WebviewSubsurface::~WebviewSubsurface() {
  std::lock_guard<std::mutex> lock(SubsurfaceMutex());
  LiveObjects().erase(this);
  LiveObjects().erase(&view_);
  LiveObjects().erase(&popup_);
  Instances().erase(this);
  CancelFrameCallback();
  DropPendingFrame();
  DestroyLayer(popup_);
  DestroyLayer(view_);
  wl_display_flush(context_->display);
}

void WebviewSubsurface::InitLayer(Layer& layer, wl_surface* parent) {
  layer.surface = wl_compositor_create_surface(context_->compositor);
  layer.subsurface = wl_subcompositor_get_subsurface(
      context_->subcompositor, layer.surface, parent);
  // Flutter keeps all input: an empty input region lets pointer events over
  // the hole fall through to the parent surface.
  wl_region* empty = wl_compositor_create_region(context_->compositor);
  wl_surface_set_input_region(layer.surface, empty);
  wl_region_destroy(empty);
  // Desync so CEF frames reach the screen without waiting for the parent to
  // commit; position changes still apply on the parent's next commit.
  wl_subsurface_set_desync(layer.subsurface);
  layer.viewport = wp_viewporter_get_viewport(context_->viewporter,
                                              layer.surface);
}

void WebviewSubsurface::DestroyLayer(Layer& layer) {
  if (layer.viewport) {
    wp_viewport_destroy(layer.viewport);
  }
  if (layer.subsurface) {
    wl_subsurface_destroy(layer.subsurface);
  }
  if (layer.surface) {
    wl_surface_destroy(layer.surface);
  }
  for (auto& [buffer, held] : layer.buffers) {
    wl_buffer_destroy(buffer);
  }
  layer = Layer();
}

const wl_buffer_listener WebviewSubsurface::kBufferListener = {
    &WebviewSubsurface::OnBufferRelease,
};

void WebviewSubsurface::OnBufferRelease(void* data, wl_buffer* buffer) {
  std::lock_guard<std::mutex> lock(SubsurfaceMutex());
  if (!IsLive(data)) {
    return;
  }
  auto* layer = static_cast<Layer*>(data);
  auto it = layer->buffers.find(buffer);
  if (it == layer->buffers.end()) {
    return;
  }
  it->second = false;
  // The latest frame stays alive so a hidden surface can be shown again
  // without waiting for CEF to repaint.
  if (buffer != layer->current) {
    wl_buffer_destroy(buffer);
    layer->buffers.erase(it);
  }
}

bool WebviewSubsurface::SetFrame(Layer& layer,
                                 int fd,
                                 uint32_t offset,
                                 uint32_t stride,
                                 uint64_t modifier,
                                 cef_color_type_t format,
                                 int32_t width,
                                 int32_t height) {
  // The webview is opaque; X formats let the compositor skip blending.
  const uint32_t drm_format = format == CEF_COLOR_TYPE_BGRA_8888
                                  ? DRM_FORMAT_XRGB8888
                                  : DRM_FORMAT_XBGR8888;

  zwp_linux_buffer_params_v1* params =
      zwp_linux_dmabuf_v1_create_params(context_->dmabuf);
  // libwayland dups |fd| while marshalling, so the caller may close it after.
  zwp_linux_buffer_params_v1_add(params, fd, 0, offset, stride, modifier >> 32,
                                 modifier & 0xffffffff);
  wl_buffer* buffer = zwp_linux_buffer_params_v1_create_immed(
      params, width, height, drm_format, 0);
  zwp_linux_buffer_params_v1_destroy(params);
  if (!buffer) {
    return false;
  }
  wl_buffer_add_listener(buffer, &kBufferListener, &layer);
  layer.buffers[buffer] = false;

  // CEF exports a fresh DMA-BUF for every paint, so each frame gets its own
  // wl_buffer; the previous one goes now, or on release if still on screen.
  wl_buffer* previous = layer.current;
  layer.current = buffer;
  if (previous) {
    auto it = layer.buffers.find(previous);
    if (it != layer.buffers.end() && !it->second) {
      wl_buffer_destroy(previous);
      layer.buffers.erase(it);
    }
  }
  return true;
}

void WebviewSubsurface::Show(Layer& layer,
                             int32_t width,
                             int32_t height,
                             const CefRenderHandler::RectList* dirty_rects) {
  if (!layer.current) {
    return;
  }
  wl_surface_attach(layer.surface, layer.current, 0, 0);
  layer.buffers[layer.current] = true;
  // CEF's dirty rects are relative to the previous frame it painted, which is
  // what the compositor shows, so damaging only them is correct.
  if (!dirty_rects || dirty_rects->empty() || layer.needs_full_damage) {
    wl_surface_damage_buffer(layer.surface, 0, 0, INT32_MAX, INT32_MAX);
  } else {
    for (const auto& r : *dirty_rects) {
      wl_surface_damage_buffer(layer.surface, r.x, r.y, r.width, r.height);
    }
  }
  layer.needs_full_damage = false;
  layer.mapped = true;
  wp_viewport_set_destination(layer.viewport, width, height);
  wl_surface_commit(layer.surface);
}

void WebviewSubsurface::Hide(Layer& layer) {
  if (layer.mapped) {
    wl_surface_attach(layer.surface, nullptr, 0, 0);
    wl_surface_commit(layer.surface);
    layer.mapped = false;
  }
  layer.needs_full_damage = true;
}

bool WebviewSubsurface::PopupShown() const {
  return popup_visible_ && popup_rect_.width > 0 && popup_rect_.height > 0;
}

void WebviewSubsurface::SetRect(double logical_x,
                                double logical_y,
                                double logical_width,
                                double logical_height,
                                double device_pixel_ratio,
                                bool visible) {
  std::lock_guard<std::mutex> lock(SubsurfaceMutex());
  // Flutter logical pixels -> surface coordinates. 1 whenever Flutter's
  // scale equals the surface's, e.g. 2 and 2 or 2.75 and 2.75. Runs on the
  // platform thread, like the embedder's scale updates.
  double window_scale = 0;
  if (const auto get_scale = GetWaylandSurfaceScale()) {
    window_scale = get_scale(context_->view);
  }
  if (window_scale <= 0) {
    window_scale = context_->output_scale;
  }
  surface_scale_ = device_pixel_ratio > 0 && window_scale > 0
                       ? device_pixel_ratio / window_scale
                       : 1.0;
  const int32_t x = static_cast<int32_t>(std::lround(logical_x * surface_scale_));
  const int32_t y = static_cast<int32_t>(std::lround(logical_y * surface_scale_));
  const int32_t width =
      static_cast<int32_t>(std::lround(logical_width * surface_scale_));
  const int32_t height =
      static_cast<int32_t>(std::lround(logical_height * surface_scale_));
  visible = visible && width > 0 && height > 0;
  if (x == x_ && y == y_ && width == width_ && height == height_ &&
      visible == visible_) {
    return;
  }
  if (x != x_ || y != y_) {
    wl_subsurface_set_position(view_.subsurface, x, y);
  }
  x_ = x;
  y_ = y;
  width_ = width;
  height_ = height;
  visible_ = visible;
  if (visible_) {
    // CEF repaints at the new size shortly; until then the viewport scales
    // the previous frame into the new rect.
    Show(view_, width_, height_, nullptr);
  } else {
    // Unmapping the webview surface unmaps the popup with it. A hidden
    // surface may never get its frame callback, so stop waiting for it.
    Hide(view_);
    CancelFrameCallback();
    DropPendingFrame();
  }
  wl_display_flush(context_->display);
}

bool WebviewSubsurface::ReadyForBeginFrame() {
  const int64_t now = NowMs();
  if (g_awaiting_paint && now - g_begin_sent_ms < kPaintWaitMs) {
    return false;
  }
  std::lock_guard<std::mutex> lock(SubsurfaceMutex());
  for (WebviewSubsurface* s : Instances()) {
    if (!s->visible_) {
      continue;
    }
    if (s->has_pending_) {
      return false;
    }
    int held = 0;
    for (const auto& [buffer, is_held] : s->view_.buffers) {
      held += is_held ? 1 : 0;
    }
    if (held > kMaxHeldBuffers) {
      return false;
    }
  }
  return true;
}

void WebviewSubsurface::NoteBeginFrameSent() {
  g_begin_sent_ms = NowMs();
  g_awaiting_paint = true;
}

void WebviewSubsurface::Present(const CefAcceleratedPaintInfo& info,
                                const CefRenderHandler::RectList& dirty_rects,
                                int32_t width,
                                int32_t height) {
  g_awaiting_paint = false;
  std::lock_guard<std::mutex> lock(SubsurfaceMutex());
  const auto& plane = info.planes[0];
  if (frame_callback_ &&
      NowMs() - frame_requested_ms_ < kFrameCallbackTimeoutMs) {
    // The compositor hasn't finished the previous frame: keep only the
    // newest one, with the damage of every frame it replaces.
    const int fd = dup(plane.fd);
    if (fd < 0) {
      return;
    }
    if (has_pending_) {
      close(pending_.fd);
    } else {
      pending_.damage.clear();
      pending_.full_damage = false;
    }
    pending_.fd = fd;
    pending_.offset = plane.offset;
    pending_.stride = plane.stride;
    pending_.modifier = info.modifier;
    pending_.format = info.format;
    pending_.width = width;
    pending_.height = height;
    pending_.full_damage = pending_.full_damage || dirty_rects.empty() ||
                           pending_.damage.size() + dirty_rects.size() >
                               kMaxDamageRects;
    if (!pending_.full_damage) {
      pending_.damage.insert(pending_.damage.end(), dirty_rects.begin(),
                             dirty_rects.end());
    }
    has_pending_ = true;
    return;
  }
  // Nothing outstanding (or the callback timed out): commit right away.
  CancelFrameCallback();
  DropPendingFrame();
  CommitViewFrame(plane.fd, plane.offset, plane.stride, info.modifier,
                  info.format, width, height, &dirty_rects);
}

void WebviewSubsurface::CommitViewFrame(
    int fd,
    uint32_t offset,
    uint32_t stride,
    uint64_t modifier,
    cef_color_type_t format,
    int32_t width,
    int32_t height,
    const CefRenderHandler::RectList* dirty_rects) {
  if (!SetFrame(view_, fd, offset, stride, modifier, format, width, height) ||
      !visible_) {
    return;
  }
  frame_callback_ = wl_surface_frame(view_.surface);
  wl_callback_add_listener(frame_callback_, &kFrameListener, this);
  frame_requested_ms_ = NowMs();
  Show(view_, width_, height_, dirty_rects);
  wl_display_flush(context_->display);
}

void WebviewSubsurface::CommitPendingFrame() {
  if (!has_pending_) {
    return;
  }
  PendingFrame frame = std::move(pending_);
  pending_ = PendingFrame();
  has_pending_ = false;
  CommitViewFrame(frame.fd, frame.offset, frame.stride, frame.modifier,
                  frame.format, frame.width, frame.height,
                  frame.full_damage ? nullptr : &frame.damage);
  close(frame.fd);
}

void WebviewSubsurface::DropPendingFrame() {
  if (has_pending_) {
    close(pending_.fd);
    pending_ = PendingFrame();
    has_pending_ = false;
  }
}

void WebviewSubsurface::CancelFrameCallback() {
  if (frame_callback_) {
    wl_callback_destroy(frame_callback_);
    frame_callback_ = nullptr;
  }
}

const wl_callback_listener WebviewSubsurface::kFrameListener = {
    &WebviewSubsurface::OnFrameDone,
};

void WebviewSubsurface::OnFrameDone(void* data,
                                    wl_callback* callback,
                                    uint32_t time) {
  std::lock_guard<std::mutex> lock(SubsurfaceMutex());
  if (!IsLive(data)) {
    return;
  }
  auto* self = static_cast<WebviewSubsurface*>(data);
  if (callback != self->frame_callback_) {
    return;  // A callback we already gave up on.
  }
  wl_callback_destroy(callback);
  self->frame_callback_ = nullptr;
  // The compositor is ready for the next frame: send the newest one.
  self->CommitPendingFrame();
}

void WebviewSubsurface::SetPopup(bool visible, const CefRect& logical_rect) {
  std::lock_guard<std::mutex> lock(SubsurfaceMutex());
  auto to_surface = [this](int value) {
    return static_cast<int>(std::lround(value * surface_scale_));
  };
  const CefRect rect(to_surface(logical_rect.x), to_surface(logical_rect.y),
                     to_surface(logical_rect.width),
                     to_surface(logical_rect.height));
  const bool moved = rect.x != popup_rect_.x || rect.y != popup_rect_.y;
  popup_visible_ = visible;
  popup_rect_ = rect;
  if (!PopupShown()) {
    Hide(popup_);
    wl_display_flush(context_->display);
    return;
  }
  if (moved) {
    wl_subsurface_set_position(popup_.subsurface, rect.x, rect.y);
    // The popup's position is applied by its parent's commit, which is ours.
    wl_surface_commit(view_.surface);
  }
  // CEF may not repaint a popup reopened with unchanged content, so show the
  // last frame right away; fresh frames replace it as they arrive.
  Show(popup_, rect.width, rect.height, nullptr);
  wl_display_flush(context_->display);
}

void WebviewSubsurface::PresentPopup(
    const CefAcceleratedPaintInfo& info,
    const CefRenderHandler::RectList& dirty_rects,
    int32_t width,
    int32_t height) {
  std::lock_guard<std::mutex> lock(SubsurfaceMutex());
  const auto& plane = info.planes[0];
  if (!SetFrame(popup_, plane.fd, plane.offset, plane.stride, info.modifier,
                info.format, width, height) ||
      !PopupShown()) {
    return;
  }
  Show(popup_, popup_rect_.width, popup_rect_.height, &dirty_rects);
  wl_display_flush(context_->display);
}

}  // namespace webview_cef
