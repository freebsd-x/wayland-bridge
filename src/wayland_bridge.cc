// The bridge itself: the display and its globals, the connection to the compositor, and the
// event loop's part. Each protocol is in a file of its own area, bridge_*.cc.

#include "bridge_common.h"

namespace fbx::xwayland {

// ============================================================
// WlDisplayDeleter / lifecycle
// ============================================================

void WlDisplayDeleter::operator()(wl_display* display) const noexcept {
    if (display) {
        wl_display_destroy(display);
        std::cout << "[xwayland-bridge] Wayland display destroyed.\n";
    }
}

WaylandBridge::~WaylandBridge() noexcept {
    ipc_connected_ = false;   // surfaces destroyed below have no one left to tell
    copying_.reset();
    for (const Paste& p : pastes_) ::close(p.fd);
    if (keymap_fd_ >= 0) ::close(keymap_fd_);
    if (keys_) xkb_state_unref(keys_);
    if (dmabuf_feedback_table_fd_ >= 0) ::close(dmabuf_feedback_table_fd_);
}

// ============================================================
// setupKeymap() — compile XKB keymap into anonymous shm
// ============================================================

std::expected<void, BridgeError> WaylandBridge::setupKeymap(const char* layout, const char* variant) noexcept {
    xkb_context* ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!ctx) return {}; // non-fatal — clients fall back to no-keymap

    const xkb_rule_names names{
        .rules   = "evdev",
        .model   = "pc105",
        .layout  = layout,
        .variant = variant,
        .options = nullptr
    };
    xkb_keymap* keymap = xkb_keymap_new_from_names(ctx, &names,
                                                    XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!keymap) { xkb_context_unref(ctx); return {}; }

    char* str = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    if (str) {
        size_t len = std::strlen(str) + 1; // include NUL terminator
        int fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
        if (fd >= 0 && ftruncate(fd, static_cast<off_t>(len)) == 0) {
            void* m = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (m != MAP_FAILED) {
                std::memcpy(m, str, len);
                munmap(m, len);
                if (keymap_fd_ >= 0) ::close(keymap_fd_);
                keymap_fd_   = fd;
                keymap_size_ = len;
            } else {
                close(fd);
            }
        }
        free(str);
    }

    // Cache XKB modifier indices for use in handleInputMessage
    xkb_mod_shift_ = xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_SHIFT);
    xkb_mod_ctrl_  = xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_CTRL);
    xkb_mod_alt_   = xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_ALT);
    xkb_mod_logo_  = xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_LOGO);

    if (keys_) xkb_state_unref(keys_);
    keys_   = xkb_state_new(keymap);                // (it keeps the keymap)
    locked_ = 0;

    xkb_keymap_unref(keymap);
    xkb_context_unref(ctx);
    std::cout << "[xwayland-bridge] XKB keymap loaded (fd=" << keymap_fd_
              << ", size=" << keymap_size_ << ")\n";
    return {};
}

// ============================================================
// Factory
// ============================================================

std::expected<std::unique_ptr<WaylandBridge>, BridgeError> WaylandBridge::create() noexcept {
    auto bridge = std::unique_ptr<WaylandBridge>(new WaylandBridge());
    if (auto res = bridge->init();     !res.has_value()) return std::unexpected(res.error());
    if (auto res = bridge->setupIpc(); !res.has_value()) return std::unexpected(res.error());
    return bridge;
}

// ============================================================
// init() — register Wayland globals
// ============================================================

std::expected<void, BridgeError> WaylandBridge::init() noexcept {
    display_.reset(wl_display_create());
    if (!display_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    (void)setupKeymap();

    event_loop_ = wl_display_get_event_loop(display_.get());

    compositor_global_ = wl_global_create(display_.get(), &wl_compositor_interface,
                                          4, this, WaylandBridge::bindCompositor);
    if (!compositor_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    if (!wl_global_create(display_.get(), &wl_shm_interface, 1, this, WaylandBridge::bindShm))
        return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    xdg_shell_global_ = wl_global_create(display_.get(), &xdg_wm_base_interface,
                                          1, this, WaylandBridge::bindXdgShell);
    if (!xdg_shell_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    initDmabufFeedback();

    dmabuf_global_ = wl_global_create(display_.get(), &zwp_linux_dmabuf_v1_interface,
                                       4, this, WaylandBridge::bindLinuxDmabuf);
    if (!dmabuf_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // wl_seat v5 — keyboard + pointer (no touch)
    seat_global_ = wl_global_create(display_.get(), &wl_seat_interface,
                                     5, this, WaylandBridge::bindSeat);
    if (!seat_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // zxdg_output_manager_v1 — allows clients to query logical output geometry
    xdg_output_manager_global_ = wl_global_create(display_.get(),
        &zxdg_output_manager_v1_interface, 3, this, WaylandBridge::bindXdgOutputManager);
    if (!xdg_output_manager_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // zwp_relative_pointer_manager_v1 — relative mouse motion for games / 3D viewports
    relative_pointer_manager_global_ = wl_global_create(display_.get(),
        &zwp_relative_pointer_manager_v1_interface, 1, this,
        WaylandBridge::bindRelativePointerManager);
    if (!relative_pointer_manager_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // zwp_pointer_constraints_v1 — pointer lock and confinement
    pointer_constraints_global_ = wl_global_create(display_.get(),
        &zwp_pointer_constraints_v1_interface, 1, this,
        WaylandBridge::bindPointerConstraints);
    if (!pointer_constraints_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // zwlr_screencopy_manager_v1 — screen capture for recording/streaming
    screencopy_manager_global_ = wl_global_create(display_.get(),
        &zwlr_screencopy_manager_v1_interface, 3, this,
        WaylandBridge::bindScreencopyManager);
    if (!screencopy_manager_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // zxdg_decoration_manager_v1 — server-side window decorations
    decoration_manager_global_ = wl_global_create(display_.get(),
        &zxdg_decoration_manager_v1_interface, 1, this,
        WaylandBridge::bindDecorationManager);
    if (!decoration_manager_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // wp_presentation — presentation-time feedback (vsync timing for clients)
    presentation_global_ = wl_global_create(display_.get(),
        &wp_presentation_interface, 1, this,
        WaylandBridge::bindPresentation);
    if (!presentation_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // wl_data_device_manager — clipboard and drag-and-drop between Wayland clients
    data_device_manager_global_ = wl_global_create(display_.get(),
        &wl_data_device_manager_interface, 3, this,
        WaylandBridge::bindDataDeviceManager);
    if (!data_device_manager_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // wp_viewporter — buffer scaling and cropping
    viewporter_global_ = wl_global_create(display_.get(),
        &wp_viewporter_interface, 1, this, WaylandBridge::bindViewporter);
    if (!viewporter_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // xdg_activation_v1 — cross-client window focus requests
    activation_global_ = wl_global_create(display_.get(),
        &xdg_activation_v1_interface, 1, this, WaylandBridge::bindActivation);
    if (!activation_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // wl_subcompositor — subsurface (layered child surface) support
    subcompositor_global_ = wl_global_create(display_.get(),
        &wl_subcompositor_interface, 1, this, WaylandBridge::bindSubcompositor);
    if (!subcompositor_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // zwp_idle_inhibit_manager_v1 — prevent display idle/screensaver while active
    idle_inhibit_manager_global_ = wl_global_create(display_.get(),
        &zwp_idle_inhibit_manager_v1_interface, 1, this,
        WaylandBridge::bindIdleInhibitManager);
    if (!idle_inhibit_manager_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // wl_drm — Mesa legacy EGL DRM buffer sharing
    wl_drm_global_ = wl_global_create(display_.get(),
        &wl_drm_interface, 2, this, WaylandBridge::bindWlDrm);
    if (!wl_drm_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // wp_single_pixel_buffer_manager_v1 — CPU-side 1×1 solid-color buffers
    single_pixel_buffer_manager_global_ = wl_global_create(display_.get(),
        &wp_single_pixel_buffer_manager_v1_interface, 1, this,
        WaylandBridge::bindSinglePixelBufferManager);
    if (!single_pixel_buffer_manager_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // zwp_text_input_manager_v3 — text input / IME protocol
    text_input_manager_global_ = wl_global_create(display_.get(),
        &zwp_text_input_manager_v3_interface, 1, this,
        WaylandBridge::bindTextInputManager);
    if (!text_input_manager_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // zwlr_layer_shell_v1 — desktop component surfaces (panels, wallpapers, notifications, overlays)
    layer_shell_global_ = wl_global_create(display_.get(),
        &zwlr_layer_shell_v1_interface, 4, this,
        WaylandBridge::bindLayerShell);
    if (!layer_shell_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // xdg_wm_dialog_v1 — modal dialog hint protocol
    xdg_dialog_global_ = wl_global_create(display_.get(),
        &xdg_wm_dialog_v1_interface, 1, this,
        WaylandBridge::bindXdgWmDialog);
    if (!xdg_dialog_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // wp_cursor_shape_manager_v1 — named cursor shapes
    cursor_shape_manager_global_ = wl_global_create(display_.get(),
        &wp_cursor_shape_manager_v1_interface, 2, this,
        WaylandBridge::bindCursorShapeManager);
    if (!cursor_shape_manager_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // wp_fractional_scale_manager_v1 — preferred fractional scale hints
    fractional_scale_manager_global_ = wl_global_create(display_.get(),
        &wp_fractional_scale_manager_v1_interface, 1, this,
        WaylandBridge::bindFractionalScaleManager);
    if (!fractional_scale_manager_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    security_context_manager_global_ = wl_global_create(
        display_.get(), &wp_security_context_manager_v1_interface, 1,
        this, WaylandBridge::bindSecurityContextManager);
    if (!security_context_manager_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // ext_idle_notifier_v1 — idle detection for screen savers and idle-aware apps
    ext_idle_notifier_global_ = wl_global_create(display_.get(),
        &ext_idle_notifier_v1_interface, 1, this,
        WaylandBridge::bindExtIdleNotifier);
    if (!ext_idle_notifier_global_) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // wl_output — one global per physical output; start with a single 1920×1080 default.
    shared::DisplayOutputInfo default_out{};
    default_out.index_      = 0;
    default_out.width_      = screen_width_;
    default_out.height_     = screen_height_;
    default_out.refresh_hz_ = 60;
    default_out.x_offset_   = 0.0f;
    default_out.scale_      = 1.0f;
    std::strncpy(default_out.name_, "Output-0", sizeof(default_out.name_) - 1);
    setOutputLayout({default_out});
    if (output_globals_.empty()) return std::unexpected(BridgeError::DISPLAY_CREATION_ERROR);

    // A fixed name: the shell tells apps WAYLAND_DISPLAY=wayland-0.
    const char* socket = "wayland-0";
    if (wl_display_add_socket(display_.get(), socket) != 0) return std::unexpected(BridgeError::SOCKET_CREATION_ERROR);
    socket_name_ = socket;

    setenv("WAYLAND_DISPLAY", socket_name_.c_str(), 1);
    std::cout << "[xwayland-bridge] Listening on: " << socket_name_ << "\n";
    return {};
}

// ============================================================
// setupIpc() — connect to freebsd-x compositor
// ============================================================

std::expected<void, BridgeError> WaylandBridge::setupIpc() noexcept {
    xserver_client_ = std::make_unique<xserver::IpcSocket>(std::getenv("XBUS_SOCKET") ? std::getenv("XBUS_SOCKET") : "/tmp/freebsdx.sock");
    if (xserver_client_->connect()) {
        ipc_connected_ = true;
        std::cout << "[xwayland-bridge] Connected to FreeBSD-X compositor.\n";
        // Its screens and their scale: until it answers, one of 1920×1080 at 100%.
        shared::XBusMessage ask{};
        ask.magic_ = shared::XBUS_MAGIC;
        std::strncpy(ask.service_name_, "com.freebsdx.Display", sizeof(ask.service_name_) - 1);
        ask.opcode_ = static_cast<uint32_t>(shared::DisplayOpcode::QueryOutputs);
        (void)xserver_client_->sendMessage({reinterpret_cast<const uint8_t*>(&ask), sizeof(ask)});
        askKeyboard();
    } else {
        std::cerr << "[xwayland-bridge] Warning: compositor unavailable — offline mode.\n";
    }
    return {};
}

// ============================================================
// IPC receive — called from main loop when data arrives
// ============================================================

void WaylandBridge::handleIpcMessage(const std::vector<uint8_t>& data, int fd) noexcept {
    if (data.size() < 4) return;

    // Distinguish XBusMessage (magic = "XBUS") from RenderMessage by the first 4 bytes.
    uint32_t magic = 0;
    std::memcpy(&magic, data.data(), sizeof(magic));

    if (magic == shared::XBUS_MAGIC) {
        if (data.size() < sizeof(shared::XBusMessage)) return;
        const auto* xmsg = reinterpret_cast<const shared::XBusMessage*>(data.data());

        if (std::strcmp(xmsg->service_name_, "com.freebsdx.Display") == 0 &&
            (xmsg->opcode_ == static_cast<uint32_t>(shared::DisplayOpcode::OutputChanged) ||
             xmsg->opcode_ == static_cast<uint32_t>(shared::DisplayOpcode::QueryOutputs))) {
            // Payload carries the full DisplayOutputList — sync globals to the new layout.
            shared::DisplayOutputList list{};
            std::memcpy(&list, xmsg->payload_, sizeof(list));
            const size_t count = std::min<size_t>(list.count_, std::size(list.outputs_));
            if (count > 0) setOutputLayout({list.outputs_, list.outputs_ + count});
        } else if (std::strcmp(xmsg->service_name_, "com.freebsdx.Screencopy") == 0) {
            // Response to a CaptureOutput request — fd is the shm with pixel data.
            if (!pending_screencopy_.has_value()) { if (fd >= 0) ::close(fd); return; }
            auto& sc = pending_screencopy_.value();

            shared::ScreencopyFrameInfo info{};
            std::memcpy(&info, xmsg->payload_, sizeof(info));

            if (info.width_ == 0 || fd < 0) {
                // Capture failed
                zwlr_screencopy_frame_v1_send_failed(sc.frame_resource);
            } else {
                size_t src_size = static_cast<size_t>(info.stride_) * info.height_;
                size_t dst_size = static_cast<size_t>(sc.copy_stride) * sc.copy_height;
                void* src = mmap(nullptr, src_size, PROT_READ, MAP_SHARED, fd, 0);
                if (src != MAP_FAILED) {
                    void* dst = mmap(nullptr, dst_size, PROT_READ | PROT_WRITE, MAP_SHARED,
                                     sc.client_shm_fd, sc.client_shm_offset);
                    if (dst != MAP_FAILED) {
                        std::memcpy(dst, src, std::min(src_size, dst_size));
                        munmap(dst, dst_size);
                    }
                    munmap(src, src_size);
                }

                struct timespec ts{};
                clock_gettime(CLOCK_MONOTONIC, &ts);
                zwlr_screencopy_frame_v1_send_ready(sc.frame_resource,
                    static_cast<uint32_t>(static_cast<uint64_t>(ts.tv_sec) >> 32),
                    static_cast<uint32_t>(ts.tv_sec),
                    static_cast<uint32_t>(ts.tv_nsec));
                wl_display_flush_clients(display_.get());
            }

            if (fd >= 0) ::close(fd);
            if (sc.client_shm_fd >= 0) ::close(sc.client_shm_fd);
            pending_screencopy_.reset();
        } else if (std::strcmp(xmsg->service_name_, "com.freebsdx.Shell") == 0 &&
                   xmsg->opcode_ == static_cast<uint32_t>(shared::ShellOpcode::PointerHeld)) {
            shared::FullscreenRequest r{};
            std::memcpy(&r, xmsg->payload_, sizeof(r));
            pointerHeld(r.surface_id_, r.on_ != 0);
        } else if (std::strcmp(xmsg->service_name_, "com.freebsdx.DnD") == 0) {
            desktopDrag(*xmsg);
            if (fd >= 0) ::close(fd);          // (the file itself: for the apps that may not open it)
        } else if (std::strcmp(xmsg->service_name_, "com.freebsdx.Keymap") == 0) {
            keyboardIs(*xmsg);
        } else if (std::strcmp(xmsg->service_name_, "com.freebsdx.Clipboard") == 0) {
            clipboardMessage(*xmsg, fd);
        }
        return;
    }

    // InputMessages from the xserver (20 bytes, first 4 bytes = InputEventType ≠ XBUS_MAGIC)
    if (data.size() == sizeof(shared::InputMessage)) {
        handleInputMessage(*reinterpret_cast<const shared::InputMessage*>(data.data()));
        return;
    }

    // DRM page-flip timestamps for wp_presentation (28 bytes — distinct from InputMessage/RenderMessage)
    if (data.size() == sizeof(shared::PresentFeedback)) {
        const auto* fb = reinterpret_cast<const shared::PresentFeedback*>(data.data());
        auto presented = std::move(pending_feedbacks_);    // destroying one edits the live list
        pending_feedbacks_.clear();
        for (auto& [sid, feedbacks] : presented) {
            for (wl_resource* res : feedbacks) {
                if (!per_output_resources_.empty() && !per_output_resources_[0].empty())
                    wp_presentation_feedback_send_sync_output(res, per_output_resources_[0][0]);
                wp_presentation_feedback_send_presented(res,
                    fb->tv_sec_hi_, fb->tv_sec_lo_, fb->tv_nsec_, fb->refresh_ns_,
                    fb->seq_hi_, fb->seq_lo_,
                    WP_PRESENTATION_FEEDBACK_KIND_VSYNC |
                    WP_PRESENTATION_FEEDBACK_KIND_HW_CLOCK |
                    WP_PRESENTATION_FEEDBACK_KIND_HW_COMPLETION);
                wl_resource_destroy(res);
            }
        }

        // Fire wl_surface.frame() callbacks with the flip timestamp (milliseconds).
        // tv_sec_lo is seconds, tv_nsec_ is nanoseconds — combine into ms for done().
        uint32_t ts_ms = fb->tv_sec_lo_ * 1000u + fb->tv_nsec_ / 1000000u;
        auto answered = std::move(pending_frame_callbacks_);  // each removes itself when destroyed
        pending_frame_callbacks_.clear();
        for (wl_resource* cb : answered) {
            wl_callback_send_done(cb, ts_ms);
            wl_resource_destroy(cb);
        }
        pending_frame_callbacks_.clear();

        wl_display_flush_clients(display_.get());
        return;
    }

    if (data.size() < sizeof(shared::RenderMessage)) return;
    const auto* msg = reinterpret_cast<const shared::RenderMessage*>(data.data());

    if (msg->status_ == shared::RenderMessageStatus::SurfaceReady) {
        // Compositor reports the real screen size for this surface
        screen_width_  = msg->width_;
        screen_height_ = msg->height_;

        auto it = surface_resources_.find(msg->surface_id_);
        if (it != surface_resources_.end()) {
            sendConfigure(it->second,
                static_cast<int32_t>(screen_width_),
                static_cast<int32_t>(screen_height_));
        }
        std::cout << "[xwayland-bridge] SurfaceReady: "
                  << screen_width_ << "x" << screen_height_ << "\n";
    } else if (msg->status_ == shared::RenderMessageStatus::ConfigureRequest) {
        auto it = surface_resources_.find(msg->surface_id_);
        if (it != surface_resources_.end() && (msg->stride_ & shared::kWindowIs))
            static_cast<SurfaceState*>(wl_resource_get_user_data(it->second))->is = msg->stride_ & ~shared::kWindowIs;
        if (it != surface_resources_.end())
            sendConfigure(it->second,
                          static_cast<int32_t>(msg->width_),
                          static_cast<int32_t>(msg->height_));
    } else if (msg->status_ == shared::RenderMessageStatus::WindowAt) {
        if (auto it = surface_resources_.find(msg->surface_id_); it != surface_resources_.end()) {
            auto* st = static_cast<SurfaceState*>(wl_resource_get_user_data(it->second));
            st->at_x = static_cast<int32_t>(msg->damage_x_);
            st->at_y = static_cast<int32_t>(msg->damage_y_);
            st->room_x = msg->geom_x_; st->room_y = msg->geom_y_;
            st->room_w = msg->geom_w_; st->room_h = msg->geom_h_;
        }
    } else if (msg->status_ == shared::RenderMessageStatus::SurfaceClosed) {
        // The user closed the window: ask the app to, as Wayland does.
        auto it = surface_resources_.find(msg->surface_id_);
        if (it != surface_resources_.end()) {
            auto* st = static_cast<SurfaceState*>(wl_resource_get_user_data(it->second));
            if (st && st->xdg_toplevel) xdg_toplevel_send_close(st->xdg_toplevel);
        }
    }
    wl_display_flush_clients(display_.get());
}


int WaylandBridge::ipcFd() const noexcept {
    return ipc_connected_ ? xserver_client_->fd() : -1;
}

// ============================================================
// sendConfigure — send toplevel+surface configure to unblock a client
// ============================================================

void WaylandBridge::sendConfigure(wl_resource* surface_resource,
                                   int32_t w, int32_t h) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(surface_resource));
    if (!state || !state->xdg_toplevel || !state->xdg_surface) return;

    struct wl_array states_arr;
    wl_array_init(&states_arr);
    const auto add = [&](uint32_t what) {
        if (auto* at = static_cast<uint32_t*>(wl_array_add(&states_arr, sizeof(uint32_t)))) *at = what;
    };
    add(XDG_TOPLEVEL_STATE_ACTIVATED);
    if (state->is & shared::kIsMaximized)  add(XDG_TOPLEVEL_STATE_MAXIMIZED);
    if (state->is & shared::kIsFullscreen) add(XDG_TOPLEVEL_STATE_FULLSCREEN);
    if (state->is & shared::kIsResizing)   add(XDG_TOPLEVEL_STATE_RESIZING);
    state->told_w = w;
    state->told_h = h;

    xdg_toplevel_send_configure(state->xdg_toplevel, w, h, &states_arr);
    wl_array_release(&states_arr);
    xdg_surface_send_configure(state->xdg_surface, configure_serial_++);
}

// ============================================================
// Event loop helpers
// ============================================================

int WaylandBridge::getEventFd() const noexcept {
    return wl_event_loop_get_fd(event_loop_);
}

void WaylandBridge::dispatch() noexcept {
    wl_event_loop_dispatch(event_loop_, 0);
}

void WaylandBridge::flush() noexcept {
    wl_display_flush_clients(display_.get());
}

} // namespace fbx::xwayland
