// The screen: wl_output, xdg_output, fractional scale, presentation times, and pictures of it
// (zwlr_screencopy_manager_v1).

#include "bridge_common.h"

namespace fbx::xwayland {

static const struct wl_output_interface output_implementation = {
    .release = [](wl_client*, wl_resource* r) noexcept { wl_resource_destroy(r); }
};

static const struct zxdg_output_v1_interface xdg_output_implementation = {
    .destroy = WaylandBridge::xdgOutputDestroy
};

static const struct zxdg_output_manager_v1_interface xdg_output_manager_implementation = {
    .destroy        = WaylandBridge::xdgOutputManagerDestroy,
    .get_xdg_output = WaylandBridge::xdgOutputManagerGetXdgOutput
};

static const struct wp_fractional_scale_manager_v1_interface fractional_scale_manager_implementation = {
    .destroy              = WaylandBridge::fractionalScaleManagerDestroy,
    .get_fractional_scale = WaylandBridge::fractionalScaleManagerGetFractionalScale
};

static const struct wp_fractional_scale_v1_interface fractional_scale_implementation = {
    .destroy = WaylandBridge::fractionalScaleDestroy
};

static const struct wp_presentation_interface presentation_implementation = {
    .destroy  = WaylandBridge::presentationDestroy,
    .feedback = WaylandBridge::presentationFeedback
};

static const struct zwlr_screencopy_frame_v1_interface screencopy_frame_implementation = {
    .copy             = WaylandBridge::screencopyFrameCopy,
    .destroy          = WaylandBridge::screencopyFrameDestroy,
    .copy_with_damage = WaylandBridge::screencopyFrameCopyWithDamage
};

static const struct zwlr_screencopy_manager_v1_interface screencopy_manager_implementation = {
    .capture_output        = WaylandBridge::screencopyManagerCaptureOutput,
    .capture_output_region = WaylandBridge::screencopyManagerCaptureOutputRegion,
    .destroy               = WaylandBridge::screencopyManagerDestroy
};

// ============================================================
// wl_output
// ============================================================

void WaylandBridge::bindOutput(wl_client* client, void* data,
                                uint32_t version, uint32_t id) noexcept {
    auto* gd   = static_cast<OutputGlobalData*>(data);
    auto* self = gd->bridge;
    uint32_t idx = gd->output_idx;

    wl_resource* resource = wl_resource_create(client, &wl_output_interface, version, id);
    wl_resource_set_implementation(resource, &output_implementation, data,
        [](wl_resource* res) {
            auto* gd = static_cast<OutputGlobalData*>(wl_resource_get_user_data(res));
            if (!gd || !gd->bridge) return;
            auto& v = gd->bridge->per_output_resources_[gd->output_idx];
            v.erase(std::remove(v.begin(), v.end(), res), v.end());
        });

    if (idx < self->per_output_resources_.size())
        self->per_output_resources_[idx].push_back(resource);

    // Determine geometry from stored output info
    int32_t w = static_cast<int32_t>(self->screen_width_);
    int32_t h = static_cast<int32_t>(self->screen_height_);
    int32_t x = 0;
    if (idx < self->output_infos_.size()) {
        w = static_cast<int32_t>(self->output_infos_[idx].width_);
        h = static_cast<int32_t>(self->output_infos_[idx].height_);
        x = static_cast<int32_t>(self->output_infos_[idx].x_offset_);
    }
    uint32_t refresh_hz = (idx < self->output_infos_.size())
        ? self->output_infos_[idx].refresh_hz_ : 60;

    wl_output_send_geometry(resource,
        x, 0,       // global canvas position (x_offset, 0)
        527, 296,   // physical size in mm (~24" display)
        WL_OUTPUT_SUBPIXEL_UNKNOWN,
        "freebsd-x", "Virtual Output",
        WL_OUTPUT_TRANSFORM_NORMAL);

    wl_output_send_mode(resource,
        WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED,
        self->pixels(idx, w), self->pixels(idx, h),
        static_cast<int32_t>(refresh_hz * 1000));

    if (version >= 2) {
        wl_output_send_scale(resource, self->wholeScale(idx));
        wl_output_send_done(resource);
    }

    std::cout << "[xwayland-bridge] Client bound wl_output[" << idx << "] ("
              << w << "x" << h << " @" << x << ").\n";
}

void WaylandBridge::setOutputLayout(const std::vector<shared::DisplayOutputInfo>& outputs) noexcept {
    size_t new_count = outputs.size();
    size_t old_count = output_globals_.size();

    // 1. Remove excess globals (outputs removed on unplug)
    for (size_t i = new_count; i < old_count; ++i) {
        if (output_globals_[i]) {
            wl_global_destroy(output_globals_[i]);
            output_globals_[i] = nullptr;
        }
        // Resources that were bound to this global remain valid until the client releases them;
        // their destructor will try to erase from per_output_resources_[i] which is fine.
    }
    output_globals_.resize(new_count, nullptr);
    output_global_data_.resize(new_count);
    per_output_resources_.resize(new_count);
    per_output_xdg_resources_.resize(new_count);
    output_infos_.assign(outputs.begin(), outputs.end());

    // 2. Create globals for new outputs
    for (size_t i = old_count; i < new_count; ++i) {
        auto gd = std::make_unique<OutputGlobalData>(OutputGlobalData{this, static_cast<uint32_t>(i)});
        output_globals_[i] = wl_global_create(display_.get(), &wl_output_interface,
                                               3, gd.get(), WaylandBridge::bindOutput);
        output_global_data_[i] = std::move(gd);
    }

    // 3. Update existing bound resources with new dimensions
    for (size_t i = 0; i < std::min(old_count, new_count); ++i) {
        int32_t w = static_cast<int32_t>(outputs[i].width_);
        int32_t h = static_cast<int32_t>(outputs[i].height_);
        int32_t x = static_cast<int32_t>(outputs[i].x_offset_);
        uint32_t mhz = outputs[i].refresh_hz_ * 1000;

        for (wl_resource* res : per_output_resources_[i]) {
            wl_output_send_geometry(res, x, 0, 527, 296,
                WL_OUTPUT_SUBPIXEL_UNKNOWN, "freebsd-x", "Virtual Output",
                WL_OUTPUT_TRANSFORM_NORMAL);
            wl_output_send_mode(res,
                WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED,
                pixels(i, w), pixels(i, h), static_cast<int32_t>(mhz));
            if (wl_resource_get_version(res) >= 2) {
                wl_output_send_scale(res, wholeScale(i));
                wl_output_send_done(res);
            }
        }

        // Also update any zxdg_output_v1 resources for this output
        for (wl_resource* xres : per_output_xdg_resources_[i]) {
            zxdg_output_v1_send_logical_position(xres, x, 0);
            zxdg_output_v1_send_logical_size(xres, w, h);
            uint32_t xver = wl_resource_get_version(xres);
            if (xver >= 2) {
                char name_buf[24];
                std::snprintf(name_buf, sizeof(name_buf), "Output-%zu", i);
                zxdg_output_v1_send_name(xres, name_buf);
                zxdg_output_v1_send_description(xres, "freebsd-x Virtual Output");
            }
            // In protocol v3+ wl_output.done replaces zxdg_output_v1.done;
            // for v1/v2 we must send it ourselves.
            if (xver < 3)
                zxdg_output_v1_send_done(xres);
        }
    }

    // Update primary dimensions (used by SurfaceReady path)
    if (!outputs.empty()) {
        screen_width_  = outputs[0].width_;
        screen_height_ = outputs[0].height_;
    }

    wl_display_flush_clients(display_.get());

    // Windows are drawn at the first output's scale: tell those who draw at any.
    for (auto& [sid, sres] : surface_resources_) {
        auto* ss = static_cast<SurfaceState*>(wl_resource_get_user_data(sres));
        if (ss && ss->fractional_scale_res)
            wp_fractional_scale_v1_send_preferred_scale(ss->fractional_scale_res, preferredScale());
    }
    wl_display_flush_clients(display_.get());

    std::cout << "[xwayland-bridge] setOutputLayout: " << new_count << " output(s)\n";
    for (size_t i = 0; i < new_count; ++i) {
        std::cout << "  [" << i << "] " << outputs[i].width_ << "x" << outputs[i].height_
                  << " @x=" << outputs[i].x_offset_ << "\n";
    }
}

// ============================================================
// zxdg_output_manager_v1 + zxdg_output_v1
// ============================================================

void WaylandBridge::bindXdgOutputManager(wl_client* client, void* data,
                                          uint32_t version, uint32_t id) noexcept {
    wl_resource* resource = wl_resource_create(
        client, &zxdg_output_manager_v1_interface, version, id);
    wl_resource_set_implementation(resource, &xdg_output_manager_implementation, data, nullptr);
    std::cout << "[xwayland-bridge] Client bound zxdg_output_manager_v1 (v" << version << ").\n";
}

void WaylandBridge::xdgOutputManagerDestroy(wl_client* /*client*/,
                                             wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::xdgOutputManagerGetXdgOutput(wl_client* client, wl_resource* manager_res,
                                                  uint32_t id, wl_resource* output_res) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(manager_res));

    // Determine which physical output this wl_output resource belongs to
    uint32_t output_idx = 0;
    auto* gd = static_cast<OutputGlobalData*>(wl_resource_get_user_data(output_res));
    if (gd) output_idx = gd->output_idx;

    uint32_t mgr_version = wl_resource_get_version(manager_res);
    wl_resource* xdg_out = wl_resource_create(
        client, &zxdg_output_v1_interface, mgr_version, id);

    auto* xd = new XdgOutputData{self, output_idx};
    wl_resource_set_implementation(xdg_out, &xdg_output_implementation, xd,
        [](wl_resource* res) {
            auto* d = static_cast<XdgOutputData*>(wl_resource_get_user_data(res));
            if (d && d->bridge && d->output_idx < d->bridge->per_output_xdg_resources_.size()) {
                auto& v = d->bridge->per_output_xdg_resources_[d->output_idx];
                v.erase(std::remove(v.begin(), v.end(), res), v.end());
            }
            delete d;
        });

    if (output_idx < self->per_output_xdg_resources_.size())
        self->per_output_xdg_resources_[output_idx].push_back(xdg_out);

    // Send initial geometry
    int32_t x = 0, w = static_cast<int32_t>(self->screen_width_),
                    h = static_cast<int32_t>(self->screen_height_);
    if (output_idx < self->output_infos_.size()) {
        x = static_cast<int32_t>(self->output_infos_[output_idx].x_offset_);
        w = static_cast<int32_t>(self->output_infos_[output_idx].width_);
        h = static_cast<int32_t>(self->output_infos_[output_idx].height_);
    }

    zxdg_output_v1_send_logical_position(xdg_out, x, 0);
    zxdg_output_v1_send_logical_size(xdg_out, w, h);
    if (mgr_version >= 2) {
        char name_buf[24];
        std::snprintf(name_buf, sizeof(name_buf), "Output-%u", output_idx);
        zxdg_output_v1_send_name(xdg_out, name_buf);
        zxdg_output_v1_send_description(xdg_out, "freebsd-x Virtual Output");
    }
    if (mgr_version < 3)
        zxdg_output_v1_send_done(xdg_out);
    // v3+: wl_output.done (already sent by bindOutput) acts as the synchronisation event

    std::cout << "[xwayland-bridge] zxdg_output_v1 created for output[" << output_idx
              << "] (" << w << "x" << h << " @x=" << x << ")\n";
}

void WaylandBridge::xdgOutputDestroy(wl_client* /*client*/,
                                      wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

// ============================================================
// zwlr_screencopy_manager_v1 + zwlr_screencopy_frame_v1
// ============================================================

void WaylandBridge::bindScreencopyManager(wl_client* client, void* data,
                                           uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(
        client, &zwlr_screencopy_manager_v1_interface, version, id);
    wl_resource_set_implementation(res, &screencopy_manager_implementation, data, nullptr);
    std::cout << "[xwayland-bridge] Client bound zwlr_screencopy_manager_v1.\n";
}

void WaylandBridge::screencopyManagerDestroy(wl_client* /*client*/,
                                              wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::screencopyManagerCaptureOutput(wl_client* client, wl_resource* manager_res,
                                                    uint32_t id, int32_t /*overlay_cursor*/,
                                                    wl_resource* output_res) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(manager_res));

    uint32_t output_idx = 0;
    if (auto* gd = static_cast<OutputGlobalData*>(wl_resource_get_user_data(output_res)))
        output_idx = gd->output_idx;

    uint32_t w = self->screen_width_, h = self->screen_height_;
    if (output_idx < self->output_infos_.size()) {
        w = self->output_infos_[output_idx].width_;
        h = self->output_infos_[output_idx].height_;
    }
    w = static_cast<uint32_t>(self->pixels(output_idx, static_cast<int32_t>(w)));
    h = static_cast<uint32_t>(self->pixels(output_idx, static_cast<int32_t>(h)));
    uint32_t stride = w * 4; // XRGB8888 — 4 bytes per pixel

    uint32_t ver = wl_resource_get_version(manager_res);
    wl_resource* frame_res = wl_resource_create(
        client, &zwlr_screencopy_frame_v1_interface, ver, id);

    auto* fd = new ScreencopyFrameData{self, output_idx, w, h, stride};
    wl_resource_set_implementation(frame_res, &screencopy_frame_implementation, fd,
        [](wl_resource* res) {
            delete static_cast<ScreencopyFrameData*>(wl_resource_get_user_data(res));
        });

    zwlr_screencopy_frame_v1_send_buffer(frame_res, WL_SHM_FORMAT_XRGB8888, w, h, stride);
    if (ver >= 3)
        zwlr_screencopy_frame_v1_send_buffer_done(frame_res);
    wl_display_flush_clients(self->display_.get());

    std::cout << "[xwayland-bridge] screencopy frame for output[" << output_idx
              << "] " << w << "x" << h << "\n";
}

void WaylandBridge::screencopyManagerCaptureOutputRegion(wl_client* client, wl_resource* manager_res,
                                                          uint32_t id, int32_t overlay_cursor,
                                                          wl_resource* output_res,
                                                          int32_t /*x*/, int32_t /*y*/,
                                                          int32_t /*width*/, int32_t /*height*/) noexcept {
    // Capture the full output — region clipping not needed for our use-case.
    screencopyManagerCaptureOutput(client, manager_res, id, overlay_cursor, output_res);
}

void WaylandBridge::screencopyFrameDestroy(wl_client* /*client*/,
                                            wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::screencopyFrameCopy(wl_client* /*client*/, wl_resource* frame_res,
                                         wl_resource* buffer_res) noexcept {
    auto* fd_data = static_cast<ScreencopyFrameData*>(wl_resource_get_user_data(frame_res));
    if (!fd_data || !fd_data->bridge) return;
    auto* self = fd_data->bridge;

    auto* buf = static_cast<BufferState*>(wl_resource_get_user_data(buffer_res));
    if (!buf || buf->fd < 0) {
        zwlr_screencopy_frame_v1_send_failed(frame_res);
        return;
    }

    int dup_fd = fcntl(buf->fd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) {
        zwlr_screencopy_frame_v1_send_failed(frame_res);
        return;
    }

    uint32_t stride = (buf->stride > 0) ? static_cast<uint32_t>(buf->stride)
                                        : fd_data->stride;
    self->pending_screencopy_ = PendingScreencopy{
        .frame_resource    = frame_res,
        .client_shm_fd     = dup_fd,
        .client_shm_offset = buf->offset,
        .copy_stride       = stride,
        .copy_height       = static_cast<uint32_t>(buf->height)
    };

    if (self->ipc_connected_) {
        shared::XBusMessage msg{};
        std::strncpy(msg.service_name_, "com.freebsdx.Screencopy",
                     sizeof(msg.service_name_) - 1);
        msg.opcode_ = 0x01;
        shared::ScreencopyCaptureRequest req{ .output_idx_ = fd_data->output_idx };
        std::memcpy(msg.payload_, &req, sizeof(req));
        std::span<const uint8_t> span(reinterpret_cast<const uint8_t*>(&msg), sizeof(msg));
        (void)self->xserver_client_->sendMessage(span);
    } else {
        // Offline: send a failure immediately
        zwlr_screencopy_frame_v1_send_failed(frame_res);
        ::close(dup_fd);
        self->pending_screencopy_.reset();
    }
}

void WaylandBridge::screencopyFrameCopyWithDamage(wl_client* client, wl_resource* frame_res,
                                                   wl_resource* buffer_res) noexcept {
    // Treat the same as a full copy — damage information not tracked separately.
    screencopyFrameCopy(client, frame_res, buffer_res);
}

// ============================================================
// wp_presentation + wp_presentation_feedback
// ============================================================

void WaylandBridge::bindPresentation(wl_client* client, void* data,
                                      uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(
        client, &wp_presentation_interface, version, id);
    wl_resource_set_implementation(res, &presentation_implementation, data, nullptr);
    // Advertise CLOCK_MONOTONIC (1) so clients know which clock our timestamps use
    wp_presentation_send_clock_id(res, CLOCK_MONOTONIC);
    std::cout << "[xwayland-bridge] Client bound wp_presentation.\n";
}

void WaylandBridge::presentationDestroy(wl_client* /*client*/,
                                         wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::presentationFeedback(wl_client* client, wl_resource* pres_res,
                                          wl_resource* surface_res, uint32_t id) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(pres_res));

    // Resolve surface_id from the SurfaceState attached to this wl_surface resource
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(surface_res));
    if (!state) return; // surface already destroyed

    // wp_presentation_feedback has no requests — null implementation
    wl_resource* fb = wl_resource_create(
        client, &wp_presentation_feedback_interface,
        wl_resource_get_version(pres_res), id);

    auto* fbd = new PresentationFeedbackData{self, state->id};
    wl_resource_set_implementation(fb, nullptr, fbd,
        [](wl_resource* r) {
            auto* d = static_cast<PresentationFeedbackData*>(wl_resource_get_user_data(r));
            // Remove from pending map if not yet resolved
            if (d && d->bridge) {
                auto it = d->bridge->pending_feedbacks_.find(d->surface_id);
                if (it != d->bridge->pending_feedbacks_.end()) {
                    auto& v = it->second;
                    v.erase(std::remove(v.begin(), v.end(), r), v.end());
                    if (v.empty()) d->bridge->pending_feedbacks_.erase(it);
                }
            }
            delete d;
        });

    self->pending_feedbacks_[state->id].push_back(fb);
}

// ============================================================
// wp_fractional_scale_manager_v1 + wp_fractional_scale_v1
// ============================================================

void WaylandBridge::bindFractionalScaleManager(wl_client* client, void* data,
                                                uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(client, &wp_fractional_scale_manager_v1_interface,
                                           static_cast<int>(version), id);
    wl_resource_set_implementation(res, &fractional_scale_manager_implementation, data, nullptr);
}

void WaylandBridge::fractionalScaleManagerDestroy(wl_client* /*client*/,
                                                   wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::fractionalScaleManagerGetFractionalScale(wl_client* client,
                                                              wl_resource* manager,
                                                              uint32_t id,
                                                              wl_resource* surface_res) noexcept {
    auto* br = static_cast<WaylandBridge*>(wl_resource_get_user_data(manager));
    auto* ss = static_cast<SurfaceState*>(wl_resource_get_user_data(surface_res));
    if (!ss) return;

    if (ss->fractional_scale_res) {
        wl_resource_post_error(manager,
            WP_FRACTIONAL_SCALE_MANAGER_V1_ERROR_FRACTIONAL_SCALE_EXISTS,
            "wp_fractional_scale_v1 already exists for this surface");
        return;
    }

    auto* fss = new FractionalScaleState{br, ss};
    wl_resource* fs_res = wl_resource_create(client, &wp_fractional_scale_v1_interface, 1, id);
    wl_resource_set_implementation(fs_res, &fractional_scale_implementation, fss,
        [](wl_resource* r) {
            delete static_cast<FractionalScaleState*>(wl_resource_get_user_data(r));
        });
    ss->fractional_scale_res = fs_res;

    wp_fractional_scale_v1_send_preferred_scale(fs_res, br->preferredScale());
}

void WaylandBridge::fractionalScaleDestroy(wl_client* /*client*/,
                                            wl_resource* resource) noexcept {
    auto* fss = static_cast<FractionalScaleState*>(wl_resource_get_user_data(resource));
    if (fss && fss->surface_state)
        fss->surface_state->fractional_scale_res = nullptr;
    wl_resource_destroy(resource);
}

} // namespace fbx::xwayland
