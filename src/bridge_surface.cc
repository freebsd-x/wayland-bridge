// Surfaces and what's drawn on them: wl_compositor, wl_shm, wl_surface, wl_subcompositor,
// wp_viewporter and wp_single_pixel_buffer_manager_v1.

#include "bridge_common.h"

namespace fbx::xwayland {

// Regions describe opaque and input areas. Of them, only whether there's anything in one is
// used: a part of a window (a video over its page) with an empty input region lets the
// pointer through to what's under it.
struct RegionState { bool any{false}; };
static const struct wl_region_interface region_implementation = {
    .destroy  = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
    .add      = [](wl_client*, wl_resource* resource, int32_t, int32_t, int32_t w, int32_t h) {
        if (w > 0 && h > 0) static_cast<RegionState*>(wl_resource_get_user_data(resource))->any = true;
    },
    .subtract = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {},
};

// A buffer's one request. With no handler, a client destroying a buffer (Chromium,
// closing a menu) brought the whole bridge down, and every Wayland window with it.
const struct wl_buffer_interface buffer_implementation = {
    .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
};

static const struct wl_compositor_interface compositor_implementation = {
    .create_surface = WaylandBridge::createSurface,
    .create_region  = [](wl_client* client, wl_resource* resource, uint32_t id) {
        wl_resource* region = wl_resource_create(client, &wl_region_interface,
                                                 wl_resource_get_version(resource), id);
        if (!region) { wl_client_post_no_memory(client); return; }
        wl_resource_set_implementation(region, &region_implementation, new RegionState,
            [](wl_resource* r) { delete static_cast<RegionState*>(wl_resource_get_user_data(r)); });
    },
};

static const struct wl_shm_pool_interface shm_pool_implementation = {
    .create_buffer = WaylandBridge::shmPoolCreateBuffer,
    .destroy       = WaylandBridge::shmPoolDestroy,
    .resize        = WaylandBridge::shmPoolResize
};

static const struct wl_shm_interface shm_implementation = {
    .create_pool = WaylandBridge::shmCreatePool
};

// The bridge redraws what a client commits whole, so damage and these hints have
// nothing to change yet; a NULL handler would abort the client's connection.
static const struct wl_surface_interface surface_implementation = {
    .destroy              = WaylandBridge::surfaceDestroy,
    .attach               = WaylandBridge::surfaceAttach,
    .damage               = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {},
    .frame                = WaylandBridge::surfaceFrame,
    .set_opaque_region    = [](wl_client*, wl_resource*, wl_resource*) {},
    .set_input_region     = [](wl_client*, wl_resource* resource, wl_resource* region) {   // (none: all of it)
        if (auto* st = static_cast<SurfaceState*>(wl_resource_get_user_data(resource)))
            st->through_next = region && !static_cast<const RegionState*>(wl_resource_get_user_data(region))->any;
    },
    .commit               = WaylandBridge::surfaceCommit,
    .set_buffer_transform = [](wl_client*, wl_resource*, int32_t) {},
    .set_buffer_scale     = WaylandBridge::surfaceSetBufferScale,
    .damage_buffer        = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {},
    .offset               = [](wl_client*, wl_resource*, int32_t, int32_t) {},
};

static const struct wp_viewport_interface viewport_implementation = {
    .destroy         = WaylandBridge::viewportDestroy,
    .set_source      = WaylandBridge::viewportSetSource,
    .set_destination = WaylandBridge::viewportSetDestination
};

static const struct wp_viewporter_interface viewporter_implementation = {
    .destroy      = WaylandBridge::viewporterDestroy,
    .get_viewport = WaylandBridge::viewporterGetViewport
};

static const struct wl_subsurface_interface subsurface_implementation = {
    .destroy      = WaylandBridge::subsurfaceDestroy,
    .set_position = WaylandBridge::subsurfaceSetPosition,
    .place_above  = WaylandBridge::subsurfacePlaceAbove,
    .place_below  = WaylandBridge::subsurfacePlaceBelow,
    .set_sync     = WaylandBridge::subsurfaceSetSync,
    .set_desync   = WaylandBridge::subsurfaceSetDesync
};

static const struct wl_subcompositor_interface subcompositor_implementation = {
    .destroy        = WaylandBridge::subcompositorDestroy,
    .get_subsurface = WaylandBridge::subcompositorGetSubsurface
};

static const struct wp_single_pixel_buffer_manager_v1_interface spbm_implementation = {
    .destroy               = WaylandBridge::spbmDestroy,
    .create_u32_rgba_buffer = WaylandBridge::spbmCreateU32RgbaBuffer
};

// ============================================================
// wl_compositor
// ============================================================

void WaylandBridge::bindCompositor(wl_client* client, void* data,
                                    uint32_t version, uint32_t id) noexcept {
    wl_resource* resource = wl_resource_create(client, &wl_compositor_interface, version, id);
    wl_resource_set_implementation(resource, &compositor_implementation, data, nullptr);
    std::cout << "[xwayland-bridge] Client bound wl_compositor.\n";
}

void WaylandBridge::createSurface(wl_client* client, wl_resource* resource,
                                   uint32_t id) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(resource));
    wl_resource* surface_resource = wl_resource_create(
        client, &wl_surface_interface, wl_resource_get_version(resource), id);

    auto* state = new SurfaceState{ .id = self->next_surface_id_++, .surface = surface_resource, .bridge = self };

    // Destructor: remove from map + free state
    wl_resource_set_implementation(surface_resource, &surface_implementation, state,
        [](wl_resource* res) {
            auto* st = static_cast<SurfaceState*>(wl_resource_get_user_data(res));
            if (st->watching_buffer) wl_list_remove(&st->buffer_gone.link);
            if (st->bridge) {
                surfaceGone(st);    // a window or menu that's gone must leave the screen
                st->bridge->surface_resources_.erase(st->id);
                st->bridge->textInputSurfaceGone(res);
                st->bridge->dragForget(res);
                if (st->bridge->keyboard_focus_surface_ == res)
                    st->bridge->keyboard_focus_surface_ = nullptr;
                if (st->bridge->cursor_surface_ == res)
                    st->bridge->cursor_surface_ = nullptr;
                if (st->bridge->pointer_surface_ == res)
                    st->bridge->pointer_surface_ = nullptr;
                // Discard this surface's frame callbacks. Those already waiting for a
                // flip stay valid and are answered then: the client still expects it,
                // and each removes itself from the list if it goes first.
                for (wl_resource* cb : st->frame_callbacks)
                    wl_resource_destroy(cb);
                // Feedback for a surface that's gone is "discarded", by protocol.
                auto fit = st->bridge->pending_feedbacks_.find(st->id);
                if (fit != st->bridge->pending_feedbacks_.end()) {
                    auto waiting = std::move(fit->second);
                    st->bridge->pending_feedbacks_.erase(fit);
                    for (wl_resource* fb : waiting) {
                        wp_presentation_feedback_send_discarded(fb);
                        wl_resource_destroy(fb);
                    }
                }
                // Its roles outlive it only in a client's mistake, but must not dangle.
                if (st->decoration) wl_resource_set_user_data(st->decoration, nullptr);
                if (st->subsurface_resource)
                    if (auto* ss = static_cast<SubsurfaceState*>(wl_resource_get_user_data(st->subsurface_resource)))
                        ss->surface_resource = nullptr;
                for (wl_resource* part : st->subsurface_children)
                    if (auto* ss = static_cast<SubsurfaceState*>(wl_resource_get_user_data(part)))
                        ss->parent_resource = nullptr;
                if (st->xdg_popup)
                    if (auto* pop = static_cast<PopupState*>(wl_resource_get_user_data(st->xdg_popup)))
                        pop->surface_state = nullptr;
                for (const auto& [id, other] : st->bridge->surface_resources_) {
                    auto* o = static_cast<SurfaceState*>(wl_resource_get_user_data(other));
                    auto* pop = o && o->xdg_popup ? static_cast<PopupState*>(wl_resource_get_user_data(o->xdg_popup)) : nullptr;
                    if (pop && pop->parent_state == st) pop->parent_state = nullptr;
                }
            }
            delete st;
        });

    self->surface_resources_[state->id] = surface_resource;
    std::cout << "[xwayland-bridge] Created surface (ID: " << state->id << ")\n";

    // The compositor hears about it when it gets a role: a cursor or a helper
    // surface isn't a window, and registering one would take the focus.

    // If this client has a wp_security_context identity, relay it to xserver.
    if (self->ipc_connected_) {
        auto it = self->client_security_contexts_.find(client);
        if (it != self->client_security_contexts_.end()) {
            shared::XBusMessage xmsg{};
            xmsg.magic_ = shared::XBUS_MAGIC;
            std::strncpy(xmsg.service_name_, "com.freebsdx.SecurityContext",
                         sizeof(xmsg.service_name_) - 1);
            xmsg.opcode_ = static_cast<uint32_t>(shared::SecurityContextOpcode::SetContext);
            shared::SecurityContextInfo info{};
            info.surface_id_ = state->id;
            std::strncpy(info.app_id_, it->second.app_id.c_str(),
                         sizeof(info.app_id_) - 1);
            std::strncpy(info.sandbox_engine_, it->second.sandbox_engine.c_str(),
                         sizeof(info.sandbox_engine_) - 1);
            std::strncpy(info.instance_id_, it->second.instance_id.c_str(),
                         sizeof(info.instance_id_) - 1);
            std::memcpy(xmsg.payload_, &info, sizeof(info));
            (void)self->xserver_client_->sendMessage(
                {reinterpret_cast<const uint8_t*>(&xmsg), sizeof(xmsg)});
        }
    }
}

// ============================================================
// wl_shm
// ============================================================

void WaylandBridge::bindShm(wl_client* client, void* data,
                             uint32_t version, uint32_t id) noexcept {
    wl_resource* resource = wl_resource_create(client, &wl_shm_interface, version, id);
    wl_resource_set_implementation(resource, &shm_implementation, data, nullptr);
    wl_shm_send_format(resource, WL_SHM_FORMAT_ARGB8888);
    wl_shm_send_format(resource, WL_SHM_FORMAT_XRGB8888);
    std::cout << "[xwayland-bridge] Client bound wl_shm.\n";
}

void WaylandBridge::shmCreatePool(wl_client* client, [[maybe_unused]] wl_resource* resource,
                                   uint32_t id, int32_t fd, int32_t size) noexcept {
    wl_resource* pool_resource = wl_resource_create(client, &wl_shm_pool_interface, 1, id);
    auto* pool_state = new PoolState{ .fd = fd, .size = size };
    wl_resource_set_implementation(pool_resource, &shm_pool_implementation, pool_state,
        [](wl_resource* res) {
            auto* s = static_cast<PoolState*>(wl_resource_get_user_data(res));
            if (s->fd >= 0) close(s->fd);
            delete s;
        });
    std::cout << "[xwayland-bridge] SHM pool (FD: " << fd << ", size: " << size << ")\n";
}

void WaylandBridge::shmPoolCreateBuffer(wl_client* client, wl_resource* resource,
                                         uint32_t id, int32_t offset,
                                         int32_t width, int32_t height,
                                         int32_t stride, uint32_t format) noexcept {
    auto* pool = static_cast<PoolState*>(wl_resource_get_user_data(resource));
    wl_resource* buf = wl_resource_create(client, &wl_buffer_interface, 1, id);
    int buf_fd = fcntl(pool->fd, F_DUPFD_CLOEXEC, 0);
    auto* buf_state = new BufferState{ .fd = buf_fd,
                                       .width = width, .height = height,
                                       .stride = stride, .offset = offset,
                                       .format = format, .shm = true };
    wl_resource_set_implementation(buf, &buffer_implementation, buf_state, [](wl_resource* res) {
        auto* s = static_cast<BufferState*>(wl_resource_get_user_data(res));
        if (s->fd >= 0) close(s->fd);
        delete s;
    });
    std::cout << "[xwayland-bridge] SHM buffer: " << width << "x" << height << "\n";
}

void WaylandBridge::shmPoolResize(wl_client* /*client*/, wl_resource* resource,
                                   int32_t size) noexcept {
    static_cast<PoolState*>(wl_resource_get_user_data(resource))->size = size;
}

void WaylandBridge::shmPoolDestroy(wl_client* /*client*/, wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

// ============================================================
// wl_surface
// ============================================================

void WaylandBridge::surfaceDestroy(wl_client* /*client*/, wl_resource* resource) noexcept {
    wl_resource_destroy(resource); // triggers destructor lambda → removes from map
}

void WaylandBridge::surfaceFrame(wl_client* client, wl_resource* resource,
                                  uint32_t callback_id) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
    wl_resource* cb = wl_resource_create(client, &wl_callback_interface, 1, callback_id);
    if (!cb) { wl_client_post_no_memory(client); return; }
    // wl_callback only sends 'done', never receives requests. Gone (its client left),
    // it must leave the list waiting for the next flip.
    wl_resource_set_implementation(cb, nullptr, state ? state->bridge : nullptr, [](wl_resource* r) {
        if (auto* br = static_cast<WaylandBridge*>(wl_resource_get_user_data(r))) {
            auto& waiting = br->pending_frame_callbacks_;
            waiting.erase(std::remove(waiting.begin(), waiting.end(), r), waiting.end());
        }
    });
    if (state) state->frame_callbacks.push_back(cb);
}

// Follow the buffer a surface has pending, so it's forgotten if destroyed first.
static void watchPendingBuffer(SurfaceState* state, wl_resource* buffer) noexcept {
    if (state->watching_buffer) {
        wl_list_remove(&state->buffer_gone.link);
        state->watching_buffer = false;
    }
    if (!buffer) return;
    state->buffer_gone.notify = [](wl_listener* listener, void*) {
        SurfaceState* st = nullptr;
        st = wl_container_of(listener, st, buffer_gone);
        wl_list_remove(&st->buffer_gone.link);
        st->watching_buffer = false;
        st->pending_buffer = nullptr;
        st->attached_buffer_resource = nullptr;
    };
    wl_resource_add_destroy_listener(buffer, &state->buffer_gone);
    state->watching_buffer = true;
}

void WaylandBridge::surfaceAttach(wl_client* /*client*/, wl_resource* resource,
                                   wl_resource* buffer, int32_t /*x*/,
                                   int32_t /*y*/) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
    watchPendingBuffer(state, buffer);
    if (buffer) {
        state->pending_buffer           = static_cast<BufferState*>(
                                              wl_resource_get_user_data(buffer));
        state->attached_buffer_resource = buffer;
    } else {
        state->pending_buffer           = nullptr;
        state->attached_buffer_resource = nullptr;
    }
}

// The surface has lost the role that made it a window, menu or part of one, though
// the client can keep the surface itself and give it a new role later.
void WaylandBridge::surfaceGone(SurfaceState* state) noexcept {
    if (!state || !state->bridge || !state->bridge->ipc_connected_) return;
    shared::RenderMessage closed{};
    closed.surface_id_ = state->id;
    closed.status_ = shared::RenderMessageStatus::SurfaceClosed;
    (void)state->bridge->xserver_client_->sendMessage(
        {reinterpret_cast<const uint8_t*>(&closed), sizeof(closed)});
}

// The size a surface is shown at: what its viewport says, or its buffer's over its scale.
static std::pair<uint32_t, uint32_t> shownSize(const SurfaceState& s, const BufferState& buf) noexcept {
    const auto side = [&](int32_t viewport, int32_t pixels) {
        return static_cast<uint32_t>(viewport > 0 ? viewport : std::max(1, pixels / std::max(1, s.buffer_scale)));
    };
    return {side(s.viewport_dst_w, buf.width), side(s.viewport_dst_h, buf.height)};
}

// The compositor has no use for a client's pool: the client may shrink or rewrite
// it at any time. So each frame goes as a private copy in a memory file sealed
// against shrinking, in the byte order the compositor uploads (RGBA). The client
// can have its buffer back as soon as this returns.
void WaylandBridge::sendShmFrame(SurfaceState* state, BufferState* buf, float sub_x, float sub_y) noexcept {
    const int64_t w = buf->width, h = buf->height, stride = buf->stride, offset = buf->offset;
    if (w <= 0 || h <= 0 || stride < w * 4 || offset < 0 ||
        (buf->format != WL_SHM_FORMAT_ARGB8888 && buf->format != WL_SHM_FORMAT_XRGB8888))
        return;
    const int64_t need = offset + stride * (h - 1) + w * 4;
    struct stat st{};
    if (fstat(buf->fd, &st) != 0 || st.st_size < need) return;

    const size_t out_bytes = xserver::shmframe::frameBytes(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
    if (out_bytes == 0) return;
    int out = memfd_create("wayland-frame", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (out < 0) return;
    void* src = MAP_FAILED;
    void* dst = MAP_FAILED;
    if (ftruncate(out, static_cast<off_t>(out_bytes)) == 0) {
        src = mmap(nullptr, static_cast<size_t>(need), PROT_READ, MAP_SHARED, buf->fd, 0);
        dst = mmap(nullptr, out_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, out, 0);
    }
    if (src != MAP_FAILED && dst != MAP_FAILED) {
        const bool opaque = buf->format == WL_SHM_FORMAT_XRGB8888;
        auto* to = static_cast<uint8_t*>(dst);
        for (int64_t y = 0; y < h; ++y) {
            // Memory order B, G, R, A to R, G, B, A, a whole pixel at a time (the compiler
            // does several at once: at 200% there are four times as many).
            const uint8_t* from = static_cast<const uint8_t*>(src) + offset + y * stride;
            const uint32_t alpha = opaque ? 0xFF000000u : 0u;
            for (int64_t x = 0; x < w; ++x) {
                uint32_t p;
                std::memcpy(&p, from + x * 4, 4);
                p = (p & 0xFF00FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16) | alpha;
                std::memcpy(to + x * 4, &p, 4);
            }
            to += w * 4;
        }
        if (fcntl(out, F_ADD_SEALS, F_SEAL_SHRINK) == 0) {
            const auto [shown_w, shown_h] = shownSize(*state, *buf);
            shared::RenderMessage msg{
                .surface_id_    = state->id,
                .status_        = shared::RenderMessageStatus::ShmFrame,
                .width_         = static_cast<uint32_t>(w),
                .height_        = static_cast<uint32_t>(h),
                .stride_        = shared::kSized,
                .damage_x_      = sub_x,
                .damage_y_      = sub_y,
                .damage_width_  = static_cast<float>(shown_w),
                .damage_height_ = static_cast<float>(shown_h),
                .geom_x_        = state->geom_x,
                .geom_y_        = state->geom_y,
                .geom_w_        = state->geom_w,
                .geom_h_        = state->geom_h,
            };
            (void)state->bridge->xserver_client_->sendMessage(
                {reinterpret_cast<const uint8_t*>(&msg), sizeof(msg)}, out);
        }
    }
    if (src != MAP_FAILED) munmap(src, static_cast<size_t>(need));
    if (dst != MAP_FAILED) munmap(dst, out_bytes);
    close(out);
}

void WaylandBridge::surfaceSetBufferScale(wl_client* /*client*/, wl_resource* resource, int32_t scale) noexcept {
    if (scale < 1) {
        wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_SCALE, "a buffer's scale is at least 1");
        return;
    }
    if (auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(resource))) state->buffer_scale = scale;
}

uint32_t WaylandBridge::preferredScale() const noexcept {
    const float scale = output_infos_.empty() ? 1.0f : output_infos_[0].scale_;
    return static_cast<uint32_t>(std::lround(std::clamp(scale, 0.5f, 4.0f) * 120.0f));
}

int32_t WaylandBridge::pixels(size_t output_idx, int32_t logical) const noexcept {
    const float scale = output_idx < output_infos_.size() ? output_infos_[output_idx].scale_ : 1.0f;
    return static_cast<int32_t>(std::lround(static_cast<double>(logical) * (scale > 0.0f ? scale : 1.0f)));
}

int32_t WaylandBridge::wholeScale(size_t output_idx) const noexcept {
    const float scale = output_idx < output_infos_.size() ? output_infos_[output_idx].scale_ : 1.0f;
    return static_cast<int32_t>(std::ceil(std::clamp(scale, 1.0f, 4.0f) - 0.01f));
}

// Core commit logic: send pending buffer to xserver, release back to client.
// sub_x/sub_y are the committed subsurface offset (piggybacked on damage_x_/y_).
void WaylandBridge::applyCommit(SurfaceState* state, float sub_x, float sub_y) noexcept {
    if (!state->pending_buffer || !state->bridge) return;
    BufferState*   buf = state->pending_buffer;
    WaylandBridge* br  = state->bridge;

    if (br->ipc_connected_) {
        const auto [effective_w, effective_h] = shownSize(*state, *buf);
        // A program that says nothing of who draws the title bar may draw its own (GTK's do):
        // then its first frame has a shadow around the window. Two title bars otherwise.
        if (state->xdg_toplevel && !std::exchange(state->drawn, true) && !state->decoration &&
            state->geom_w > 0 && (state->geom_x > 0 || state->geom_y > 0))
            setOwnFrame(state, true);
        if (!state->entered && !br->per_output_resources_.empty()) {
            state->entered = true;
            for (wl_resource* out : br->per_output_resources_[0])
                if (wl_resource_get_client(out) == wl_resource_get_client(state->surface))
                    wl_surface_send_enter(state->surface, out);
        }

        if (buf->solid_color) {
            // Solid-color buffer: send SolidColor IPC — stride_ = ARGB, no fd
            shared::RenderMessage msg{
                .surface_id_    = state->id,
                .status_        = shared::RenderMessageStatus::SolidColor,
                .width_         = effective_w,
                .height_        = effective_h,
                .stride_        = buf->solid_argb,
                .damage_x_      = sub_x,
                .damage_y_      = sub_y,
                .damage_width_  = static_cast<float>(effective_w),
                .damage_height_ = static_cast<float>(effective_h)
            };
            std::span<const uint8_t> payload(reinterpret_cast<const uint8_t*>(&msg), sizeof(msg));
            (void)br->xserver_client_->sendMessage(payload);
        } else if (buf->shm) {
            sendShmFrame(state, buf, sub_x, sub_y);
        } else {
            shared::RenderMessage msg{
                .surface_id_    = state->id,
                .status_        = shared::RenderMessageStatus::FrameReady,
                .width_         = static_cast<uint32_t>(buf->width),
                .height_        = static_cast<uint32_t>(buf->height),
                .stride_        = shared::kSized,
                // Subsurfaces: damage_x_/y_ carry the committed position offset.
                // Normal surfaces: 0,0 (xserver uses full-surface damage).
                .damage_x_      = sub_x,
                .damage_y_      = sub_y,
                .damage_width_  = static_cast<float>(effective_w),
                .damage_height_ = static_cast<float>(effective_h),
                // xdg_surface window geometry (geom_w_ == 0 → not set)
                .geom_x_        = state->geom_x,
                .geom_y_        = state->geom_y,
                .geom_w_        = state->geom_w,
                .geom_h_        = state->geom_h,
            };
            std::span<const uint8_t> payload(reinterpret_cast<const uint8_t*>(&msg), sizeof(msg));
            (void)br->xserver_client_->sendMessage(payload, buf->fd);
        }
    }

    if (state->attached_buffer_resource)
        wl_buffer_send_release(state->attached_buffer_resource);

    // Move frame callbacks into the bridge-level pending list so they fire with the
    // presentation time the compositor reports (PresentFeedback IPC, 28 bytes). With
    // no compositor connection nothing would report it, so fire now.
    if (!state->frame_callbacks.empty()) {
        if (br->ipc_connected_) {
            auto& dst = br->pending_frame_callbacks_;
            dst.insert(dst.end(), state->frame_callbacks.begin(), state->frame_callbacks.end());
        } else {
            struct timespec ts{};
            clock_gettime(CLOCK_MONOTONIC, &ts);
            uint32_t ts_ms = static_cast<uint32_t>(ts.tv_sec) * 1000u
                           + static_cast<uint32_t>(ts.tv_nsec) / 1000000u;
            for (wl_resource* cb : state->frame_callbacks) {
                wl_callback_send_done(cb, ts_ms);
                wl_resource_destroy(cb);
            }
        }
        state->frame_callbacks.clear();
    }

    // wp_presentation_feedback resolved by DRM flip IPC (handleIpcMessage, 28 bytes).

    watchPendingBuffer(state, nullptr);
    state->pending_buffer           = nullptr;
    state->attached_buffer_resource = nullptr;
}

// What's drawn on a surface that's no window may be, or become, a pointer's picture: kept, as
// some draw it before they say so. (Bigger ones are a window's first frame.)
void WaylandBridge::keepPicture(SurfaceState* state) noexcept {
    if (state->xdg_surface || state->layer_surface || state->subsurface_resource) {
        state->picture = {};
        return;
    }
    const BufferState* buf = state->pending_buffer;
    if (!buf) return;
    state->picture.clear();
    const int64_t w = buf->width, h = buf->height, stride = buf->stride, offset = buf->offset;
    if (!buf->shm || w <= 0 || h <= 0 || w > 256 || h > 256 || stride < w * 4 || offset < 0 ||
        (buf->format != WL_SHM_FORMAT_ARGB8888 && buf->format != WL_SHM_FORMAT_XRGB8888)) return;
    std::vector<uint32_t> now(static_cast<size_t>(w * h));
    for (int64_t y = 0; y < h; ++y) {
        const auto row = static_cast<size_t>(w) * 4;
        if (::pread(buf->fd, now.data() + y * w, row, offset + y * stride) != static_cast<ssize_t>(row)) return;
    }
    if (buf->format == WL_SHM_FORMAT_XRGB8888)
        for (uint32_t& p : now) p |= 0xFF000000u;
    state->picture = std::move(now);
    state->picture_w = static_cast<int32_t>(w);
    state->picture_h = static_cast<int32_t>(h);
}

// Where a part of a window is: from the corner of what's shown of its parent. (Said from the
// corner of its buffer, which may have a shadow around the window.)
static std::pair<float, float> placeOf(SubsurfaceState& ss) noexcept {
    const auto* parent = ss.parent_resource ? static_cast<const SurfaceState*>(wl_resource_get_user_data(ss.parent_resource)) : nullptr;
    const bool geom = parent && parent->geom_w > 0;
    ss.told_x = ss.cur_x - (geom ? parent->geom_x : 0);
    ss.told_y = ss.cur_y - (geom ? parent->geom_y : 0);
    return {static_cast<float>(ss.told_x), static_cast<float>(ss.told_y)};
}

void WaylandBridge::surfaceCommit(wl_client* /*client*/, wl_resource* resource) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
    if (!state->bridge) return;
    WaylandBridge* br = state->bridge;
    state->through = state->through_next;

    keepPicture(state);
    if (state->no_window) {                    // (not a window: nothing is shown of it as one, and it's told so)
        if (br->cursor_surface_ == resource && state->attached_buffer_resource) br->showOwnPointer();
        if (state->attached_buffer_resource) wl_buffer_send_release(state->attached_buffer_resource);
        watchPendingBuffer(state, nullptr);
        state->pending_buffer = nullptr;
        state->attached_buffer_resource = nullptr;
        br->pending_frame_callbacks_.insert(br->pending_frame_callbacks_.end(), state->frame_callbacks.begin(), state->frame_callbacks.end());
        state->frame_callbacks.clear();
        return;
    }

    // Sync subsurface: cache commit; apply only when parent commits.
    if (state->subsurface_resource) {
        auto* ss = static_cast<SubsurfaceState*>(
            wl_resource_get_user_data(state->subsurface_resource));
        if (ss && ss->sync) {
            if (state->pending_buffer) ss->has_pending_commit = true;
            return; // don't send to xserver yet; don't release buffer
        }
        // Desync subsurface: apply immediately with current position.
        if (ss && state->pending_buffer) {
            ss->cur_x = ss->pending_x;
            ss->cur_y = ss->pending_y;
            const auto [x, y] = placeOf(*ss);
            applyCommit(state, x, y);
        }
        return;
    }

    // Layer-shell surface: handle configure flow then submit buffer.
    if (state->layer_surface) {
        auto* lss = static_cast<LayerSurfaceState*>(
            wl_resource_get_user_data(state->layer_surface));
        constexpr uint32_t ANCHOR_L = 4, ANCHOR_R = 8, ANCHOR_T = 1, ANCHOR_B = 2;

        if (!lss->configure_serial) {
            // First commit (no buffer expected): resolve size and send configure.
            uint32_t out_w = br->screen_width_, out_h = br->screen_height_;
            uint32_t cfg_w = lss->pending_w, cfg_h = lss->pending_h;
            if (cfg_w == 0)
                cfg_w = ((lss->anchor & ANCHOR_L) && (lss->anchor & ANCHOR_R))
                    ? out_w - static_cast<uint32_t>(lss->margin_left + lss->margin_right)
                    : out_w;
            if (cfg_h == 0)
                cfg_h = ((lss->anchor & ANCHOR_T) && (lss->anchor & ANCHOR_B))
                    ? out_h - static_cast<uint32_t>(lss->margin_top + lss->margin_bottom)
                    : out_h;
            lss->cfg_w = cfg_w;
            lss->cfg_h = cfg_h;
            lss->configure_serial = ++br->configure_serial_;
            zwlr_layer_surface_v1_send_configure(
                state->layer_surface, lss->configure_serial, cfg_w, cfg_h);
            return; // wait for ack_configure + buffer commit
        }

        if (!lss->acked || !state->pending_buffer) return;

        // Resolve anchor-based position in output-local coordinates.
        float out_w = static_cast<float>(br->screen_width_);
        float out_h = static_cast<float>(br->screen_height_);
        float cfg_w = static_cast<float>(lss->cfg_w);
        float cfg_h = static_cast<float>(lss->cfg_h);
        float x, y;

        if ((lss->anchor & ANCHOR_L) && (lss->anchor & ANCHOR_R))
            x = static_cast<float>(lss->margin_left);
        else if (lss->anchor & ANCHOR_L)
            x = static_cast<float>(lss->margin_left);
        else if (lss->anchor & ANCHOR_R)
            x = out_w - cfg_w - static_cast<float>(lss->margin_right);
        else
            x = (out_w - cfg_w) * 0.5f;

        if ((lss->anchor & ANCHOR_T) && (lss->anchor & ANCHOR_B))
            y = static_cast<float>(lss->margin_top);
        else if (lss->anchor & ANCHOR_T)
            y = static_cast<float>(lss->margin_top);
        else if (lss->anchor & ANCHOR_B)
            y = out_h - cfg_h - static_cast<float>(lss->margin_bottom);
        else
            y = (out_h - cfg_h) * 0.5f;

        if (!lss->registered && br->ipc_connected_) {
            // Notify xserver to register this layer surface at its resolved position.
            shared::RenderMessage msg{};
            msg.surface_id_ = state->id;
            msg.status_     = shared::RenderMessageStatus::LayerSurfaceCreated;
            msg.stride_     = lss->layer;  // layer index 0-3
            msg.damage_x_   = x;
            msg.damage_y_   = y;
            msg.width_      = lss->cfg_w;
            msg.height_     = lss->cfg_h;
            std::span<const uint8_t> payload(reinterpret_cast<const uint8_t*>(&msg), sizeof(msg));
            (void)br->xserver_client_->sendMessage(payload);
            lss->registered = true;
        }
        applyCommit(state, x, y);
        return;
    }

    // A popup goes where its positioner put it, relative to its parent.
    if (state->xdg_popup && state->pending_buffer) {
        auto* pop = static_cast<PopupState*>(wl_resource_get_user_data(state->xdg_popup));
        applyCommit(state, pop ? static_cast<float>(pop->x) : 0.0f, pop ? static_cast<float>(pop->y) : 0.0f);
    }

    // Normal surface (or desync-applied above): send to xserver.
    if (state->pending_buffer)
        applyCommit(state);

    // Drain pending sync-child commits in z-order.
    for (wl_resource* sub_res : state->subsurface_children) {
        auto* ss = static_cast<SubsurfaceState*>(wl_resource_get_user_data(sub_res));
        if (!ss || !ss->surface_resource) continue;
        auto* cs = static_cast<SurfaceState*>(wl_resource_get_user_data(ss->surface_resource));
        if (!cs) continue;
        ss->cur_x = ss->pending_x;             // (its place counts from here, with a new picture or not)
        ss->cur_y = ss->pending_y;
        const int32_t was_x = ss->told_x, was_y = ss->told_y;
        const auto [x, y] = placeOf(*ss);
        if (std::exchange(ss->has_pending_commit, false) && cs->pending_buffer) {
            applyCommit(cs, x, y);
        } else if ((was_x != ss->told_x || was_y != ss->told_y) && br->ipc_connected_) {
            shared::RenderMessage msg{};       // (one that's there already is only moved)
            msg.surface_id_ = cs->id;
            msg.status_     = shared::RenderMessageStatus::SubsurfaceCreated;
            msg.stride_     = state->id;
            msg.damage_x_   = x;
            msg.damage_y_   = y;
            (void)br->xserver_client_->sendMessage({reinterpret_cast<const uint8_t*>(&msg), sizeof(msg)});
        }
    }
}

// ============================================================
// wp_viewporter + wp_viewport
// ============================================================

void WaylandBridge::bindViewporter(wl_client* client, void* data,
                                    uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(client, &wp_viewporter_interface, version, id);
    wl_resource_set_implementation(res, &viewporter_implementation, data, nullptr);
}

void WaylandBridge::viewporterDestroy(wl_client* /*client*/,
                                       wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::viewporterGetViewport(wl_client* client, wl_resource* /*vp_res*/,
                                           uint32_t id, wl_resource* surface_res) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(surface_res));
    wl_resource* vp = wl_resource_create(client, &wp_viewport_interface, 1, id);
    // Store SurfaceState* so set_destination can update it directly
    wl_resource_set_implementation(vp, &viewport_implementation, state,
        [](wl_resource* r) {
            // On viewport destroy, clear destination so surface reverts to buffer size
            auto* s = static_cast<SurfaceState*>(wl_resource_get_user_data(r));
            if (s) { s->viewport_dst_w = -1; s->viewport_dst_h = -1; }
        });
}

void WaylandBridge::viewportDestroy(wl_client* /*client*/,
                                     wl_resource* resource) noexcept {
    wl_resource_destroy(resource); // destructor lambda above clears the viewport state
}

void WaylandBridge::viewportSetSource(wl_client* /*client*/, wl_resource* /*vp*/,
                                       wl_fixed_t /*x*/, wl_fixed_t /*y*/,
                                       wl_fixed_t /*w*/, wl_fixed_t /*h*/) noexcept {
    // Source crop region — accepted but not GPU-applied in this bridge implementation
}

void WaylandBridge::viewportSetDestination(wl_client* /*client*/, wl_resource* vp,
                                            int32_t width, int32_t height) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(vp));
    if (state) {
        state->viewport_dst_w = width;  // -1 means "unset" per protocol
        state->viewport_dst_h = height;
    }
}

// ============================================================
// wl_subcompositor + wl_subsurface
// ============================================================

void WaylandBridge::bindSubcompositor(wl_client* client, void* data,
                                       uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(client, &wl_subcompositor_interface, version, id);
    wl_resource_set_implementation(res, &subcompositor_implementation, data, nullptr);
}

void WaylandBridge::subcompositorDestroy(wl_client* /*client*/,
                                          wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::subcompositorGetSubsurface(wl_client* client, wl_resource* /*resource*/,
                                                uint32_t id,
                                                wl_resource* surface,
                                                wl_resource* parent) noexcept {
    auto* parent_state = static_cast<SurfaceState*>(wl_resource_get_user_data(parent));
    auto* surf_state   = static_cast<SurfaceState*>(wl_resource_get_user_data(surface));
    if (!parent_state || !surf_state || !surf_state->bridge) return;

    WaylandBridge* br = surf_state->bridge;

    // Create the wl_subsurface resource
    wl_resource* sub_res = wl_resource_create(client, &wl_subsurface_interface, 1, id);

    auto* ss = new SubsurfaceState{
        .bridge           = br,
        .surface_resource = surface,
        .parent_resource  = parent,
        .pending_x        = 0,
        .pending_y        = 0,
        .cur_x            = 0,
        .cur_y            = 0,
        .sync             = true,
        .has_pending_commit = false
    };

    wl_resource_set_implementation(sub_res, &subsurface_implementation, ss,
        [](wl_resource* r) {
            auto* s = static_cast<SubsurfaceState*>(wl_resource_get_user_data(r));
            if (!s) return;
            // Remove from parent's child list
            if (s->parent_resource) {
                auto* ps = static_cast<SurfaceState*>(
                    wl_resource_get_user_data(s->parent_resource));
                if (ps) {
                    auto& v = ps->subsurface_children;
                    v.erase(std::remove(v.begin(), v.end(), r), v.end());
                }
            }
            // Clear subsurface role from the surface
            if (s->surface_resource) {
                auto* cs = static_cast<SurfaceState*>(
                    wl_resource_get_user_data(s->surface_resource));
                if (cs) {
                    cs->subsurface_resource = nullptr;
                    surfaceGone(cs);      // Chromium keeps the surface for its next dropdown
                }
            }
            delete s;
        });

    // Assign subsurface role to the surface
    surf_state->subsurface_resource = sub_res;
    // Register as a child of the parent (appended = topmost z-order)
    parent_state->subsurface_children.push_back(sub_res);

    // Notify xserver: SubsurfaceCreated — stride_ = parent_id, damage_x_/y_ = initial offset
    if (br->ipc_connected_) {
        shared::RenderMessage msg{};
        msg.surface_id_ = surf_state->id;
        msg.status_     = shared::RenderMessageStatus::SubsurfaceCreated;
        msg.stride_     = parent_state->id; // parent_id
        msg.damage_x_   = 0.0f;
        msg.damage_y_   = 0.0f;
        std::span<const uint8_t> payload(
            reinterpret_cast<const uint8_t*>(&msg), sizeof(msg));
        (void)br->xserver_client_->sendMessage(payload);
    }

    std::cout << "[xwayland-bridge] Subsurface created (surface=" << surf_state->id
              << " parent=" << parent_state->id << ")\n";
}

void WaylandBridge::subsurfaceDestroy(wl_client* /*client*/,
                                       wl_resource* resource) noexcept {
    wl_resource_destroy(resource); // triggers destructor above
}

void WaylandBridge::subsurfaceSetPosition(wl_client* /*client*/, wl_resource* resource,
                                           int32_t x, int32_t y) noexcept {
    auto* ss = static_cast<SubsurfaceState*>(wl_resource_get_user_data(resource));
    if (!ss) return;
    // Position becomes effective on the next commit (sync: parent commit; desync: self commit)
    ss->pending_x = x;
    ss->pending_y = y;
}

void WaylandBridge::subsurfacePlaceAbove(wl_client* /*client*/, wl_resource* resource,
                                          wl_resource* sibling) noexcept {
    auto* ss = static_cast<SubsurfaceState*>(wl_resource_get_user_data(resource));
    if (!ss || !ss->parent_resource) return;
    auto* ps = static_cast<SurfaceState*>(wl_resource_get_user_data(ss->parent_resource));
    if (!ps) return;
    auto& v = ps->subsurface_children;
    // Move this subsurface just above the sibling in the z-order list
    auto self_it    = std::find(v.begin(), v.end(), resource);
    auto sibling_it = std::find(v.begin(), v.end(), sibling);
    if (self_it == v.end() || sibling_it == v.end()) return;
    wl_resource* tmp = *self_it;
    v.erase(self_it);
    sibling_it = std::find(v.begin(), v.end(), sibling);
    v.insert(sibling_it + 1, tmp);
}

void WaylandBridge::subsurfacePlaceBelow(wl_client* /*client*/, wl_resource* resource,
                                          wl_resource* sibling) noexcept {
    auto* ss = static_cast<SubsurfaceState*>(wl_resource_get_user_data(resource));
    if (!ss || !ss->parent_resource) return;
    auto* ps = static_cast<SurfaceState*>(wl_resource_get_user_data(ss->parent_resource));
    if (!ps) return;
    auto& v = ps->subsurface_children;
    auto self_it    = std::find(v.begin(), v.end(), resource);
    auto sibling_it = std::find(v.begin(), v.end(), sibling);
    if (self_it == v.end() || sibling_it == v.end()) return;
    wl_resource* tmp = *self_it;
    v.erase(self_it);
    sibling_it = std::find(v.begin(), v.end(), sibling);
    v.insert(sibling_it, tmp);
}

void WaylandBridge::subsurfaceSetSync(wl_client* /*client*/,
                                       wl_resource* resource) noexcept {
    auto* ss = static_cast<SubsurfaceState*>(wl_resource_get_user_data(resource));
    if (ss) ss->sync = true;
}

void WaylandBridge::subsurfaceSetDesync(wl_client* /*client*/,
                                         wl_resource* resource) noexcept {
    auto* ss = static_cast<SubsurfaceState*>(wl_resource_get_user_data(resource));
    if (!ss) return;
    ss->sync = false;
    // If there's a cached commit from when we were in sync mode, apply it now
    if (ss->has_pending_commit && ss->surface_resource) {
        auto* cs = static_cast<SurfaceState*>(
            wl_resource_get_user_data(ss->surface_resource));
        if (cs && cs->pending_buffer) {
            ss->cur_x = ss->pending_x;
            ss->cur_y = ss->pending_y;
            const auto [x, y] = placeOf(*ss);
            applyCommit(cs, x, y);
        }
        ss->has_pending_commit = false;
    }
}

// ============================================================
// wp_single_pixel_buffer_manager_v1
// ============================================================

void WaylandBridge::bindSinglePixelBufferManager(wl_client* client, void* data,
                                                   uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(client,
        &wp_single_pixel_buffer_manager_v1_interface, version, id);
    wl_resource_set_implementation(res, &spbm_implementation, data, nullptr);
}

void WaylandBridge::spbmDestroy(wl_client* /*client*/,
                                 wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::spbmCreateU32RgbaBuffer(wl_client* client, wl_resource* /*mgr*/,
                                              uint32_t id,
                                              uint32_t r, uint32_t g,
                                              uint32_t b, uint32_t a) noexcept {
    // Convert [0, UINT32_MAX] → [0, 255] by taking the top 8 bits.
    uint8_t r8 = static_cast<uint8_t>(r >> 24);
    uint8_t g8 = static_cast<uint8_t>(g >> 24);
    uint8_t b8 = static_cast<uint8_t>(b >> 24);
    uint8_t a8 = static_cast<uint8_t>(a >> 24);
    uint32_t argb = (static_cast<uint32_t>(a8) << 24)
                  | (static_cast<uint32_t>(r8) << 16)
                  | (static_cast<uint32_t>(g8) <<  8)
                  |  static_cast<uint32_t>(b8);

    auto* buf = new BufferState{};
    buf->width       = 1;
    buf->height      = 1;
    buf->solid_color = true;
    buf->solid_argb  = argb;

    wl_resource* buffer_res = wl_resource_create(client, &wl_buffer_interface, 1, id);
    wl_resource_set_implementation(buffer_res, &buffer_implementation, buf,
        [](wl_resource* res) {
            delete static_cast<BufferState*>(wl_resource_get_user_data(res));
        });
}

} // namespace fbx::xwayland
