// The pointer, keyboard and touch: wl_seat, the compositor's input passed on, relative and locked
// pointers, cursor shapes, and text input.

#include "xserver/cursor_picture.h"
#include <sys/mman.h>
#include <unistd.h>
#include "bridge_common.h"

namespace fbx::xwayland {

static const struct wl_seat_interface seat_implementation = {
    .get_pointer  = WaylandBridge::seatGetPointer,
    .get_keyboard = WaylandBridge::seatGetKeyboard,
    .get_touch    = WaylandBridge::seatGetTouch,
    .release      = WaylandBridge::seatRelease
};

static const struct wl_pointer_interface pointer_implementation = {
    .set_cursor = WaylandBridge::pointerSetCursor,
    .release    = [](wl_client*, wl_resource* r) noexcept { wl_resource_destroy(r); }
};

static const struct wl_keyboard_interface keyboard_implementation = {
    .release = [](wl_client*, wl_resource* r) noexcept { wl_resource_destroy(r); }
};

static const struct wl_touch_interface touch_implementation = {
    .release = [](wl_client*, wl_resource* r) noexcept { wl_resource_destroy(r); }
};

static const struct zwp_relative_pointer_v1_interface relative_pointer_implementation = {
    .destroy = WaylandBridge::relativePointerDestroy
};

static const struct zwp_relative_pointer_manager_v1_interface relative_pointer_manager_implementation = {
    .destroy              = WaylandBridge::relativePointerManagerDestroy,
    .get_relative_pointer = WaylandBridge::relativePointerManagerGetRelativePointer
};

static const struct zwp_locked_pointer_v1_interface locked_pointer_implementation = {
    .destroy                   = WaylandBridge::lockedPointerDestroy,
    .set_cursor_position_hint  = WaylandBridge::lockedPointerSetCursorPositionHint,
    .set_region                = WaylandBridge::lockedPointerSetRegion
};

static const struct zwp_confined_pointer_v1_interface confined_pointer_implementation = {
    .destroy    = WaylandBridge::confinedPointerDestroy,
    .set_region = WaylandBridge::confinedPointerSetRegion
};

static const struct zwp_pointer_constraints_v1_interface pointer_constraints_implementation = {
    .destroy          = WaylandBridge::pointerConstraintsDestroy,
    .lock_pointer     = WaylandBridge::pointerConstraintsLockPointer,
    .confine_pointer  = WaylandBridge::pointerConstraintsConfinePointer
};

static const struct wp_cursor_shape_manager_v1_interface cursor_shape_manager_implementation = {
    .destroy           = WaylandBridge::cursorShapeManagerDestroy,
    .get_pointer       = WaylandBridge::cursorShapeManagerGetPointer,
    .get_tablet_tool_v2 = WaylandBridge::cursorShapeManagerGetTabletToolV2
};

static const struct wp_cursor_shape_device_v1_interface cursor_shape_device_implementation = {
    .destroy   = WaylandBridge::cursorShapeDeviceDestroy,
    .set_shape = WaylandBridge::cursorShapeDeviceSetShape
};

static const struct zwp_text_input_v3_interface text_input_v3_implementation = {
    .destroy                 = WaylandBridge::textInputDestroy,
    .enable                  = WaylandBridge::textInputEnable,
    .disable                 = WaylandBridge::textInputDisable,
    .set_surrounding_text    = WaylandBridge::textInputSetSurroundingText,
    .set_text_change_cause   = WaylandBridge::textInputSetTextChangeCause,
    .set_content_type        = WaylandBridge::textInputSetContentType,
    .set_cursor_rectangle    = WaylandBridge::textInputSetCursorRectangle,
    .commit                  = WaylandBridge::textInputCommit
};

static const struct zwp_text_input_manager_v3_interface text_input_manager_v3_implementation = {
    .destroy         = WaylandBridge::textInputManagerDestroy,
    .get_text_input  = WaylandBridge::textInputManagerGetTextInput
};

// ============================================================
// wl_seat
// ============================================================

void WaylandBridge::bindSeat(wl_client* client, void* data,
                              uint32_t version, uint32_t id) noexcept {
    wl_resource* resource = wl_resource_create(client, &wl_seat_interface, version, id);
    wl_resource_set_implementation(resource, &seat_implementation, data, nullptr);

    wl_seat_send_capabilities(resource,
        WL_SEAT_CAPABILITY_KEYBOARD | WL_SEAT_CAPABILITY_POINTER);

    if (version >= 2)
        wl_seat_send_name(resource, "seat0");

    std::cout << "[xwayland-bridge] Client bound wl_seat.\n";
}

void WaylandBridge::seatGetPointer(wl_client* client, wl_resource* seat_res,
                                    uint32_t id) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(seat_res));
    uint32_t ver = wl_resource_get_version(seat_res);
    wl_resource* ptr = wl_resource_create(client, &wl_pointer_interface, ver, id);
    wl_resource_set_implementation(ptr, &pointer_implementation, self,
        [](wl_resource* r) {
            auto* bridge = static_cast<WaylandBridge*>(wl_resource_get_user_data(r));
            if (bridge) {
                auto& v = bridge->pointer_resources_;
                v.erase(std::remove(v.begin(), v.end(), r), v.end());
            }
        });
    self->pointer_resources_.push_back(ptr);

    // Already over one of this client's surfaces?
    if (self->pointer_surface_ && wl_resource_get_client(self->pointer_surface_) == client)
        wl_pointer_send_enter(ptr, ++self->pointer_serial_, self->pointer_surface_,
            wl_fixed_from_double(self->cursor_x_),
            wl_fixed_from_double(self->cursor_y_));
}

// Tell the clients concerned the pointer has moved on from one surface to another.
void WaylandBridge::setPointerSurface(wl_resource* surface) noexcept {
    if (surface == pointer_surface_) return;
    auto each = [this](wl_resource* of, auto send) {
        for (wl_resource* ptr : pointer_resources_) {
            if (wl_resource_get_client(ptr) != wl_resource_get_client(of)) continue;
            send(ptr);
            if (wl_resource_get_version(ptr) >= WL_POINTER_FRAME_SINCE_VERSION)
                wl_pointer_send_frame(ptr);
        }
    };
    if (wl_resource* old = pointer_surface_)
        each(old, [&](wl_resource* ptr) { wl_pointer_send_leave(ptr, ++pointer_serial_, old); });
    pointer_surface_ = surface;
    if (surface)
        each(surface, [&](wl_resource* ptr) {
            wl_pointer_send_enter(ptr, ++pointer_serial_, surface,
                wl_fixed_from_double(cursor_x_), wl_fixed_from_double(cursor_y_));
        });
}

// A part of a window, and the surface it's a part of.
static const SubsurfaceState* partOf(wl_resource* surface) noexcept {
    const auto* st = static_cast<const SurfaceState*>(wl_resource_get_user_data(surface));
    const auto* ss = st && st->subsurface_resource ? static_cast<const SubsurfaceState*>(wl_resource_get_user_data(st->subsurface_resource)) : nullptr;
    return ss && ss->parent_resource ? ss : nullptr;
}
wl_resource* WaylandBridge::takesPointer(wl_resource* on) noexcept {
    for (int deep = 0; on && deep < 32; ++deep) {
        const auto* part = partOf(on);
        if (!part || !static_cast<const SurfaceState*>(wl_resource_get_user_data(on))->through) break;
        on = part->parent_resource;
    }
    return on;
}
std::pair<float, float> WaylandBridge::onSurface(float x, float y, const wl_resource* over) const noexcept {
    const auto it = surface_resources_.find(pointed_);
    wl_resource* on = it == surface_resources_.end() ? nullptr : it->second;
    if (over && takesPointer(on) != over) on = const_cast<wl_resource*>(over);
    if (!on) return {x, y};
    const auto* st = static_cast<const SurfaceState*>(wl_resource_get_user_data(on));
    if (st) { x += static_cast<float>(st->geom_x); y += static_cast<float>(st->geom_y); }
    for (int deep = 0; on != over && deep < 32; ++deep) {
        const auto* part = partOf(on);
        if (!part) break;
        x += static_cast<float>(part->cur_x);
        y += static_cast<float>(part->cur_y);
        on = part->parent_resource;
    }
    return {x, y};
}

// (Null: no window here has it.)
void WaylandBridge::focusKeyboard(wl_resource* surface) noexcept {
    if (surface == keyboard_focus_surface_) return;
    struct wl_array keys;
    wl_array_init(&keys);
    if (wl_resource* old = keyboard_focus_surface_) {
        sendTextInputLeave(old);
        for (wl_resource* kbd : keyboard_resources_)
            if (wl_resource_get_client(kbd) == wl_resource_get_client(old))
                wl_keyboard_send_leave(kbd, ++keyboard_serial_, old);
    }
    keyboard_focus_surface_ = surface;
    if (surface)
        for (wl_resource* kbd : keyboard_resources_)
            if (wl_resource_get_client(kbd) == wl_resource_get_client(surface))
            {
                wl_keyboard_send_enter(kbd, ++keyboard_serial_, surface, &keys);
                sendModifiers(kbd, 0);
            }
    wl_array_release(&keys);
    pressed_.clear();
    alt_gr_ = false;
    if (surface) sendTextInputEnter(surface);
    askToHold();   // (the pointer, if it had locked it; the desktop has let go of it for the window before)
}

static shared::XBusMessage asking(const char* service, uint32_t opcode) noexcept {
    shared::XBusMessage m{};
    m.magic_ = shared::XBUS_MAGIC;
    std::strncpy(m.service_name_, service, sizeof(m.service_name_) - 1);
    m.opcode_ = opcode;
    return m;
}
static void tell(xserver::IpcSocket& to, const shared::XBusMessage& m) noexcept {
    (void)to.sendMessage({reinterpret_cast<const uint8_t*>(&m), sizeof(m)});
}

void WaylandBridge::askKeyboard() noexcept {
    if (!ipc_connected_) return;
    tell(*xserver_client_, asking("com.freebsdx.Keymap", static_cast<uint32_t>(shared::KeymapOpcode::GetLayout)));
    tell(*xserver_client_, asking("com.freebsdx.Keymap", static_cast<uint32_t>(shared::KeymapOpcode::GetRepeat)));
}

void WaylandBridge::keyboardIs(const shared::XBusMessage& answer) noexcept {
    const auto op = static_cast<shared::KeymapOpcode>(answer.opcode_);
    if (op == shared::KeymapOpcode::GetRepeat) {
        shared::KeyRepeatState r{};
        std::memcpy(&r, answer.payload_, sizeof(r));
        if (!r.interval_ms_) return;
        const uint32_t rate = std::max(1u, 1000u / r.interval_ms_);
        if (rate == repeat_rate_ && r.delay_ms_ == repeat_delay_) return;
        repeat_rate_ = rate; repeat_delay_ = r.delay_ms_;
        for (wl_resource* kbd : keyboard_resources_)
            if (wl_resource_get_version(kbd) >= 4) wl_keyboard_send_repeat_info(kbd, static_cast<int32_t>(rate), static_cast<int32_t>(repeat_delay_));
    } else if (op == shared::KeymapOpcode::GetLayout || op == shared::KeymapOpcode::LayoutChanged) {
        shared::KeymapRequest k{};
        std::memcpy(&k, answer.payload_, sizeof(k));
        k.layout_[sizeof(k.layout_) - 1] = k.variant_[sizeof(k.variant_) - 1] = '\0';
        if (!k.layout_[0] || (layout_ == k.layout_ && variant_ == k.variant_)) return;
        layout_ = k.layout_; variant_ = k.variant_;
        (void)setupKeymap(layout_.c_str(), variant_.c_str());
        for (wl_resource* kbd : keyboard_resources_) sendKeymap(kbd);
    } else {
        return;
    }
    wl_display_flush_clients(display_.get());
}

// (Or none at all, if there's none to give.)
void WaylandBridge::sendKeymap(wl_resource* kbd) const noexcept {
    if (keymap_fd_ >= 0) {
        wl_keyboard_send_keymap(kbd, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, keymap_fd_, static_cast<uint32_t>(keymap_size_));
        return;
    }
    const int devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
    wl_keyboard_send_keymap(kbd, WL_KEYBOARD_KEYMAP_FORMAT_NO_KEYMAP, devnull, 0);
    if (devnull >= 0) close(devnull);
}

void WaylandBridge::sendModifiers(wl_resource* kbd, uint32_t depressed) noexcept {
    wl_keyboard_send_modifiers(kbd, ++keyboard_serial_, depressed, 0, locked_, 0);
}

// The desktop tells which of Shift, Ctrl, Alt and Super are down, and the character. Whether
// Caps Lock or Num Lock is on shows in the character: a key typed while another window was
// in use may have changed them.
uint32_t WaylandBridge::modifiersOf(const shared::InputMessage& key) noexcept {
    constexpr int32_t kAltGr = 100;
    const bool press = key.value_b_ != 0;
    if (key.value_a_ == kAltGr) alt_gr_ = press;
    uint32_t mods = 0, third = 0;
    if (alt_gr_ && keys_) {
        xkb_state_update_mask(keys_, 0, 0, 0, 0, 0, 0);
        if (xkb_state_key_get_one_sym(keys_, kAltGr + 8) == XKB_KEY_ISO_Level3_Shift)
            if (const auto i = xkb_keymap_mod_get_index(xkb_state_get_keymap(keys_), "Mod5"); i != XKB_MOD_INVALID) third = 1u << i;
    }
    if (key.modifiers_ & 1) mods |= 1u << xkb_mod_shift_;
    if (key.modifiers_ & 2) mods |= 1u << xkb_mod_ctrl_;
    if (key.modifiers_ & 4) mods |= third ? third : 1u << xkb_mod_alt_;   // (AltGr, where it's for more characters)
    if (key.modifiers_ & 8) mods |= 1u << xkb_mod_logo_;

    if (press && key.char_value_ >= 0x20 && keys_ && !(key.modifiers_ & (2u | 8u)) && (third || !(key.modifiers_ & 4u))) {
        const auto types = [&](uint32_t locked) {
            xkb_state_update_mask(keys_, mods, 0, locked, 0, 0, 0);
            return xkb_state_key_get_utf32(keys_, static_cast<uint32_t>(key.value_a_) + 8) == static_cast<uint32_t>(key.char_value_);
        };
        const auto bit = [&](const char* name) {
            const auto i = xkb_keymap_mod_get_index(xkb_state_get_keymap(keys_), name);
            return i == XKB_MOD_INVALID ? 0u : 1u << i;
        };
        const uint32_t caps = bit(XKB_MOD_NAME_CAPS), num = bit(XKB_MOD_NAME_NUM);
        if (!types(locked_))
            for (const uint32_t other : {locked_ ^ caps, locked_ ^ num, locked_ ^ caps ^ num})
                if (types(other)) { locked_ = other; break; }
    }
    return mods;
}

void WaylandBridge::seatGetKeyboard(wl_client* client, wl_resource* seat_res,
                                     uint32_t id) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(seat_res));
    uint32_t ver = wl_resource_get_version(seat_res);
    wl_resource* kbd = wl_resource_create(client, &wl_keyboard_interface, ver, id);
    wl_resource_set_implementation(kbd, &keyboard_implementation, self,
        [](wl_resource* r) {
            auto* bridge = static_cast<WaylandBridge*>(wl_resource_get_user_data(r));
            if (bridge) {
                auto& v = bridge->keyboard_resources_;
                v.erase(std::remove(v.begin(), v.end(), r), v.end());
            }
        });
    self->keyboard_resources_.push_back(kbd);

    self->sendKeymap(kbd);
    if (ver >= 4) wl_keyboard_send_repeat_info(kbd, static_cast<int32_t>(self->repeat_rate_), static_cast<int32_t>(self->repeat_delay_));
    self->askKeyboard();                       // (a change of the repeat isn't told: asked again for each program)

    // Send enter for the currently focused surface (if it belongs to this client)
    if (self->keyboard_focus_surface_ &&
        wl_resource_get_client(self->keyboard_focus_surface_) == client) {
        struct wl_array keys; wl_array_init(&keys);
        wl_keyboard_send_enter(kbd, ++self->keyboard_serial_,
                               self->keyboard_focus_surface_, &keys);
        wl_array_release(&keys);
        self->sendModifiers(kbd, 0);
    }

    std::cout << "[xwayland-bridge] Client bound wl_keyboard (v" << ver << ").\n";
}

void WaylandBridge::seatGetTouch(wl_client* client, wl_resource* /*resource*/,
                                  uint32_t id) noexcept {
    // Touch was not advertised in capabilities; create a graceful stub anyway
    wl_resource* touch = wl_resource_create(client, &wl_touch_interface, 1, id);
    wl_resource_set_implementation(touch, &touch_implementation, nullptr, nullptr);
}

void WaylandBridge::seatRelease(wl_client* /*client*/, wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

// ============================================================
// InputMessage translation → Wayland pointer events
// ============================================================

void WaylandBridge::handleInputMessage(const shared::InputMessage& msg) noexcept {
    using namespace shared;

    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint32_t time_ms = static_cast<uint32_t>(
        static_cast<uint64_t>(ts.tv_sec) * 1000u +
        static_cast<uint64_t>(ts.tv_nsec) / 1000000u);

    // Pointer events go to the app whose surface the pointer is over, nobody else.
    auto pointerOwner = [this](wl_resource* ptr) {
        return pointer_surface_ && wl_resource_get_client(ptr) == wl_resource_get_client(pointer_surface_);
    };

    if (msg.type_ == InputEventType::PointerSurface) {
        auto it = surface_resources_.find(static_cast<uint32_t>(msg.value_a_));
        pointed_ = static_cast<uint32_t>(msg.value_a_);
        wl_resource* on = takesPointer(it == surface_resources_.end() ? nullptr : it->second);
        if (drag_) {
            if (!drag_->over && on)            // (the desktop's drag: said where before it was said on what)
                std::tie(cursor_x_, cursor_y_) = onSurface(cursor_x_, cursor_y_, on);
            drag_->over = on;
            dragMoved();
        } else {
            setPointerSurface(on);
        }
    } else if (msg.type_ == InputEventType::KeyboardSurface) {
        auto it = surface_resources_.find(static_cast<uint32_t>(msg.value_a_));
        // (Clicked on a part of a window, or on a menu that didn't ask for the keyboard, what's
        // typed is the window's. Chromium closes a drop-down whose page loses the keyboard:
        // the choice being clicked was never taken.)
        wl_resource* on = it == surface_resources_.end() ? nullptr : it->second;
        for (int deep = 0; on && deep < 32; ++deep) {
            const auto* st = static_cast<const SurfaceState*>(wl_resource_get_user_data(on));
            const auto* menu = st && st->xdg_popup ? static_cast<const PopupState*>(wl_resource_get_user_data(st->xdg_popup)) : nullptr;
            if (const auto* part = partOf(on)) {
                on = part->parent_resource;
            } else if (menu && !menu->has_grab && menu->parent_state) {
                // (Looked for: its parent may be gone.)
                const auto up = std::ranges::find_if(surface_resources_, [&](const auto& s) { return s.second && wl_resource_get_user_data(s.second) == menu->parent_state; });
                if (up == surface_resources_.end()) break;
                on = up->second;
            } else break;
        }
        focusKeyboard(on);
    } else if (msg.type_ == InputEventType::MouseMove) {
        // The compositor sends the position within what it shows of the surface, its
        // window geometry. A client's buffer can extend beyond that (Chromium draws its
        // shadow there), and Wayland positions count from the buffer's corner.
        float x = static_cast<float>(msg.value_a_);
        float y = static_cast<float>(msg.value_b_);
        if (const wl_resource* on = drag_ ? drag_->over : pointer_surface_) std::tie(x, y) = onSurface(x, y, on);
        const float dx = x - cursor_x_;
        const float dy = y - cursor_y_;

        cursor_x_ = x;
        cursor_y_ = y;
        if (drag_) {
            dragMoved();
            wl_display_flush_clients(display_.get());
            return notifyActivity();
        }
        sendRelativeMotion(dx, dy);
        // Absolute wl_pointer.motion only when the pointer is not locked.
        if (!pointer_locked_) {
            wl_fixed_t ax = wl_fixed_from_double(cursor_x_);
            wl_fixed_t ay = wl_fixed_from_double(cursor_y_);
            for (wl_resource* ptr : pointer_resources_) {
                if (!pointerOwner(ptr)) continue;
                wl_pointer_send_motion(ptr, time_ms, ax, ay);
                if (wl_resource_get_version(ptr) >= WL_POINTER_FRAME_SINCE_VERSION)
                    wl_pointer_send_frame(ptr);
            }
        }
        notifyActivity();
    } else if (msg.type_ == InputEventType::PointerMotion) {
        // Held: it stays where it is, and this is how far it was moved.
        sendRelativeMotion(msg.value_a_, msg.value_b_);
        for (wl_resource* ptr : pointer_resources_)
            if (pointerOwner(ptr) && wl_resource_get_version(ptr) >= WL_POINTER_FRAME_SINCE_VERSION) wl_pointer_send_frame(ptr);
        notifyActivity();
    } else if (msg.type_ == InputEventType::MouseButton) {
        uint32_t button = static_cast<uint32_t>(msg.value_a_); // raw Linux BTN_* code
        uint32_t state  = static_cast<uint32_t>(msg.value_b_); // 1=pressed, 0=released

        // (Each its own bit: a release that went elsewhere is made up for by the next.)
        if (const uint32_t bit = 1u << (button & 31u); state) buttons_down_ |= bit; else buttons_down_ &= ~bit;
        if (state && drag_ && drag_->rests) dragEnds(true);   // (the next click: the drop is first)
        if (drag_ && drag_->client) {          // (its end; nothing of it is a click)
            if (!buttons_down_) dragEnds(true);
            wl_display_flush_clients(display_.get());
            return;
        }

        // A press outside the open popups dismisses them (innermost first): the grab
        // stack holds them outermost-first, so from the back. A press inside one is for
        // that popup. Dismissing it first would lose the click on the menu item.
        bool on_popup = false;
        for (wl_resource* grab : active_popup_grabs_) {
            auto* pop = static_cast<PopupState*>(wl_resource_get_user_data(grab));
            if (pop && pop->surface_state && pointer_surface_ &&
                pop->surface_state == wl_resource_get_user_data(pointer_surface_))
                on_popup = true;
        }
        if (state == 1 && !on_popup && !active_popup_grabs_.empty()) {
            wl_resource* top_popup = active_popup_grabs_.back();
            auto* pop = static_cast<PopupState*>(wl_resource_get_user_data(top_popup));
            if (pop) {
                xdg_popup_send_popup_done(top_popup);
                active_popup_grabs_.pop_back();
                pop->has_grab = false;
            }
        }

        // Clicking a window focuses it, as the compositor has just done.
        if (state == 1 && pointer_surface_) {
            auto* st = static_cast<SurfaceState*>(wl_resource_get_user_data(pointer_surface_));
            if (st && st->xdg_toplevel) focusKeyboard(pointer_surface_);
            askToHold();   // (let go of by Esc, it's held again by a click)
        }

        for (wl_resource* ptr : pointer_resources_) {
            if (!pointerOwner(ptr)) continue;
            wl_pointer_send_button(ptr, ++pointer_serial_, time_ms, button, state);
            if (wl_resource_get_version(ptr) >= WL_POINTER_FRAME_SINCE_VERSION)
                wl_pointer_send_frame(ptr);
        }
    } else if (msg.type_ == InputEventType::MouseWheel && !pointer_resources_.empty()) {
        // Positive: down, or to the right; kWheelNotch a notch.
        const bool    across = msg.value_a_ != 0;
        const int32_t turned = across ? msg.value_a_ : msg.value_b_;
        if (turned != 0) {
            for (wl_resource* ptr : pointer_resources_) {
                if (!pointerOwner(ptr)) continue;
                wl_pointer_send_axis(ptr, time_ms,
                    across ? WL_POINTER_AXIS_HORIZONTAL_SCROLL : WL_POINTER_AXIS_VERTICAL_SCROLL,
                    wl_fixed_from_double(turned * 10.0 / shared::kWheelNotch));   // (10 a notch, as Wayland's own)
                if (wl_resource_get_version(ptr) >= WL_POINTER_FRAME_SINCE_VERSION)
                    wl_pointer_send_frame(ptr);
            }
        }
    } else if (msg.type_ == InputEventType::ImePreedit || msg.type_ == InputEventType::ImeCommit) {
        imeText(msg);
    } else if (msg.type_ == InputEventType::ImeQuery) {
        imeQuestion(static_cast<uint32_t>(msg.value_a_));
    } else if (msg.type_ == InputEventType::KeyPress && !keyboard_resources_.empty()) {
        uint32_t keycode   = static_cast<uint32_t>(msg.value_a_);
        uint32_t key_state = static_cast<uint32_t>(msg.value_b_); // 1=pressed, 0=released

        const uint32_t mods_depressed = modifiersOf(msg);
        if (drag_ && drag_->client && keycode == 1) {         // Esc
            if (key_state) dragEnds(false);
            wl_display_flush_clients(display_.get());
            return;
        }
        // A key held down: the program types it again by itself (wl_keyboard.repeat_info),
        // so the desktop's own repeats aren't passed on. But one whose press the input
        // method took (Backspace, a syllable's last letter) is new to the program.
        const auto down = std::ranges::find(pressed_, keycode);
        if (key_state) {
            if (down != pressed_.end()) return;
            pressed_.push_back(keycode);
        } else {
            if (down == pressed_.end()) return;
            pressed_.erase(down);
        }

        // Keys go to the focused app only: anyone else hearing them is a keylogger.
        for (wl_resource* kbd : keyboard_resources_) {
            if (!keyboard_focus_surface_ ||
                wl_resource_get_client(kbd) != wl_resource_get_client(keyboard_focus_surface_)) continue;
            // Modifiers first: they're what the key that follows is read with.
            sendModifiers(kbd, mods_depressed);
            wl_keyboard_send_key(kbd, ++keyboard_serial_, time_ms, keycode,
                key_state ? WL_KEYBOARD_KEY_STATE_PRESSED
                          : WL_KEYBOARD_KEY_STATE_RELEASED);
        }
        notifyActivity();
        // Plain typing is these key events: clients turn them into text with the keymap.
        // Sending it through zwp_text_input_v3 as well typed every character twice. (That's
        // for what the input method makes: imeText.)
    }

    wl_display_flush_clients(display_.get());
}

static void holdMessage(xserver::IpcSocket& to, uint32_t surface, bool on) noexcept {
    shared::XBusMessage m{};
    m.magic_ = shared::XBUS_MAGIC;
    std::strncpy(m.service_name_, "com.freebsdx.Shell", sizeof(m.service_name_) - 1);
    m.opcode_ = static_cast<uint32_t>(shared::ShellOpcode::PointerHold);
    const shared::FullscreenRequest r{surface, on ? 1u : 0u};
    std::memcpy(m.payload_, &r, sizeof(r));
    (void)to.sendMessage({reinterpret_cast<const uint8_t*>(&m), sizeof(m)});
}

void WaylandBridge::askToHold() noexcept {
    if (!ipc_connected_ || pointer_locked_ || !locked_pointer_resource_ || !keyboard_focus_surface_ ||
        wl_resource_get_client(locked_pointer_resource_) != wl_resource_get_client(keyboard_focus_surface_)) return;
    const auto* st = static_cast<const SurfaceState*>(wl_resource_get_user_data(keyboard_focus_surface_));
    if (!st) return;
    hold_asked_ = st->id;
    holdMessage(*xserver_client_, hold_asked_, true);
}

void WaylandBridge::letGo() noexcept {
    if (ipc_connected_ && hold_asked_) holdMessage(*xserver_client_, hold_asked_, false);
    hold_asked_ = 0;
    pointer_locked_ = false;
}

void WaylandBridge::pointerHeld(uint32_t surface, bool on) noexcept {
    if (surface != hold_asked_ || on == pointer_locked_) return;
    if (!locked_pointer_resource_) return;
    pointer_locked_ = on;
    if (on) {
        zwp_locked_pointer_v1_send_locked(locked_pointer_resource_);
    } else {
        zwp_locked_pointer_v1_send_unlocked(locked_pointer_resource_);
        const auto* d = static_cast<const LockedPointerData*>(wl_resource_get_user_data(locked_pointer_resource_));
        if (d && !d->persistent) locked_pointer_resource_ = nullptr;   // (a lock for once: over)
    }
    wl_display_flush_clients(display_.get());
}

// To the program the pointer is with; every other one heard it as well.
void WaylandBridge::sendRelativeMotion(double dx, double dy) noexcept {
    if (relative_pointer_resources_.empty() || !pointer_surface_) return;
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t us = static_cast<uint64_t>(ts.tv_sec) * 1000000u + static_cast<uint64_t>(ts.tv_nsec) / 1000u;
    const wl_fixed_t fx = wl_fixed_from_double(dx), fy = wl_fixed_from_double(dy);
    for (wl_resource* rp : relative_pointer_resources_)
        if (wl_resource_get_client(rp) == wl_resource_get_client(pointer_surface_))
            zwp_relative_pointer_v1_send_relative_motion(rp, static_cast<uint32_t>(us >> 32), static_cast<uint32_t>(us), fx, fy, fx, fy);
}

// ============================================================
// zwp_relative_pointer_manager_v1 + zwp_relative_pointer_v1
// ============================================================

void WaylandBridge::bindRelativePointerManager(wl_client* client, void* data,
                                                uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(
        client, &zwp_relative_pointer_manager_v1_interface, version, id);
    wl_resource_set_implementation(res, &relative_pointer_manager_implementation, data, nullptr);
}

void WaylandBridge::relativePointerManagerDestroy(wl_client*, wl_resource* res) noexcept {
    wl_resource_destroy(res);
}

void WaylandBridge::relativePointerManagerGetRelativePointer(
        wl_client* client, wl_resource* manager_res, uint32_t id,
        wl_resource* /*pointer_res*/) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(manager_res));
    wl_resource* rp = wl_resource_create(
        client, &zwp_relative_pointer_v1_interface,
        wl_resource_get_version(manager_res), id);

    auto* rd = new RelativePointerData{self};
    wl_resource_set_implementation(rp, &relative_pointer_implementation, rd,
        [](wl_resource* r) {
            auto* d = static_cast<RelativePointerData*>(wl_resource_get_user_data(r));
            if (d && d->bridge) {
                auto& v = d->bridge->relative_pointer_resources_;
                v.erase(std::remove(v.begin(), v.end(), r), v.end());
            }
            delete d;
        });
    self->relative_pointer_resources_.push_back(rp);
    std::cout << "[xwayland-bridge] Client bound zwp_relative_pointer_v1.\n";
}

void WaylandBridge::relativePointerDestroy(wl_client*, wl_resource* res) noexcept {
    wl_resource_destroy(res);
}

// ============================================================
// zwp_pointer_constraints_v1 + zwp_locked_pointer_v1 + zwp_confined_pointer_v1
// ============================================================

void WaylandBridge::bindPointerConstraints(wl_client* client, void* data,
                                            uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(
        client, &zwp_pointer_constraints_v1_interface, version, id);
    wl_resource_set_implementation(res, &pointer_constraints_implementation, data, nullptr);
}

void WaylandBridge::pointerConstraintsDestroy(wl_client*, wl_resource* res) noexcept {
    wl_resource_destroy(res);
}

void WaylandBridge::pointerConstraintsLockPointer(
        wl_client* client, wl_resource* constraints_res, uint32_t id,
        wl_resource* /*surface_res*/, wl_resource* /*pointer_res*/,
        wl_resource* /*region_res*/, uint32_t lifetime) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(constraints_res));

    wl_resource* lp = wl_resource_create(
        client, &zwp_locked_pointer_v1_interface,
        wl_resource_get_version(constraints_res), id);

    auto* ld = new LockedPointerData{self, lifetime == ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT};
    wl_resource_set_implementation(lp, &locked_pointer_implementation, ld,
        [](wl_resource* r) {
            auto* d = static_cast<LockedPointerData*>(wl_resource_get_user_data(r));
            if (d && d->bridge && d->bridge->locked_pointer_resource_ == r) {
                d->bridge->locked_pointer_resource_ = nullptr;
                d->bridge->letGo();
                std::cout << "[xwayland-bridge] Pointer unlocked.\n";
            }
            delete d;
        });

    if (self->pointer_locked_) self->letGo();                 // (another's, before it)
    self->locked_pointer_resource_ = lp;
    self->askToHold();
    std::cout << "[xwayland-bridge] Pointer locked by client.\n";
}

void WaylandBridge::pointerConstraintsConfinePointer(
        wl_client* client, wl_resource* constraints_res, uint32_t id,
        wl_resource* surface_res, wl_resource* /*pointer_res*/,
        wl_resource* /*region_res*/, uint32_t /*lifetime*/) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(constraints_res));

    wl_resource* cp = wl_resource_create(
        client, &zwp_confined_pointer_v1_interface,
        wl_resource_get_version(constraints_res), id);

    auto* cd = new ConfinedPointerData{self, surface_res};
    wl_resource_set_implementation(cp, &confined_pointer_implementation, cd,
        [](wl_resource* r) {
            auto* d = static_cast<ConfinedPointerData*>(wl_resource_get_user_data(r));
            if (d && d->bridge) {
                zwp_confined_pointer_v1_send_unconfined(r);
            }
            delete d;
        });

    zwp_confined_pointer_v1_send_confined(cp);
    std::cout << "[xwayland-bridge] Pointer confined by client.\n";
}

void WaylandBridge::lockedPointerDestroy(wl_client*, wl_resource* res) noexcept {
    wl_resource_destroy(res); // destructor lambda above handles unlock
}

void WaylandBridge::lockedPointerSetCursorPositionHint(wl_client*, wl_resource* /*res*/,
                                                        wl_fixed_t /*x*/, wl_fixed_t /*y*/) noexcept {
    // Hint where to warp the cursor on unlock; ignored (DRM cursor stays put)
}

void WaylandBridge::lockedPointerSetRegion(wl_client*, wl_resource*, wl_resource*) noexcept {}

void WaylandBridge::confinedPointerDestroy(wl_client*, wl_resource* res) noexcept {
    wl_resource_destroy(res);
}

void WaylandBridge::confinedPointerSetRegion(wl_client*, wl_resource*, wl_resource*) noexcept {}

// ============================================================
// zwp_text_input_manager_v3 + zwp_text_input_v3
// ============================================================

void WaylandBridge::bindTextInputManager(wl_client* client, void* data,
                                          uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(client,
        &zwp_text_input_manager_v3_interface, version, id);
    wl_resource_set_implementation(res, &text_input_manager_v3_implementation, data, nullptr);
}

void WaylandBridge::textInputManagerDestroy(wl_client* /*client*/,
                                             wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::textInputManagerGetTextInput(wl_client* client, wl_resource* mgr,
                                                  uint32_t id, wl_resource* /*seat*/) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(mgr));
    auto* tis  = new TextInputState{ .bridge = self };

    wl_resource* ti = wl_resource_create(client, &zwp_text_input_v3_interface, 1, id);
    wl_resource_set_implementation(ti, &text_input_v3_implementation, tis,
        [](wl_resource* res) {
            auto* s = static_cast<TextInputState*>(wl_resource_get_user_data(res));
            if (s && s->bridge) {
                auto& v = s->bridge->text_input_resources_;
                v.erase(std::remove(v.begin(), v.end(), res), v.end());
                if (s->enabled) s->bridge->imeOff();
            }
            delete s;
        });

    self->text_input_resources_.push_back(ti);

    // If there is already a keyboard-focused surface belonging to this client, send enter now
    if (self->keyboard_focus_surface_ &&
        wl_resource_get_client(self->keyboard_focus_surface_) == client) {
        tis->focused_surface = self->keyboard_focus_surface_;
        zwp_text_input_v3_send_enter(ti, self->keyboard_focus_surface_);
    }
}

void WaylandBridge::textInputDestroy(wl_client* /*client*/,
                                      wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

// The desktop's input method and a program's text field: the program says a field is in use,
// and the input method composes for it (text_input's preedit) and types what's finished.

TextInputState* WaylandBridge::fieldInUse(wl_resource** which) const noexcept {
    for (wl_resource* ti : text_input_resources_) {
        auto* tis = static_cast<TextInputState*>(wl_resource_get_user_data(ti));
        if (!tis || !tis->enabled || !tis->focused_surface || tis->focused_surface != keyboard_focus_surface_) continue;
        if (which) *which = ti;
        return tis;
    }
    return nullptr;
}

void WaylandBridge::imeOn() noexcept {
    if (!ipc_connected_) return;
    ime_on_ = true;
    tell(*xserver_client_, asking("com.freebsdx.IME", static_cast<uint32_t>(shared::IMEOpcode::Activate)));
}

// (On once more first: that forgets what it was composing, which the program has by now.
// It would type it here again, into the field that's next.)
void WaylandBridge::imeOff() noexcept {
    if (!ime_on_ || !ipc_connected_) return;
    imeOn();
    ime_on_ = false;
    tell(*xserver_client_, asking("com.freebsdx.IME", static_cast<uint32_t>(shared::IMEOpcode::Deactivate)));
}

void WaylandBridge::imeText(const shared::InputMessage& msg) noexcept {
    if (!ime_text_.take(msg)) return;
    wl_resource* ti = nullptr;
    auto* tis = fieldInUse(&ti);
    if (!tis) return;
    const std::string& text = ime_text_.text();
    if (msg.type_ == shared::InputEventType::ImePreedit) {
        if (text.empty() && tis->composing.empty()) return;
        tis->composing = text;
        const auto end = static_cast<int32_t>(text.size());
        zwp_text_input_v3_send_preedit_string(ti, text.empty() ? nullptr : text.c_str(), end, end);
    } else {
        tis->composing.clear();                // (done without a preedit takes it away)
        const auto& f = tis->field;
        const auto caret = static_cast<std::size_t>(std::clamp<int32_t>(f.caret, 0, static_cast<int32_t>(f.around.size())));
        if (const auto before = caret - ime_text_.replaceFrom(f.around, caret); before && f.caret == f.anchor)
            zwp_text_input_v3_send_delete_surrounding_text(ti, static_cast<uint32_t>(before), 0);
        zwp_text_input_v3_send_commit_string(ti, text.c_str());
    }
    zwp_text_input_v3_send_done(ti, tis->serial);
    notifyActivity();
}

// For Hanja: what's selected or before the caret, and where that is in the window.
void WaylandBridge::imeQuestion(uint32_t number) noexcept {
    const auto* tis = fieldInUse();
    if (!tis || !ipc_connected_) return;
    const auto& f = tis->field;
    const auto size = static_cast<int32_t>(f.around.size());
    const int32_t a = std::clamp(std::min(f.caret, f.anchor), 0, size), b = std::clamp(std::max(f.caret, f.anchor), 0, size);
    shared::IMEContext c{};
    c.query_ = number;
    c.selected_ = a != b ? 1u : 0u;
    const auto from = static_cast<std::size_t>(a != b ? a : 0), to = static_cast<std::size_t>(b);
    std::size_t begin = std::max(from, to - std::min(to, sizeof(c.text_)));
    while (begin < to && (static_cast<unsigned char>(f.around[begin]) & 0xC0) == 0x80) ++begin;
    c.bytes_ = static_cast<uint32_t>(to - begin);
    std::memcpy(c.text_, f.around.data() + begin, to - begin);
    const auto* st = static_cast<const SurfaceState*>(wl_resource_get_user_data(tis->focused_surface));
    c.x_ = static_cast<float>(f.x - (st ? st->geom_x : 0));
    c.y_ = static_cast<float>(f.y - (st ? st->geom_y : 0));
    c.height_ = static_cast<float>(f.height);
    auto m = asking("com.freebsdx.IME", static_cast<uint32_t>(shared::IMEOpcode::Context));
    std::memcpy(m.payload_, &c, sizeof(c));
    tell(*xserver_client_, m);
}

static TextInputState* inputOf(wl_resource* r) noexcept { return static_cast<TextInputState*>(wl_resource_get_user_data(r)); }

// (All of it counts from the next commit; enable begins afresh.)
void WaylandBridge::textInputEnable(wl_client*, wl_resource* resource) noexcept {
    auto* tis = inputOf(resource);
    if (!tis) return;
    tis->pending_enabled = tis->asked = true;
    tis->pending = {};
}

void WaylandBridge::textInputDisable(wl_client*, wl_resource* resource) noexcept {
    if (auto* tis = inputOf(resource)) tis->pending_enabled = tis->asked = false;
}

void WaylandBridge::textInputSetSurroundingText(wl_client*, wl_resource* resource, const char* text,
                                                 int32_t cursor, int32_t anchor) noexcept {
    auto* tis = inputOf(resource);
    if (!tis) return;
    tis->pending.around = text ? text : "";
    tis->pending.caret  = cursor;
    tis->pending.anchor = anchor;
}

void WaylandBridge::textInputSetTextChangeCause(wl_client*, wl_resource*, uint32_t /*cause*/) noexcept {}

void WaylandBridge::textInputSetContentType(wl_client*, wl_resource* resource, uint32_t hint, uint32_t purpose) noexcept {
    if (auto* tis = inputOf(resource))
        tis->pending.secret = purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PASSWORD || purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PIN ||
                              (hint & (ZWP_TEXT_INPUT_V3_CONTENT_HINT_HIDDEN_TEXT | ZWP_TEXT_INPUT_V3_CONTENT_HINT_SENSITIVE_DATA)) != 0;
}

void WaylandBridge::textInputSetCursorRectangle(wl_client*, wl_resource* resource, int32_t x, int32_t y,
                                                 int32_t /*width*/, int32_t height) noexcept {
    auto* tis = inputOf(resource);
    if (!tis) return;
    tis->pending.x = x; tis->pending.y = y; tis->pending.height = height;
}

void WaylandBridge::textInputCommit(wl_client*, wl_resource* resource) noexcept {
    auto* tis = inputOf(resource);
    if (!tis) return;
    ++tis->serial;
    if (!tis->focused_surface) return;         // (none of it counts, by the protocol)
    const bool was = tis->enabled && !tis->field.secret;
    tis->enabled = tis->pending_enabled;
    tis->field   = tis->pending;
    const bool on = tis->enabled && !tis->field.secret, afresh = std::exchange(tis->asked, false);
    if (on && (!was || afresh)) {
        tis->composing.clear();
        tis->bridge->imeOn();
    } else if (was && !on) {
        tis->composing.clear();
        tis->bridge->imeOff();
    }
}

void WaylandBridge::textInputSurfaceGone(wl_resource* surface) noexcept {
    for (wl_resource* ti : text_input_resources_) {
        auto* tis = inputOf(ti);
        if (!tis || tis->focused_surface != surface) continue;
        if (tis->enabled) imeOff();
        tis->focused_surface = nullptr;
        tis->enabled = tis->pending_enabled = tis->asked = false;
        tis->composing.clear();
    }
}

void WaylandBridge::sendTextInputEnter(wl_resource* surface) noexcept {
    if (!surface) return;
    wl_client* client = wl_resource_get_client(surface);
    for (wl_resource* ti : text_input_resources_) {
        if (wl_resource_get_client(ti) != client) continue;
        auto* tis = static_cast<TextInputState*>(wl_resource_get_user_data(ti));
        if (tis) tis->focused_surface = surface;
        zwp_text_input_v3_send_enter(ti, surface);
    }
}

void WaylandBridge::sendTextInputLeave(wl_resource* surface) noexcept {
    if (!surface) return;
    wl_client* client = wl_resource_get_client(surface);
    for (wl_resource* ti : text_input_resources_) {
        if (wl_resource_get_client(ti) != client) continue;
        auto* tis = static_cast<TextInputState*>(wl_resource_get_user_data(ti));
        if (tis) {
            if (tis->enabled && !tis->composing.empty()) {   // the syllable that was being typed is typed
                zwp_text_input_v3_send_commit_string(ti, tis->composing.c_str());
                zwp_text_input_v3_send_done(ti, tis->serial);
            }
            if (tis->enabled) imeOff();
            tis->composing.clear();
            tis->focused_surface = nullptr;
            tis->enabled = tis->pending_enabled = tis->asked = false;
        }
        zwp_text_input_v3_send_leave(ti, surface);
    }
}

// ============================================================
// wp_cursor_shape_manager_v1 + wp_cursor_shape_device_v1
// ============================================================

void WaylandBridge::bindCursorShapeManager(wl_client* client, void* data,
                                            uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(client, &wp_cursor_shape_manager_v1_interface,
                                           static_cast<int>(version), id);
    wl_resource_set_implementation(res, &cursor_shape_manager_implementation, data, nullptr);
}

void WaylandBridge::cursorShapeManagerDestroy(wl_client* /*client*/,
                                               wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::cursorShapeManagerGetPointer(wl_client* client, wl_resource* manager,
                                                  uint32_t id,
                                                  wl_resource* /*pointer*/) noexcept {
    auto* br = static_cast<WaylandBridge*>(wl_resource_get_user_data(manager));
    auto* ds = new CursorShapeDeviceState{br};
    wl_resource* dev = wl_resource_create(client, &wp_cursor_shape_device_v1_interface, 1, id);
    wl_resource_set_implementation(dev, &cursor_shape_device_implementation, ds,
        [](wl_resource* r) {
            delete static_cast<CursorShapeDeviceState*>(wl_resource_get_user_data(r));
        });
}

void WaylandBridge::cursorShapeManagerGetTabletToolV2(wl_client* /*client*/,
                                                       wl_resource* /*manager*/,
                                                       uint32_t /*id*/,
                                                       wl_resource* /*tablet_tool*/) noexcept {
    // Tablet tools are not implemented.
}

void WaylandBridge::cursorShapeDeviceDestroy(wl_client* /*client*/,
                                              wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

// A pointer of the program's own: none at all is hidden (35, the desktop's own number for that).
// Its picture may be drawn before this or after (surfaceCommit); the arrow till it is.
void WaylandBridge::pointerSetCursor(wl_client* client, wl_resource* pointer, uint32_t /*serial*/,
                                     wl_resource* surface, int32_t hot_x, int32_t hot_y) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(pointer));
    if (surface) static_cast<SurfaceState*>(wl_resource_get_user_data(surface))->no_window = true;
    if (!self || !self->pointsAt(client)) return;
    self->cursor_surface_ = surface;
    self->cursor_hot_x_ = hot_x;
    self->cursor_hot_y_ = hot_y;
    if (surface) self->showOwnPointer();
    else self->setCursorShape(35);
}

// The picture on cursor_surface_, at the size it's to be on the screen (cursor_picture.h).
void WaylandBridge::showOwnPointer() noexcept {
    if (!cursor_surface_ || !ipc_connected_ || !pointer_surface_ || !pointsAt(wl_resource_get_client(cursor_surface_))) return;
    const auto& s = *static_cast<SurfaceState*>(wl_resource_get_user_data(cursor_surface_));
    if (s.picture.empty()) { setCursorShape(1); return; }
    const double w = s.viewport_dst_w > 0 ? s.viewport_dst_w : double(s.picture_w) / std::max(1, s.buffer_scale);
    const double h = s.viewport_dst_h > 0 ? s.viewport_dst_h : double(s.picture_h) / std::max(1, s.buffer_scale);
    const double scale = preferredScale() / 120.0;
    const auto made = xserver::cursorpicture::fitted(s.picture.data(), s.picture_w, s.picture_h, s.picture_w, w * scale, h * scale,
                                                     cursor_hot_x_ / w, cursor_hot_y_ / h);
    const int fd = memfd_create("pointer", MFD_CLOEXEC);
    if (fd < 0) return;
    if (::pwrite(fd, made.pixels.data(), sizeof(made.pixels), 0) == static_cast<ssize_t>(sizeof(made.pixels))) {
        auto msg = asking("com.freebsdx.Input", 0x03);
        const uint32_t shape = xserver::cursorpicture::kOwnPicture;
        std::memcpy(msg.payload_, &shape, sizeof(shape));
        std::memcpy(msg.payload_ + 4, &made.hot_x, 4);
        std::memcpy(msg.payload_ + 8, &made.hot_y, 4);
        (void)xserver_client_->sendMessage({reinterpret_cast<const uint8_t*>(&msg), sizeof(msg)}, fd);
    }
    ::close(fd);
}

// (One that has lost the pointer, and hasn't heard yet, doesn't change another's.)
bool WaylandBridge::pointsAt(wl_client* client) const noexcept {
    return !drag_ && pointer_surface_ && wl_resource_get_client(pointer_surface_) == client;
}

void WaylandBridge::cursorShapeDeviceSetShape(wl_client* client, wl_resource* resource,
                                               uint32_t /*serial*/, uint32_t shape) noexcept {
    auto* ds = static_cast<CursorShapeDeviceState*>(wl_resource_get_user_data(resource));
    if (!ds || !ds->bridge || !ds->bridge->ipc_connected_) return;

    // Validate: version 1 of the protocol defines shape values 1..34.
    if (shape < 1 || shape > 34) {
        wl_resource_post_error(resource, WP_CURSOR_SHAPE_DEVICE_V1_ERROR_INVALID_SHAPE,
                               "invalid cursor shape value %u", shape);
        return;
    }

    if (!ds->bridge->pointsAt(client)) return;
    ds->bridge->cursor_surface_ = nullptr;
    ds->bridge->setCursorShape(shape);
}

void WaylandBridge::setCursorShape(uint32_t shape) noexcept {
    if (!ipc_connected_) return;
    auto msg = asking("com.freebsdx.Input", 0x03);
    std::memcpy(msg.payload_, &shape, sizeof(shape));
    tell(*xserver_client_, msg);
}

} // namespace fbx::xwayland
