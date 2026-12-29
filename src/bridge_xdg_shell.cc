// Windows and menus: xdg_wm_base, its surfaces, toplevels, positioners and popups; and what goes
// with a window: decorations, dialogs, activation.

#include "bridge_common.h"

namespace fbx::xwayland {

static const struct xdg_wm_base_interface xdg_wm_base_implementation = {
    .destroy           = [](wl_client*, wl_resource* r) { wl_resource_destroy(r); },
    .create_positioner = WaylandBridge::xdgWmBaseCreatePositioner,
    .get_xdg_surface   = WaylandBridge::xdgWmBaseGetXdgSurface,
    .pong              = WaylandBridge::xdgWmBasePong
};

static const struct xdg_surface_interface xdg_surface_implementation = {
    .destroy             = [](wl_client*, wl_resource* r) {
        static_cast<SurfaceState*>(wl_resource_get_user_data(r))->xdg_surface = nullptr;
        wl_resource_destroy(r);
    },
    .get_toplevel        = WaylandBridge::xdgSurfaceGetToplevel,
    .get_popup           = WaylandBridge::xdgSurfaceGetPopup,
    .set_window_geometry = WaylandBridge::xdgSurfaceSetWindowGeometry,
    .ack_configure       = WaylandBridge::xdgSurfaceAckConfigure
};

static const struct xdg_toplevel_interface xdg_toplevel_implementation = {
    .destroy          = WaylandBridge::xdgToplevelDestroy,
    .set_parent       = WaylandBridge::xdgToplevelSetParent,
    .set_title        = WaylandBridge::xdgToplevelSetTitle,
    .set_app_id       = WaylandBridge::xdgToplevelSetAppId,
    .show_window_menu = [](wl_client*, wl_resource*, wl_resource*, uint32_t, int32_t, int32_t) {},
    .move             = WaylandBridge::xdgToplevelMove,
    .resize           = WaylandBridge::xdgToplevelResize,
    .set_max_size     = [](wl_client*, wl_resource*, int32_t, int32_t) {},
    .set_min_size     = [](wl_client*, wl_resource*, int32_t, int32_t) {},
    .set_maximized    = WaylandBridge::xdgToplevelSetMaximized,
    .unset_maximized  = WaylandBridge::xdgToplevelUnsetMaximized,
    .set_fullscreen   = WaylandBridge::xdgToplevelSetFullscreen,
    .unset_fullscreen = WaylandBridge::xdgToplevelUnsetFullscreen,
    .set_minimized    = WaylandBridge::xdgToplevelSetMinimized
};

static const struct xdg_positioner_interface positioner_implementation = {
    .destroy                   = WaylandBridge::positonerDestroy,
    .set_size                  = WaylandBridge::positionerSetSize,
    .set_anchor_rect           = WaylandBridge::positionerSetAnchorRect,
    .set_anchor                = WaylandBridge::positionerSetAnchor,
    .set_gravity               = WaylandBridge::positionerSetGravity,
    .set_constraint_adjustment = WaylandBridge::positionerSetConstraintAdjustment,
    .set_offset                = WaylandBridge::positionerSetOffset,
    .set_reactive              = WaylandBridge::positionerSetReactive,
    .set_parent_size           = WaylandBridge::positionerSetParentSize,
    .set_parent_configure      = WaylandBridge::positionerSetParentConfigure
};

static const struct xdg_popup_interface xdg_popup_implementation = {
    .destroy    = WaylandBridge::xdgPopupDestroy,
    .grab       = WaylandBridge::xdgPopupGrab,
    .reposition = WaylandBridge::xdgPopupReposition
};

static const struct xdg_wm_dialog_v1_interface xdg_wm_dialog_implementation = {
    .destroy         = WaylandBridge::wmDialogDestroy,
    .get_xdg_dialog  = WaylandBridge::wmDialogGetXdgDialog
};

static const struct xdg_dialog_v1_interface xdg_dialog_implementation = {
    .destroy     = WaylandBridge::xdgDialogDestroy,
    .set_modal   = WaylandBridge::xdgDialogSetModal,
    .unset_modal = WaylandBridge::xdgDialogUnsetModal
};

static const struct xdg_activation_token_v1_interface activation_token_implementation = {
    .set_serial  = WaylandBridge::activationTokenSetSerial,
    .set_app_id  = WaylandBridge::activationTokenSetAppId,
    .set_surface = WaylandBridge::activationTokenSetSurface,
    .commit      = WaylandBridge::activationTokenCommit,
    .destroy     = WaylandBridge::activationTokenDestroy
};

static const struct xdg_activation_v1_interface activation_implementation = {
    .destroy           = WaylandBridge::activationDestroy,
    .get_activation_token = WaylandBridge::activationGetToken,
    .activate          = WaylandBridge::activationActivate
};

static const struct zxdg_toplevel_decoration_v1_interface toplevel_decoration_implementation = {
    .destroy    = WaylandBridge::toplevelDecorationDestroy,
    .set_mode   = WaylandBridge::toplevelDecorationSetMode,
    .unset_mode = WaylandBridge::toplevelDecorationUnsetMode
};

static const struct zxdg_decoration_manager_v1_interface decoration_manager_implementation = {
    .destroy                 = WaylandBridge::decorationManagerDestroy,
    .get_toplevel_decoration = WaylandBridge::decorationManagerGetToplevelDecoration
};

// ============================================================
// xdg_wm_base
// ============================================================

void WaylandBridge::bindXdgShell(wl_client* client, void* data,
                                   uint32_t version, uint32_t id) noexcept {
    wl_resource* resource = wl_resource_create(client, &xdg_wm_base_interface, version, id);
    wl_resource_set_implementation(resource, &xdg_wm_base_implementation, data, nullptr);
    std::cout << "[xwayland-bridge] Client bound xdg_wm_base.\n";
}

void WaylandBridge::xdgWmBaseGetXdgSurface(wl_client* client, wl_resource* /*resource*/,
                                             uint32_t id, wl_resource* surface) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(surface));
    wl_resource* xdg_surface = wl_resource_create(client, &xdg_surface_interface, 1, id);
    wl_resource_set_implementation(xdg_surface, &xdg_surface_implementation, state, nullptr);
    state->xdg_surface = xdg_surface;
    std::cout << "[xwayland-bridge] xdg_surface for surface " << state->id << "\n";
}

void WaylandBridge::xdgWmBasePong(wl_client* /*client*/, wl_resource* /*resource*/,
                                   uint32_t /*serial*/) noexcept {}

// ============================================================
// xdg_surface
// ============================================================

void WaylandBridge::xdgSurfaceGetToplevel(wl_client* client, wl_resource* resource,
                                           uint32_t id) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
    wl_resource* toplevel = wl_resource_create(client, &xdg_toplevel_interface, 1, id);
    wl_resource_set_implementation(toplevel, &xdg_toplevel_implementation, state, nullptr);
    state->xdg_toplevel = toplevel;
    std::cout << "[xwayland-bridge] xdg_toplevel for surface " << state->id << "\n";

    // Now it's a window. The compositor answers with SurfaceReady and its size,
    // which handleIpcMessage passes on as the real configure.
    if (state->bridge && state->bridge->ipc_connected_) {
        shared::RenderMessage msg{
            .surface_id_ = state->id,
            .status_     = shared::RenderMessageStatus::SurfaceCreated,
            .width_      = 0,
            .height_     = 0,
            .stride_     = shared::kAsksSizes,
            .geom_x_     = static_cast<int32_t>(shared::kScales),   // told when the scale changes
        };
        (void)state->bridge->xserver_client_->sendMessage(
            {reinterpret_cast<const uint8_t*>(&msg), sizeof(msg)});
    }

    // Unblock the client immediately with (0, 0) — "you pick the size".
    // A second configure with real dimensions will follow when SurfaceReady
    // arrives from the compositor via handleIpcMessage().
    if (state->bridge) {
        auto it = state->bridge->surface_resources_.find(state->id);
        if (it != state->bridge->surface_resources_.end()) {
            state->bridge->sendConfigure(it->second, 0, 0);

            // Give this surface keyboard focus and notify any already-bound keyboards
            wl_resource* surf = it->second;
            // Leave old focus first (text input)
            if (state->bridge->keyboard_focus_surface_ &&
                state->bridge->keyboard_focus_surface_ != surf)
                state->bridge->sendTextInputLeave(state->bridge->keyboard_focus_surface_);
            state->bridge->keyboard_focus_surface_ = surf;
            struct wl_array keys; wl_array_init(&keys);
            for (wl_resource* kbd : state->bridge->keyboard_resources_) {
                if (wl_resource_get_client(kbd) == wl_resource_get_client(surf)) {
                    wl_keyboard_send_enter(kbd, ++state->bridge->keyboard_serial_,
                                          surf, &keys);
                }
            }
            wl_array_release(&keys);
            state->bridge->sendTextInputEnter(surf);
        }
    }
}

void WaylandBridge::xdgSurfaceSetWindowGeometry(wl_client* /*client*/, wl_resource* resource,
                                                 int32_t x, int32_t y,
                                                 int32_t w, int32_t h) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
    if (!state) return;
    // Double-buffered: stored now, sent to compositor on the next wl_surface.commit.
    state->geom_x = x; state->geom_y = y; state->geom_w = w; state->geom_h = h;
}

void WaylandBridge::xdgSurfaceAckConfigure(wl_client* /*client*/, wl_resource* resource,
                                            uint32_t /*serial*/) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
    state->configured = true;
}

// ============================================================
// xdg_toplevel
// ============================================================

void WaylandBridge::xdgToplevelSetTitle(wl_client* /*client*/, wl_resource* resource,
                                         const char* title) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
    std::cout << "[xwayland-bridge] Surface " << state->id << " title: " << title << "\n";
    state->title = title;

    if (state->bridge && state->bridge->ipc_connected_ && state->id != 0) {
        shared::BridgeTitleMessage msg{};
        msg.surface_id_ = state->id;
        std::strncpy(msg.title_, title, sizeof(msg.title_) - 1);
        std::span<const uint8_t> payload(
            reinterpret_cast<const uint8_t*>(&msg), sizeof(msg));
        (void)state->bridge->xserver_client_->sendMessage(payload);
    }
}

void WaylandBridge::xdgToplevelSetAppId(wl_client* client, wl_resource* resource,
                                         const char* app_id) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
    if (!state || !state->bridge || !state->bridge->ipc_connected_ || !app_id) return;

    std::cout << "[xwayland-bridge] Surface " << state->id << " app_id: " << app_id << "\n";

    // If this client already has a wp_security_context tag, the identity is already set;
    // otherwise, accept the xdg-toplevel app_id as a best-effort identity hint.
    if (state->bridge->client_security_contexts_.find(client) ==
        state->bridge->client_security_contexts_.end()) {
        state->bridge->onSecurityContextClientConnect(
            client, app_id, "org.freebsdx.XdgToplevel", "");
    }

    // Send SetContext to xserver for this surface.
    shared::XBusMessage xmsg{};
    xmsg.magic_ = shared::XBUS_MAGIC;
    std::strncpy(xmsg.service_name_, "com.freebsdx.SecurityContext",
                 sizeof(xmsg.service_name_) - 1);
    xmsg.opcode_ = static_cast<uint32_t>(shared::SecurityContextOpcode::SetContext);
    shared::SecurityContextInfo info{};
    info.surface_id_ = state->id;
    std::strncpy(info.app_id_, app_id, sizeof(info.app_id_) - 1);
    std::strncpy(info.sandbox_engine_, "org.freebsdx.XdgToplevel",
                 sizeof(info.sandbox_engine_) - 1);
    std::memcpy(xmsg.payload_, &info, sizeof(info));
    (void)state->bridge->xserver_client_->sendMessage(
        {reinterpret_cast<const uint8_t*>(&xmsg), sizeof(xmsg)});
}

void WaylandBridge::xdgToplevelSetParent(wl_client* /*client*/, wl_resource* toplevel,
                                          wl_resource* parent_toplevel) noexcept {
    auto* ss = static_cast<SurfaceState*>(wl_resource_get_user_data(toplevel));
    if (!ss || !ss->bridge || !ss->bridge->ipc_connected_) return;

    uint32_t parent_id = 0;
    if (parent_toplevel) {
        auto* parent_ss = static_cast<SurfaceState*>(wl_resource_get_user_data(parent_toplevel));
        if (parent_ss) parent_id = parent_ss->id;
    }

    shared::RenderMessage msg{
        .surface_id_ = ss->id,
        .status_     = shared::RenderMessageStatus::ToplevelParentSet,
        .width_      = 0,
        .height_     = 0,
        .stride_     = parent_id
    };
    (void)ss->bridge->xserver_client_->sendMessage(
        {reinterpret_cast<const uint8_t*>(&msg), sizeof(msg)});
}

void WaylandBridge::xdgToplevelResize(wl_client* /*client*/, wl_resource* toplevel,
                                       wl_resource* /*seat*/, uint32_t /*serial*/,
                                       uint32_t edges) noexcept {
    auto* ss = static_cast<SurfaceState*>(wl_resource_get_user_data(toplevel));
    if (!ss || !ss->bridge || !ss->bridge->ipc_connected_) return;

    shared::RenderMessage msg{
        .surface_id_ = ss->id,
        .status_     = shared::RenderMessageStatus::ResizeBegin,
        .width_      = 0,
        .height_     = 0,
        .stride_     = edges
    };
    (void)ss->bridge->xserver_client_->sendMessage(
        {reinterpret_cast<const uint8_t*>(&msg), sizeof(msg)});
}

// What a program asks of its own window. The compositor answers with the size it's to be
// and how it is then (ConfigureRequest), or leaves it as it is.
void WaylandBridge::ask(const SurfaceState* state, shared::WindowAsk what) noexcept {
    if (!state || !state->bridge || !state->bridge->ipc_connected_) return;
    shared::RenderMessage msg{};
    msg.surface_id_ = state->id;
    msg.status_     = shared::RenderMessageStatus::WindowAsked;
    msg.stride_     = static_cast<uint32_t>(what);
    (void)state->bridge->xserver_client_->sendMessage({reinterpret_cast<const uint8_t*>(&msg), sizeof(msg)});
}

void WaylandBridge::askFullscreen(const SurfaceState* state, bool on) noexcept {
    if (!state || !state->bridge || !state->bridge->ipc_connected_) return;
    shared::XBusMessage m{};
    m.magic_ = shared::XBUS_MAGIC;
    std::strncpy(m.service_name_, "com.freebsdx.Shell", sizeof(m.service_name_) - 1);
    m.opcode_ = static_cast<uint32_t>(shared::ShellOpcode::Fullscreen);
    const shared::FullscreenRequest r{state->id, on ? 1u : 0u};
    std::memcpy(m.payload_, &r, sizeof(r));
    (void)state->bridge->xserver_client_->sendMessage({reinterpret_cast<const uint8_t*>(&m), sizeof(m)});
}

static const SurfaceState* windowOf(wl_resource* toplevel) noexcept {
    return static_cast<const SurfaceState*>(wl_resource_get_user_data(toplevel));
}
void WaylandBridge::xdgToplevelMove(wl_client*, wl_resource* t, wl_resource*, uint32_t) noexcept { ask(windowOf(t), shared::WindowAsk::Move); }
void WaylandBridge::xdgToplevelSetMaximized(wl_client*, wl_resource* t) noexcept { ask(windowOf(t), shared::WindowAsk::Maximize); }
void WaylandBridge::xdgToplevelUnsetMaximized(wl_client*, wl_resource* t) noexcept { ask(windowOf(t), shared::WindowAsk::Unmaximize); }
void WaylandBridge::xdgToplevelSetMinimized(wl_client*, wl_resource* t) noexcept { ask(windowOf(t), shared::WindowAsk::Minimize); }
void WaylandBridge::xdgToplevelSetFullscreen(wl_client*, wl_resource* t, wl_resource* /*output*/) noexcept { askFullscreen(windowOf(t), true); }
void WaylandBridge::xdgToplevelUnsetFullscreen(wl_client*, wl_resource* t) noexcept { askFullscreen(windowOf(t), false); }

// ============================================================
// xdg_positioner
// ============================================================

void WaylandBridge::xdgWmBaseCreatePositioner(wl_client* client, wl_resource* /*resource*/,
                                               uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(client, &xdg_positioner_interface, 1, id);
    auto* ps = new PositionerState{};
    wl_resource_set_implementation(res, &positioner_implementation, ps,
        [](wl_resource* r) { delete static_cast<PositionerState*>(wl_resource_get_user_data(r)); });
}

void WaylandBridge::positonerDestroy(wl_client* /*client*/,
                                      wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::positionerSetSize(wl_client* /*client*/, wl_resource* resource,
                                       int32_t w, int32_t h) noexcept {
    auto* ps = static_cast<PositionerState*>(wl_resource_get_user_data(resource));
    if (ps) { ps->width = w; ps->height = h; }
}

void WaylandBridge::positionerSetAnchorRect(wl_client* /*client*/, wl_resource* resource,
                                             int32_t x, int32_t y, int32_t w, int32_t h) noexcept {
    auto* ps = static_cast<PositionerState*>(wl_resource_get_user_data(resource));
    if (ps) { ps->anchor_x = x; ps->anchor_y = y; ps->anchor_w = w; ps->anchor_h = h; }
}

void WaylandBridge::positionerSetAnchor(wl_client* /*client*/, wl_resource* resource,
                                         uint32_t anchor) noexcept {
    auto* ps = static_cast<PositionerState*>(wl_resource_get_user_data(resource));
    if (ps) ps->anchor = anchor;
}

void WaylandBridge::positionerSetGravity(wl_client* /*client*/, wl_resource* resource,
                                          uint32_t gravity) noexcept {
    auto* ps = static_cast<PositionerState*>(wl_resource_get_user_data(resource));
    if (ps) ps->gravity = gravity;
}

void WaylandBridge::positionerSetConstraintAdjustment(wl_client* /*client*/,
                                                       wl_resource* resource,
                                                       uint32_t adj) noexcept {
    auto* ps = static_cast<PositionerState*>(wl_resource_get_user_data(resource));
    if (ps) ps->constraint_adjustment = adj;
}

void WaylandBridge::positionerSetOffset(wl_client* /*client*/, wl_resource* resource,
                                         int32_t x, int32_t y) noexcept {
    auto* ps = static_cast<PositionerState*>(wl_resource_get_user_data(resource));
    if (ps) { ps->offset_x = x; ps->offset_y = y; }
}

void WaylandBridge::positionerSetReactive(wl_client* /*client*/,
                                           wl_resource* /*resource*/) noexcept {}
void WaylandBridge::positionerSetParentSize(wl_client* /*client*/,
                                             wl_resource* /*resource*/,
                                             int32_t /*pw*/, int32_t /*ph*/) noexcept {}
void WaylandBridge::positionerSetParentConfigure(wl_client* /*client*/,
                                                  wl_resource* /*resource*/,
                                                  uint32_t /*serial*/) noexcept {}

// Where a menu goes: at an anchor on a rectangle of its parent, and to which side of it.
// Both are the protocol's enums; as -1, 0, 1 on each axis here.
struct Sides { int x, y; };
static Sides sidesOf(uint32_t e) noexcept {   // (anchors and gravities have the same values)
    switch (e) {
        case XDG_POSITIONER_ANCHOR_TOP:          return {0, -1};
        case XDG_POSITIONER_ANCHOR_BOTTOM:       return {0, 1};
        case XDG_POSITIONER_ANCHOR_LEFT:         return {-1, 0};
        case XDG_POSITIONER_ANCHOR_RIGHT:        return {1, 0};
        case XDG_POSITIONER_ANCHOR_TOP_LEFT:     return {-1, -1};
        case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT:  return {-1, 1};
        case XDG_POSITIONER_ANCHOR_TOP_RIGHT:    return {1, -1};
        case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT: return {1, 1};
        default:                                 return {0, 0};
    }
}

// One axis of that: from `lo` to `hi` there's room (empty: not known). A menu that runs out
// of it goes to the other side, is moved, or is made shorter, as its program allows, in that
// order (xdg_positioner.constraint_adjustment).
struct Span { int32_t at, size; };
static Span placed(int32_t rect, int32_t rect_size, int anchor, int gravity, int32_t offset, int32_t size,
                   int32_t lo, int32_t hi, bool flip, bool slide, bool resize) noexcept {
    const auto where = [&](int a, int g, int32_t off) {
        const int32_t from = a < 0 ? rect : a > 0 ? rect + rect_size : rect + rect_size / 2;
        return from + off - (g < 0 ? size : g > 0 ? 0 : size / 2);
    };
    const auto fits = [&](int32_t at) { return at >= lo && at + size <= hi; };
    int32_t at = where(anchor, gravity, offset);
    if (hi <= lo || fits(at)) return {at, size};
    if (flip)
        if (const int32_t other = where(-anchor, -gravity, -offset); fits(other)) return {other, size};
    if (slide) at = std::max(lo, std::min(at, hi - size));   // (too big: its start shows)
    if (resize && !fits(at)) {
        const int32_t end = std::min(at + size, hi);
        at = std::max(at, lo);
        if (end - at >= 1) return {at, end - at};
    }
    return {at, size};
}

struct MenuPlace { int32_t x, y, w, h; };   // from the parent's content
static MenuPlace resolvePopup(const PositionerState& ps, const SurfaceState* parent) noexcept {
    // The parent's place on the screen: a window's, or a menu's in a window.
    int32_t px = 0, py = 0;
    int deep = 0;
    while (parent && parent->xdg_popup && ++deep < 32) {
        const auto* pop = static_cast<const PopupState*>(wl_resource_get_user_data(parent->xdg_popup));
        if (!pop) { parent = nullptr; break; }
        px += pop->x;
        py += pop->y;
        parent = pop->parent_state;
    }
    int32_t x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    if (parent && parent->room_w > 0) {
        px += parent->at_x;
        py += parent->at_y;
        x0 = parent->room_x - px; x1 = x0 + parent->room_w;
        y0 = parent->room_y - py; y1 = y0 + parent->room_h;
    }
    const Sides a = sidesOf(ps.anchor), g = sidesOf(ps.gravity);
    const uint32_t may = ps.constraint_adjustment;
    const Span h = placed(ps.anchor_x, ps.anchor_w, a.x, g.x, ps.offset_x, ps.width, x0, x1,
                          may & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X, may & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X,
                          may & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_X);
    const Span v = placed(ps.anchor_y, ps.anchor_h, a.y, g.y, ps.offset_y, ps.height, y0, y1,
                          may & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y, may & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y,
                          may & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_Y);
    return {h.at, v.at, h.size, v.size};
}

// ============================================================
// xdg_popup
// ============================================================

void WaylandBridge::xdgSurfaceGetPopup(wl_client* client, wl_resource* resource,
                                        uint32_t id,
                                        wl_resource* parent_xdg_surface,
                                        wl_resource* positioner_res) noexcept {
    auto* state  = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
    auto* ps     = static_cast<PositionerState*>(wl_resource_get_user_data(positioner_res));
    if (!state || !ps || !state->bridge) return;

    WaylandBridge* br = state->bridge;

    // Find the parent's SurfaceState (needed for parent_id and position tracking).
    SurfaceState* parent_state = nullptr;
    if (parent_xdg_surface) {
        parent_state = static_cast<SurfaceState*>(
            wl_resource_get_user_data(parent_xdg_surface));
    }
    const auto [px, py, pw, ph] = resolvePopup(*ps, parent_state);

    // Create xdg_popup resource.
    wl_resource* popup_res = wl_resource_create(client, &xdg_popup_interface, 1, id);
    auto* pop = new PopupState{
        .bridge        = br,
        .surface_state = state,
        .parent_state  = parent_state,
        .x             = px,
        .y             = py,
        .has_grab      = false
    };
    wl_resource_set_implementation(popup_res, &xdg_popup_implementation, pop,
        [](wl_resource* r) {
            auto* p = static_cast<PopupState*>(wl_resource_get_user_data(r));
            if (p) {
                // Remove from grab stack if present
                if (p->bridge && p->has_grab) {
                    auto& grabs = p->bridge->active_popup_grabs_;
                    grabs.erase(std::remove(grabs.begin(), grabs.end(), r), grabs.end());
                }
                if (p->surface_state) p->surface_state->xdg_popup = nullptr;
            }
            delete p;
        });

    state->xdg_popup = popup_res;
    state->configured = false; // requires ack_configure before first commit

    // Send xdg_popup.configure (position + size relative to parent).
    xdg_popup_send_configure(popup_res, px, py, pw, ph);

    // Send xdg_surface.configure (serial) to trigger ack_configure.
    uint32_t serial = ++br->configure_serial_;
    xdg_surface_send_configure(resource, serial);

    // Register with xserver as a subsurface of the parent surface.
    // This reuses the SubsurfaceCreated path so popups inherit the subsurface
    // rendering (positioned above parent, no decorations).
    if (br->ipc_connected_ && parent_state) {
        shared::RenderMessage msg{};
        msg.surface_id_ = state->id;
        msg.status_     = shared::RenderMessageStatus::SubsurfaceCreated;
        msg.stride_     = parent_state->id;   // parent_id
        msg.damage_x_   = static_cast<float>(px);
        msg.damage_y_   = static_cast<float>(py);
        std::span<const uint8_t> payload(
            reinterpret_cast<const uint8_t*>(&msg), sizeof(msg));
        (void)br->xserver_client_->sendMessage(payload);
    }

    std::cout << "[xwayland-bridge] xdg_popup: surface=" << state->id
              << " parent=" << (parent_state ? parent_state->id : 0u)
              << " at (" << px << "," << py << ") " << pw << "x" << ph << "\n";
}

void WaylandBridge::xdgPopupGrab(wl_client* /*client*/, wl_resource* resource,
                                   wl_resource* /*seat*/, uint32_t /*serial*/) noexcept {
    auto* pop = static_cast<PopupState*>(wl_resource_get_user_data(resource));
    if (!pop || !pop->bridge) return;
    pop->has_grab = true;
    // Push onto grab stack (outermost last — innermost popup is at back, dismissed first)
    pop->bridge->active_popup_grabs_.push_back(resource);
}

void WaylandBridge::xdgPopupReposition(wl_client* /*client*/, wl_resource* resource,
                                         wl_resource* positioner_res,
                                         uint32_t token) noexcept {
    auto* pop = static_cast<PopupState*>(wl_resource_get_user_data(resource));
    auto* ps  = static_cast<PositionerState*>(wl_resource_get_user_data(positioner_res));
    if (!pop || !ps || !pop->bridge || !pop->surface_state) return;

    const auto [px, py, pw, ph] = resolvePopup(*ps, pop->parent_state);
    pop->x = px;
    pop->y = py;

    // Notify xserver of new position
    if (pop->bridge->ipc_connected_ && pop->parent_state) {
        shared::RenderMessage msg{};
        msg.surface_id_ = pop->surface_state->id;
        msg.status_     = shared::RenderMessageStatus::SubsurfaceCreated;
        msg.stride_     = pop->parent_state->id;
        msg.damage_x_   = static_cast<float>(px);
        msg.damage_y_   = static_cast<float>(py);
        std::span<const uint8_t> payload(
            reinterpret_cast<const uint8_t*>(&msg), sizeof(msg));
        (void)pop->bridge->xserver_client_->sendMessage(payload);
    }

    // Send xdg_popup.repositioned + new configure
    xdg_popup_send_repositioned(resource, token);
    xdg_popup_send_configure(resource, px, py, pw, ph);
    xdg_surface_send_configure(
        pop->surface_state->xdg_surface, ++pop->bridge->configure_serial_);
}

void WaylandBridge::xdgToplevelDestroy(wl_client* /*client*/, wl_resource* resource) noexcept {
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(resource));
    surfaceGone(state);
    if (state) state->xdg_toplevel = nullptr;
    wl_resource_destroy(resource);
}

void WaylandBridge::xdgPopupDestroy(wl_client* /*client*/,
                                     wl_resource* resource) noexcept {
    if (auto* pop = static_cast<PopupState*>(wl_resource_get_user_data(resource)))
        surfaceGone(pop->surface_state);
    wl_resource_destroy(resource); // triggers destructor → clears xdg_popup from SurfaceState
}

// ============================================================
// xdg_activation_v1 + xdg_activation_token_v1
// ============================================================

void WaylandBridge::bindActivation(wl_client* client, void* data,
                                    uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(client, &xdg_activation_v1_interface, version, id);
    wl_resource_set_implementation(res, &activation_implementation, data, nullptr);
}

void WaylandBridge::activationDestroy(wl_client* /*client*/,
                                       wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::activationGetToken(wl_client* client, wl_resource* act_res,
                                        uint32_t id) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(act_res));
    wl_resource* tok = wl_resource_create(
        client, &xdg_activation_token_v1_interface,
        wl_resource_get_version(act_res), id);
    wl_resource_set_implementation(tok, &activation_token_implementation, self, nullptr);
}

void WaylandBridge::activationActivate(wl_client* /*client*/, wl_resource* /*act_res*/,
                                        const char* /*token*/,
                                        wl_resource* surface_res) noexcept {
    if (!surface_res) return;

    // The compositor decides, and says so (KeyboardSurface).
    ask(static_cast<const SurfaceState*>(wl_resource_get_user_data(surface_res)), shared::WindowAsk::Front);
}

void WaylandBridge::activationTokenSetSerial(wl_client* /*client*/, wl_resource* /*tok*/,
                                              uint32_t /*serial*/,
                                              wl_resource* /*seat*/) noexcept {}

void WaylandBridge::activationTokenSetAppId(wl_client* /*client*/, wl_resource* /*tok*/,
                                             const char* /*app_id*/) noexcept {}

void WaylandBridge::activationTokenSetSurface(wl_client* /*client*/, wl_resource* /*tok*/,
                                               wl_resource* /*surface*/) noexcept {}

void WaylandBridge::activationTokenCommit(wl_client* /*client*/,
                                           wl_resource* tok_res) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(tok_res));
    // Generate a unique token string and return it to the client
    char token_str[32];
    std::snprintf(token_str, sizeof(token_str), "freebsdx-%u",
                  self->next_activation_token_++);
    xdg_activation_token_v1_send_done(tok_res, token_str);
}

void WaylandBridge::activationTokenDestroy(wl_client* /*client*/,
                                            wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

// ============================================================
// zxdg_decoration_manager_v1 + zxdg_toplevel_decoration_v1
// ============================================================

void WaylandBridge::bindDecorationManager(wl_client* client, void* data,
                                           uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(
        client, &zxdg_decoration_manager_v1_interface, version, id);
    wl_resource_set_implementation(res, &decoration_manager_implementation, data, nullptr);
    std::cout << "[xwayland-bridge] Client bound zxdg_decoration_manager_v1.\n";
}

void WaylandBridge::decorationManagerDestroy(wl_client* /*client*/,
                                              wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::decorationManagerGetToplevelDecoration(wl_client* client,
                                                            wl_resource* manager_res,
                                                            uint32_t id,
                                                            wl_resource* toplevel) noexcept {
    uint32_t ver = wl_resource_get_version(manager_res);
    wl_resource* deco = wl_resource_create(
        client, &zxdg_toplevel_decoration_v1_interface, ver, id);
    auto* state = static_cast<SurfaceState*>(wl_resource_get_user_data(toplevel));
    // (Either can go first: a program that quits leaves the order to chance.)
    wl_resource_set_implementation(deco, &toplevel_decoration_implementation, state, [](wl_resource* r) {
        if (auto* st = static_cast<SurfaceState*>(wl_resource_get_user_data(r)); st && st->decoration == r) st->decoration = nullptr;
    });
    if (state) state->decoration = deco;

    // Ours, until the program says it would rather draw its own.
    zxdg_toplevel_decoration_v1_send_configure(
        deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

void WaylandBridge::toplevelDecorationDestroy(wl_client* /*client*/,
                                               wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

// Who draws a window's frame: told to the compositor, and to the program, which draws (or
// doesn't) from the xdg_surface.configure that follows.
void WaylandBridge::setOwnFrame(SurfaceState* state, bool own) noexcept {
    if (!state || !state->bridge) return;
    if (state->own_frame != own) {
        state->own_frame = own;
        ask(state, own ? shared::WindowAsk::OwnFrame : shared::WindowAsk::OurFrame);
    }
    if (!state->decoration) return;
    zxdg_toplevel_decoration_v1_send_configure(state->decoration,
        own ? ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE : ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    state->bridge->sendConfigure(state->surface, state->told_w, state->told_h);
}

void WaylandBridge::toplevelDecorationSetMode(wl_client* /*client*/,
                                               wl_resource* resource,
                                               uint32_t mode) noexcept {
    setOwnFrame(static_cast<SurfaceState*>(wl_resource_get_user_data(resource)),
                mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
}

void WaylandBridge::toplevelDecorationUnsetMode(wl_client* /*client*/,
                                                 wl_resource* resource) noexcept {
    // No preference stated: ours.
    setOwnFrame(static_cast<SurfaceState*>(wl_resource_get_user_data(resource)), false);
}

// ============================================================
// xdg_wm_dialog_v1
// ============================================================

void WaylandBridge::bindXdgWmDialog(wl_client* client, void* data,
                                     uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(client, &xdg_wm_dialog_v1_interface,
                                           static_cast<int>(version), id);
    wl_resource_set_implementation(res, &xdg_wm_dialog_implementation, data, nullptr);
}

void WaylandBridge::wmDialogDestroy(wl_client* /*client*/, wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::wmDialogGetXdgDialog(wl_client* client, wl_resource* manager,
                                          uint32_t id, wl_resource* toplevel) noexcept {
    auto* br = static_cast<WaylandBridge*>(wl_resource_get_user_data(manager));
    auto* ss = static_cast<SurfaceState*>(wl_resource_get_user_data(toplevel));
    if (!ss) return;

    // Error if a dialog already exists for this toplevel.
    if (ss->dialog_res) {
        wl_resource_post_error(manager, XDG_WM_DIALOG_V1_ERROR_ALREADY_USED,
            "xdg_dialog_v1 already exists for this toplevel");
        return;
    }

    auto* ds = new DialogState{br, ss, false};
    wl_resource* dialog = wl_resource_create(client, &xdg_dialog_v1_interface, 1, id);
    wl_resource_set_implementation(dialog, &xdg_dialog_implementation, ds,
        [](wl_resource* r) { delete static_cast<DialogState*>(wl_resource_get_user_data(r)); });
    ss->dialog_res = dialog;
}

void WaylandBridge::xdgDialogDestroy(wl_client* /*client*/, wl_resource* resource) noexcept {
    auto* ds = static_cast<DialogState*>(wl_resource_get_user_data(resource));
    if (ds && ds->surface_state)
        ds->surface_state->dialog_res = nullptr;
    wl_resource_destroy(resource);
}

void WaylandBridge::xdgDialogSetModal(wl_client* /*client*/, wl_resource* resource) noexcept {
    auto* ds = static_cast<DialogState*>(wl_resource_get_user_data(resource));
    if (!ds || ds->is_modal) return;
    ds->is_modal = true;
    if (ds->bridge && ds->bridge->ipc_connected_) {
        shared::RenderMessage msg{
            .surface_id_ = ds->surface_state ? ds->surface_state->id : 0,
            .status_     = shared::RenderMessageStatus::DialogModalSet,
            .width_      = 0,
            .height_     = 0,
            .stride_     = 0
        };
        (void)ds->bridge->xserver_client_->sendMessage(
            {reinterpret_cast<const uint8_t*>(&msg), sizeof(msg)});
    }
}

void WaylandBridge::xdgDialogUnsetModal(wl_client* /*client*/, wl_resource* resource) noexcept {
    auto* ds = static_cast<DialogState*>(wl_resource_get_user_data(resource));
    if (!ds || !ds->is_modal) return;
    ds->is_modal = false;
    if (ds->bridge && ds->bridge->ipc_connected_) {
        shared::RenderMessage msg{
            .surface_id_ = ds->surface_state ? ds->surface_state->id : 0,
            .status_     = shared::RenderMessageStatus::DialogModalUnset,
            .width_      = 0,
            .height_     = 0,
            .stride_     = 0
        };
        (void)ds->bridge->xserver_client_->sendMessage(
            {reinterpret_cast<const uint8_t*>(&msg), sizeof(msg)});
    }
}

} // namespace fbx::xwayland
