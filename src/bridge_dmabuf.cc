// Buffers in graphics memory: zwp_linux_dmabuf_v1 and Mesa's wl_drm.

#include "bridge_common.h"

namespace fbx::xwayland {

static const struct zwp_linux_buffer_params_v1_interface dmabuf_params_implementation = {
    .destroy       = WaylandBridge::dmabufParamsDestroy,
    .add           = WaylandBridge::dmabufParamsAdd,
    .create        = WaylandBridge::dmabufParamsCreate,
    .create_immed  = WaylandBridge::dmabufParamsCreateImmed
};

static const struct zwp_linux_dmabuf_v1_interface dmabuf_implementation = {
    .destroy              = WaylandBridge::dmabufDestroy,
    .create_params        = WaylandBridge::dmabufCreateParams,
    .get_default_feedback = WaylandBridge::dmabufGetDefaultFeedback,
    .get_surface_feedback = WaylandBridge::dmabufGetSurfaceFeedback
};

static const struct zwp_linux_dmabuf_feedback_v1_interface dmabuf_feedback_implementation = {
    .destroy = WaylandBridge::dmabufFeedbackDestroy
};

static const struct wl_drm_interface wl_drm_implementation = {
    .authenticate        = WaylandBridge::wlDrmAuthenticate,
    .create_buffer       = WaylandBridge::wlDrmCreateBuffer,
    .create_planar_buffer = WaylandBridge::wlDrmCreatePlanarBuffer,
    .create_prime_buffer = WaylandBridge::wlDrmCreatePrimeBuffer
};

// ============================================================
// zwp_linux_dmabuf_v1
// ============================================================

void WaylandBridge::bindLinuxDmabuf(wl_client* client, void* data,
                                     uint32_t version, uint32_t id) noexcept {
    wl_resource* resource = wl_resource_create(
        client, &zwp_linux_dmabuf_v1_interface, version, id);
    wl_resource_set_implementation(resource, &dmabuf_implementation, data, nullptr);
    // Deprecated format/modifier events: must not be sent for v4+ clients
    if (version < 4) {
        zwp_linux_dmabuf_v1_send_format(resource, 0x34325241u); // DRM_FORMAT_ARGB8888
        zwp_linux_dmabuf_v1_send_format(resource, 0x34325258u); // DRM_FORMAT_XRGB8888
    }
    std::cout << "[xwayland-bridge] Client bound zwp_linux_dmabuf_v1 (v" << version << ").\n";
}

// ---- dmabuf feedback format table (one-time setup in init) ----

struct DmabufFormatEntry {
    uint32_t format;
    uint32_t padding; // must be 0
    uint64_t modifier;
};

void WaylandBridge::initDmabufFeedback() noexcept {
    static const DmabufFormatEntry entries[] = {
        {0x34325258u, 0u, 0ULL}, // DRM_FORMAT_XRGB8888 + DRM_FORMAT_MOD_LINEAR
        {0x34325241u, 0u, 0ULL}, // DRM_FORMAT_ARGB8888 + DRM_FORMAT_MOD_LINEAR
    };
    const uint32_t size = sizeof(entries);

    int fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (fd < 0) {
        std::cerr << "[xwayland-bridge] dmabuf feedback: shm_open failed: "
                  << strerror(errno) << "\n";
        return;
    }
    if (ftruncate(fd, static_cast<off_t>(size)) < 0) { close(fd); return; }
    void* ptr = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) { close(fd); return; }
    std::memcpy(ptr, entries, size);
    munmap(ptr, size);

    dmabuf_feedback_table_fd_   = fd;
    dmabuf_feedback_table_size_ = size;

    // Discover DRM render node dev_t so Mesa can stat it and find a match
    struct ::stat st{};
    if (::stat("/dev/dri/renderD128", &st) == 0 ||
        ::stat("/dev/drm/128",         &st) == 0) {
        dmabuf_main_device_ = static_cast<uint64_t>(st.st_rdev);
    }
    std::cout << "[xwayland-bridge] dmabuf feedback ready ("
              << (size / sizeof(DmabufFormatEntry))
              << " entries, dev=" << dmabuf_main_device_ << ").\n";
}

void WaylandBridge::sendDmabufFeedback(wl_resource* res) noexcept {
    if (dmabuf_feedback_table_fd_ < 0) {
        zwp_linux_dmabuf_feedback_v1_send_done(res);
        return;
    }
    zwp_linux_dmabuf_feedback_v1_send_format_table(
        res, dmabuf_feedback_table_fd_, dmabuf_feedback_table_size_);

    wl_array dev_arr; wl_array_init(&dev_arr);
    auto* devp = static_cast<uint64_t*>(wl_array_add(&dev_arr, sizeof(uint64_t)));
    *devp = dmabuf_main_device_;
    zwp_linux_dmabuf_feedback_v1_send_main_device(res, &dev_arr);
    zwp_linux_dmabuf_feedback_v1_send_tranche_target_device(res, &dev_arr);
    wl_array_release(&dev_arr);

    uint32_t n = dmabuf_feedback_table_size_ / sizeof(DmabufFormatEntry);
    wl_array idx_arr; wl_array_init(&idx_arr);
    for (uint32_t i = 0; i < n; ++i) {
        auto* idx = static_cast<uint16_t*>(wl_array_add(&idx_arr, sizeof(uint16_t)));
        *idx = static_cast<uint16_t>(i);
    }
    zwp_linux_dmabuf_feedback_v1_send_tranche_formats(res, &idx_arr);
    wl_array_release(&idx_arr);

    zwp_linux_dmabuf_feedback_v1_send_tranche_flags(res, 0); // render tranche
    zwp_linux_dmabuf_feedback_v1_send_tranche_done(res);
    zwp_linux_dmabuf_feedback_v1_send_done(res);
}

void WaylandBridge::dmabufFeedbackDestroy(wl_client* /*client*/,
                                           wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::dmabufGetDefaultFeedback(wl_client* client, wl_resource* res,
                                              uint32_t id) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(res));
    wl_resource* fb = wl_resource_create(
        client, &zwp_linux_dmabuf_feedback_v1_interface, 1, id);
    wl_resource_set_implementation(fb, &dmabuf_feedback_implementation, self, nullptr);
    self->sendDmabufFeedback(fb);
}

void WaylandBridge::dmabufGetSurfaceFeedback(wl_client* client, wl_resource* res,
                                              uint32_t id,
                                              wl_resource* /*surface*/) noexcept {
    // Per-surface feedback: for now identical to default (single GPU, single output format).
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(res));
    wl_resource* fb = wl_resource_create(
        client, &zwp_linux_dmabuf_feedback_v1_interface, 1, id);
    wl_resource_set_implementation(fb, &dmabuf_feedback_implementation, self, nullptr);
    self->sendDmabufFeedback(fb);
}

void WaylandBridge::dmabufDestroy(wl_client* /*client*/, wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::dmabufCreateParams(wl_client* client, wl_resource* /*resource*/,
                                        uint32_t params_id) noexcept {
    wl_resource* params = wl_resource_create(
        client, &zwp_linux_buffer_params_v1_interface, 1, params_id);
    auto* buf_state = new BufferState{};
    wl_resource_set_implementation(params, &dmabuf_params_implementation, buf_state,
        [](wl_resource* res) {
            auto* s = static_cast<BufferState*>(wl_resource_get_user_data(res));
            // fd ownership was transferred to the wl_buffer on create; close only if not
            if (s->fd >= 0) close(s->fd);
            delete s;
        });
}

void WaylandBridge::dmabufParamsDestroy(wl_client* /*client*/,
                                         wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::dmabufParamsAdd(wl_client* /*client*/, wl_resource* resource,
                                     int32_t fd, uint32_t /*plane_idx*/,
                                     uint32_t /*offset*/, uint32_t /*stride*/,
                                     uint32_t /*modifier_hi*/, uint32_t /*modifier_lo*/) noexcept {
    auto* s = static_cast<BufferState*>(wl_resource_get_user_data(resource));
    if (s->fd >= 0) close(s->fd); // replace any prior plane fd
    s->fd = fd;
}

void WaylandBridge::dmabufParamsCreate(wl_client* client, wl_resource* resource,
                                        int32_t width, int32_t height,
                                        uint32_t format, uint32_t /*flags*/) noexcept {
    auto* src = static_cast<BufferState*>(wl_resource_get_user_data(resource));
    src->width  = width;
    src->height = height;
    src->format = format;

    // Create the wl_buffer to hand back via the 'created' event
    wl_resource* buf = wl_resource_create(client, &wl_buffer_interface, 1, 0);
    int dup_fd = (src->fd >= 0) ? fcntl(src->fd, F_DUPFD_CLOEXEC, 0) : -1;
    auto* buf_state = new BufferState{
        .fd = dup_fd, .width = width, .height = height, .format = format
    };
    wl_resource_set_implementation(buf, &buffer_implementation, buf_state, [](wl_resource* res) {
        auto* s = static_cast<BufferState*>(wl_resource_get_user_data(res));
        if (s->fd >= 0) close(s->fd);
        delete s;
    });

    zwp_linux_buffer_params_v1_send_created(resource, buf);
    std::cout << "[xwayland-bridge] DMABUF async: " << width << "x" << height << "\n";
}

void WaylandBridge::dmabufParamsCreateImmed(wl_client* client, wl_resource* resource,
                                             uint32_t buffer_id,
                                             int32_t width, int32_t height,
                                             uint32_t format, uint32_t /*flags*/) noexcept {
    auto* src = static_cast<BufferState*>(wl_resource_get_user_data(resource));

    wl_resource* buf = wl_resource_create(client, &wl_buffer_interface, 1, buffer_id);
    int dup_fd = (src->fd >= 0) ? fcntl(src->fd, F_DUPFD_CLOEXEC, 0) : -1;
    auto* buf_state = new BufferState{
        .fd = dup_fd, .width = width, .height = height, .format = format
    };
    wl_resource_set_implementation(buf, &buffer_implementation, buf_state, [](wl_resource* res) {
        auto* s = static_cast<BufferState*>(wl_resource_get_user_data(res));
        if (s->fd >= 0) close(s->fd);
        delete s;
    });
    std::cout << "[xwayland-bridge] DMABUF immed: " << width << "x" << height << "\n";
}

// ============================================================
// wl_drm (Mesa legacy EGL DRM buffer sharing)
// ============================================================

void WaylandBridge::bindWlDrm(wl_client* client, void* data,
                                uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(client, &wl_drm_interface, version, id);
    wl_resource_set_implementation(res, &wl_drm_implementation, data, nullptr);

    // Send the DRM device path — Mesa will open this for GBM buffer allocation
    const char* drm_path = nullptr;
    if (access("/dev/dri/renderD128", R_OK) == 0)
        drm_path = "/dev/dri/renderD128";
    else if (access("/dev/drm/128", R_OK) == 0)
        drm_path = "/dev/drm/128";
    else
        drm_path = "/dev/dri/card0";

    wl_drm_send_device(res, drm_path);
    wl_drm_send_format(res, 0x34325258u); // DRM_FORMAT_XRGB8888
    wl_drm_send_format(res, 0x34325241u); // DRM_FORMAT_ARGB8888
    // Advertise PRIME capability (fd-based buffer import, no flink required)
    wl_drm_send_capabilities(res, WL_DRM_CAPABILITY_PRIME);
}

void WaylandBridge::wlDrmAuthenticate(wl_client* /*client*/,
                                       wl_resource* resource,
                                       uint32_t /*magic*/) noexcept {
    // We trust all clients — reply authenticated unconditionally
    wl_drm_send_authenticated(resource);
}

void WaylandBridge::wlDrmCreateBuffer(wl_client* /*client*/, wl_resource* resource,
                                       uint32_t /*id*/, uint32_t /*name*/,
                                       int32_t /*w*/, int32_t /*h*/,
                                       uint32_t /*stride*/, uint32_t /*format*/) noexcept {
    // Legacy flink-name path not supported (requires GEM global names = insecure)
    wl_resource_post_error(resource, WL_DRM_ERROR_INVALID_NAME,
                           "flink buffer names not supported; use create_prime_buffer");
}

void WaylandBridge::wlDrmCreatePlanarBuffer(wl_client* /*client*/, wl_resource* resource,
                                             uint32_t /*id*/, uint32_t /*name*/,
                                             int32_t /*w*/, int32_t /*h*/,
                                             uint32_t /*format*/,
                                             int32_t /*o0*/, int32_t /*s0*/,
                                             int32_t /*o1*/, int32_t /*s1*/,
                                             int32_t /*o2*/, int32_t /*s2*/) noexcept {
    wl_resource_post_error(resource, WL_DRM_ERROR_INVALID_NAME,
                           "flink buffer names not supported; use create_prime_buffer");
}

void WaylandBridge::wlDrmCreatePrimeBuffer(wl_client* client, wl_resource* /*drm_res*/,
                                            uint32_t id, int32_t fd,
                                            int32_t width, int32_t height,
                                            uint32_t format,
                                            int32_t offset0, int32_t stride0,
                                            int32_t /*offset1*/, int32_t /*stride1*/,
                                            int32_t /*offset2*/, int32_t /*stride2*/) noexcept {
    // Same treatment as dmabuf create_immed: wrap the prime fd in a BufferState wl_buffer
    auto* buf = new BufferState{
        .fd     = fd,
        .width  = width,
        .height = height,
        .stride = stride0,
        .offset = offset0,
        .format = format
    };
    wl_resource* buf_res = wl_resource_create(client, &wl_buffer_interface, 1, id);
    wl_resource_set_implementation(buf_res, &buffer_implementation, buf,
        [](wl_resource* res) {
            auto* s = static_cast<BufferState*>(wl_resource_get_user_data(res));
            if (s && s->fd >= 0) close(s->fd);
            delete s;
        });
}

} // namespace fbx::xwayland
