// Copy and paste, and dragging, between Wayland apps: wl_data_device_manager. (clipboard.cc joins
// it to the desktop's own clipboard.)

#include "bridge_common.h"

#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace fbx::xwayland {

static const struct wl_data_offer_interface data_offer_implementation = {
    .accept      = WaylandBridge::dataOfferAccept,
    .receive     = WaylandBridge::dataOfferReceive,
    .destroy     = WaylandBridge::dataOfferDestroy,
    .finish      = WaylandBridge::dataOfferFinish,
    .set_actions = WaylandBridge::dataOfferSetActions
};

static const struct wl_data_source_interface data_source_implementation = {
    .offer       = WaylandBridge::dataSourceOffer,
    .destroy     = WaylandBridge::dataSourceDestroy,
    .set_actions = WaylandBridge::dataSourceSetActions
};

static const struct wl_data_device_interface data_device_implementation = {
    .start_drag    = WaylandBridge::dataDeviceStartDrag,
    .set_selection = WaylandBridge::dataDeviceSetSelection,
    .release       = WaylandBridge::dataDeviceRelease
};

static const struct wl_data_device_manager_interface data_device_manager_implementation = {
    .create_data_source = WaylandBridge::dataDeviceManagerCreateDataSource,
    .get_data_device    = WaylandBridge::dataDeviceManagerGetDataDevice
};

// ============================================================
// wl_data_device_manager + wl_data_source + wl_data_device + wl_data_offer
// ============================================================

void WaylandBridge::bindDataDeviceManager(wl_client* client, void* data,
                                           uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(
        client, &wl_data_device_manager_interface, version, id);
    wl_resource_set_implementation(res, &data_device_manager_implementation, data, nullptr);
}

void WaylandBridge::dataDeviceManagerCreateDataSource(wl_client* client,
                                                       wl_resource* manager_res,
                                                       uint32_t id) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(manager_res));
    uint32_t ver = wl_resource_get_version(manager_res);
    wl_resource* src = wl_resource_create(client, &wl_data_source_interface, ver, id);

    auto* state = new DataSourceState{self};
    wl_resource_set_implementation(src, &data_source_implementation, state,
        [](wl_resource* r) {
            auto* s = static_cast<DataSourceState*>(wl_resource_get_user_data(r));
            // If this was the active selection, clear it
            if (s && s->bridge) s->bridge->dragForget(r);
            if (s && s->bridge && s->bridge->current_selection_source_ == r) {
                s->bridge->current_selection_source_ = nullptr;
                s->bridge->offerAgain();       // (the desktop has it still)
            }
            if (s && s->bridge)
                for (wl_resource* o : s->bridge->data_offer_resources_)
                    if (auto* of = static_cast<DataOfferState*>(wl_resource_get_user_data(o)); of->source_resource == r) of->source_resource = nullptr, of->gone = true;
            delete s;
        });
}

void WaylandBridge::dataDeviceManagerGetDataDevice(wl_client* client,
                                                    wl_resource* manager_res,
                                                    uint32_t id,
                                                    wl_resource* /*seat_res*/) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(manager_res));
    uint32_t ver = wl_resource_get_version(manager_res);
    wl_resource* dev = wl_resource_create(client, &wl_data_device_interface, ver, id);

    wl_resource_set_implementation(dev, &data_device_implementation, self,
        [](wl_resource* r) {
            auto* bridge = static_cast<WaylandBridge*>(wl_resource_get_user_data(r));
            if (bridge) {
                bridge->dragForget(r);
                auto& v = bridge->data_device_resources_;
                v.erase(std::remove(v.begin(), v.end(), r), v.end());
            }
        });
    self->data_device_resources_.push_back(dev);

    // Advertise current selection to the new device immediately
    self->sendSelectionTo(dev);
    wl_display_flush_clients(self->display_.get());
}

// --- wl_data_source ---

void WaylandBridge::dataSourceOffer(wl_client* /*client*/, wl_resource* src_res,
                                     const char* mime_type) noexcept {
    auto* state = static_cast<DataSourceState*>(wl_resource_get_user_data(src_res));
    if (state) state->mime_types.emplace_back(mime_type);
}

void WaylandBridge::dataSourceDestroy(wl_client* /*client*/,
                                       wl_resource* resource) noexcept {
    wl_resource_destroy(resource); // destructor lambda above handles selection cleanup
}

void WaylandBridge::dataSourceSetActions(wl_client* /*client*/, wl_resource* res,
                                          uint32_t dnd_actions) noexcept {
    if (auto* s = static_cast<DataSourceState*>(wl_resource_get_user_data(res))) s->actions = dnd_actions;
}

// --- wl_data_device ---

// ── Dragging ─────────────────────────────────────────────────────────────────

static bool copes(wl_resource* r, int since) noexcept { return wl_resource_get_version(r) >= since; }

// A program waits for the end of a drag it began: one that can't be is over at once. (Never
// answered, Chromium was deaf to the mouse from the first drag on.)
void WaylandBridge::dataDeviceStartDrag(wl_client* client, wl_resource* dev, wl_resource* source,
                                         wl_resource* /*origin*/, wl_resource* icon, uint32_t /*serial*/) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(dev));
    if (icon) static_cast<SurfaceState*>(wl_resource_get_user_data(icon))->no_window = true;
    if (self->drag_ || !self->buttons_down_ || !self->pointer_surface_ || wl_resource_get_client(self->pointer_surface_) != client) {
        if (source) wl_data_source_send_cancelled(source);
        return;
    }
    Drag d;
    d.source = source;
    d.client = client;
    d.over   = self->pointer_surface_;
    self->setPointerSurface(nullptr);
    self->drag_ = std::move(d);
    self->dragMoved();
}

void WaylandBridge::dragMoved() noexcept {
    if (!drag_ || drag_->rests) return;
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    // While the button's down the pointer is told as on the surface it was pressed on, past its edge too.
    wl_resource* on = drag_->over;
    if (on) {
        const auto* st = static_cast<const SurfaceState*>(wl_resource_get_user_data(on));
        const float x = cursor_x_ - static_cast<float>(st->geom_x), y = cursor_y_ - static_cast<float>(st->geom_y);
        if (x < 0 || y < 0 || (st->geom_w > 0 && x >= static_cast<float>(st->geom_w)) || (st->geom_h > 0 && y >= static_cast<float>(st->geom_h))) on = nullptr;
    }
    if (!on && drag_->source && drag_->out == Drag::Out::No) dragLeaves();
    if (on != drag_->onto) dragOnto(on);
    else if (drag_->device)
        wl_data_device_send_motion(drag_->device, static_cast<uint32_t>(ts.tv_sec * 1000 + ts.tv_nsec / 1000000),
                                   wl_fixed_from_double(cursor_x_), wl_fixed_from_double(cursor_y_));
    dragAgreed();
}

void WaylandBridge::dragOnto(wl_resource* surface) noexcept {
    if (drag_->device) wl_data_device_send_leave(drag_->device);
    if (drag_->offer)
        if (auto* o = static_cast<DataOfferState*>(wl_resource_get_user_data(drag_->offer)); !o->dropped) o->source_resource = nullptr, o->gone = true;
    for (const auto& [mime, fd] : drag_->asked) ::close(fd);
    drag_->asked.clear();
    drag_->onto = surface;
    drag_->device = drag_->offer = nullptr;
    drag_->accepted = false;
    drag_->action = 0;
    if (!surface) return;
    wl_client* to = wl_resource_get_client(surface);
    if (drag_->client && !drag_->source && to != drag_->client) return;       // (within one program only)
    const auto dev = std::ranges::find_if(data_device_resources_, [&](wl_resource* d) { return wl_resource_get_client(d) == to; });
    if (dev == data_device_resources_.end()) return;
    drag_->device = *dev;
    if (drag_->source || !drag_->client) {
        auto* src = drag_->source ? static_cast<DataSourceState*>(wl_resource_get_user_data(drag_->source)) : nullptr;
        drag_->offer = makeOffer(*dev, drag_->source, src ? src->mime_types : drag_->mimes, true);
        if (drag_->offer && copes(drag_->offer, WL_DATA_OFFER_SOURCE_ACTIONS_SINCE_VERSION))
            wl_data_offer_send_source_actions(drag_->offer, src ? src->actions : static_cast<uint32_t>(WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY));
    }
    wl_data_device_send_enter(*dev, ++pointer_serial_, surface, wl_fixed_from_double(cursor_x_), wl_fixed_from_double(cursor_y_), drag_->offer);
}

void WaylandBridge::dragAgreed() noexcept {
    if (!drag_) return;
    constexpr uint32_t kCopy = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY, kMove = WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE;
    auto* src = drag_->source ? static_cast<DataSourceState*>(wl_resource_get_user_data(drag_->source)) : nullptr;
    uint32_t action = 0;
    if (drag_->offer) {
        const auto* o = static_cast<const DataOfferState*>(wl_resource_get_user_data(drag_->offer));
        const bool old = !copes(drag_->offer, WL_DATA_OFFER_ACTION_SINCE_VERSION) || (drag_->source && !copes(drag_->source, WL_DATA_SOURCE_ACTION_SINCE_VERSION));
        const uint32_t both = old ? kCopy : (src ? src->actions : kCopy) & o->actions;
        action = both & o->preferred ? both & o->preferred : both & kCopy ? kCopy : both & kMove;
        if (!old && action != drag_->action) wl_data_offer_send_action(drag_->offer, action);
    }
    drag_->action = action;
    if (src && src->action != action && copes(drag_->source, WL_DATA_SOURCE_ACTION_SINCE_VERSION)) wl_data_source_send_action(drag_->source, action);
    if (src) src->action = action;
    if (!drag_->client) return;                               // (the desktop shows its own drags)
    const bool takes = drag_->offer ? drag_->accepted && action : drag_->device != nullptr;
    if (const uint32_t shape = !takes ? 14u : action == kMove ? 13u : 12u; shape != drag_->cursor) setCursorShape(drag_->cursor = shape);
}

void WaylandBridge::dragEnds(bool drop) noexcept {
    if (!drag_) return;
    const bool takes = drag_->device && (drag_->offer ? drag_->accepted && drag_->action : drag_->client != nullptr);
    wl_resource* source = drag_->source;
    if (drop && takes) {
        if (drag_->offer) {
            auto* o = static_cast<DataOfferState*>(wl_resource_get_user_data(drag_->offer));
            o->dropped = true;
            if (!drag_->client) o->data = desktop_dropped_;
            for (const auto& [mime, fd] : std::exchange(drag_->asked, {})) pourText(o->data, fd);
        }
        wl_data_device_send_drop(drag_->device);
        if (source && copes(source, WL_DATA_SOURCE_DND_DROP_PERFORMED_SINCE_VERSION)) wl_data_source_send_dnd_drop_performed(source);
    } else if (source) {
        wl_data_source_send_cancelled(source);
    }
    dragOnto(nullptr);
    leaving_.reset();
    if (drag_->out == Drag::Out::Handed) buttons_down_ = 0;   // (the desktop had the release)
    const bool ours = drag_->client != nullptr;
    wl_resource* over = drag_->over;
    drag_.reset();
    if (ours) setCursorShape(1);
    setPointerSurface(over);
}

void WaylandBridge::dragForget(wl_resource* gone) noexcept {
    if (!drag_ || !gone) return;
    if (drag_->offer == gone) drag_->offer = nullptr, drag_->accepted = false;
    if (drag_->device == gone) drag_->device = nullptr, drag_->onto = nullptr;
    if (drag_->onto == gone) drag_->onto = nullptr, drag_->device = nullptr;
    if (drag_->over == gone) drag_->over = nullptr;
    if (drag_->source == gone) {
        drag_->source = nullptr;                              // (its program went, or thought better of it)
        dragEnds(false);
    }
}

// Something dragged from one of the desktop's own apps. Entering again is moving; which window
// it's on comes with it (PointerSurface). What it is, is only said when it's dropped.
void WaylandBridge::desktopDrag(const shared::XBusMessage& msg) noexcept {
    const auto op = static_cast<shared::DnDOpcode>(msg.opcode_);
    if (op == shared::DnDOpcode::Part) {
        shared::DnDPart part{};
        std::memcpy(&part, msg.payload_, sizeof(part));
        shared::joinPart(drop_parts_, part);
        return;
    }
    shared::DnDEvent e{};
    std::memcpy(&e, msg.payload_, sizeof(e));
    e.mime_type_[sizeof(e.mime_type_) - 1] = e.data_[sizeof(e.data_) - 1] = '\0';
    if (drag_ && drag_->client) {                             // (a program's own)
        if (drag_->out != Drag::Out::Handed) return;
        switch (op) {
        case shared::DnDOpcode::DragEnter: {                  // back over one of the windows here
            const auto* st = drag_->over ? static_cast<const SurfaceState*>(wl_resource_get_user_data(drag_->over)) : nullptr;
            cursor_x_ = e.x_ + static_cast<float>(st ? st->geom_x : 0);
            cursor_y_ = e.y_ + static_cast<float>(st ? st->geom_y : 0);
            if (st) dragMoved();
            break;
        }
        case shared::DnDOpcode::DragLeave:
            drag_->over = nullptr;
            dragOnto(nullptr);
            break;
        case shared::DnDOpcode::Drop: dragEnds(true); break;
        // Dropped on another app, or nowhere. Which isn't known, so it's told of the second:
        // told of the first, one that moves its text would take it away.
        case shared::DnDOpcode::DragEnd: dragEnds(false); break;
        default: break;
        }
        wl_display_flush_clients(display_.get());
        return;
    }
    if (drag_ && drag_->rests) {                              // (dropped already; another begins)
        if (op != shared::DnDOpcode::DragEnter) return;
        dragEnds(true);
    }
    if (op == shared::DnDOpcode::DragEnter) {
        if (!drag_) {
            setPointerSurface(nullptr);
            drag_.emplace();
            const std::string mime = e.mime_type_;
            drag_->mimes = mime == "text/plain" ? std::vector<std::string>{"text/plain;charset=utf-8", "text/plain", "UTF8_STRING"} : std::vector<std::string>{mime};
        }
    } else if (!drag_) {
        return;
    }
    if (op != shared::DnDOpcode::DragLeave) {
        const auto* st = drag_->over ? static_cast<const SurfaceState*>(wl_resource_get_user_data(drag_->over)) : nullptr;
        cursor_x_ = e.x_ + static_cast<float>(st ? st->geom_x : 0);
        cursor_y_ = e.y_ + static_cast<float>(st ? st->geom_y : 0);
        if (drag_->over) dragMoved();
    }
    if (op == shared::DnDOpcode::DragLeave) {
        drag_->over = nullptr;
        dragEnds(false);
    } else if (op == shared::DnDOpcode::Drop) {
        desktop_dropped_ = e.data_;
        if (desktop_dropped_.empty()) desktop_dropped_ = std::exchange(drop_parts_, {});
        if (drag_->mimes.front() == "text/uri-list") {        // (paths here, addresses there)
            std::string list;
            for (std::size_t at = 0; at < desktop_dropped_.size();) {
                const std::size_t end = std::min(desktop_dropped_.find('\n', at), desktop_dropped_.size());
                if (const std::string_view path(desktop_dropped_.data() + at, end - at); path.starts_with('/')) {
                    list += "file://";
                    for (const char c : path) {
                        if (std::isalnum(static_cast<unsigned char>(c)) || std::strchr("/-._~", c)) list += c;
                        else { char hex[4]; std::snprintf(hex, sizeof(hex), "%%%02X", static_cast<unsigned char>(c)); list += hex; }
                    }
                    list += "\r\n";
                }
                at = end + 1;
            }
            desktop_dropped_ = std::move(list);
        }
        if (drag_->device && drag_->accepted && drag_->action && !drag_->asked.empty()) dropSoon();
        else dragEnds(true);
    }
    wl_display_flush_clients(display_.get());
}

// A program that asked what it is when the drag came over it is told only now. Chromium, given
// that and the drop at once, was done with the drop before it had read the answer, and the page
// heard of nothing. So the drag rests there a quarter of a second, for it to read it and to ask
// its page, which it does as the pointer moves.
void WaylandBridge::dropSoon() noexcept {
    constexpr int kRests = 5, kRestMs = 50;
    if (!drop_timer_)
        drop_timer_ = wl_event_loop_add_timer(event_loop_, [](void* data) {
            auto* self = static_cast<WaylandBridge*>(data);
            auto& d = self->drag_;
            if (!d || !d->rests) return 0;
            if (--d->rests == 0) {
                self->dragEnds(true);
            } else {
                timespec ts{};
                clock_gettime(CLOCK_MONOTONIC, &ts);
                if (d->device) wl_data_device_send_motion(d->device, static_cast<uint32_t>(ts.tv_sec * 1000 + ts.tv_nsec / 1000000),
                                                          wl_fixed_from_double(d->x), wl_fixed_from_double(d->y));
                wl_event_source_timer_update(self->drop_timer_, kRestMs);
            }
            wl_display_flush_clients(self->display_.get());
            return 0;
        }, this);
    if (!drop_timer_) return dragEnds(true);
    drag_->rests = kRests;
    drag_->x = cursor_x_;
    drag_->y = cursor_y_;
    auto* o = static_cast<DataOfferState*>(wl_resource_get_user_data(drag_->offer));
    o->dropped = true;                                        // (asked again, it's answered at once)
    o->data = desktop_dropped_;
    for (const auto& [mime, fd] : std::exchange(drag_->asked, {})) pourText(o->data, fd);
    wl_event_source_timer_update(drop_timer_, kRestMs);
}

// ── Out of its program's window ──────────────────────────────────────────────

struct WaylandBridge::Leaving {
    WaylandBridge*   bridge;
    int              fd;
    bool             address;
    std::string      data;
    wl_event_source* source = nullptr;
    ~Leaving() {
        if (source) wl_event_source_remove(source);
        ::close(fd);
    }
};

// The desktop's apps can have what is dragged as text: the text, or a link's address. Never as
// files, whatever it's called: a page says what its drags are, and could name any file here.
void WaylandBridge::dragLeaves() noexcept {
    drag_->out = Drag::Out::Asked;                            // (once: it's the same the next time)
    const auto* src = static_cast<const DataSourceState*>(wl_resource_get_user_data(drag_->source));
    if (!src || !ipc_connected_) return;
    const char* mime = nullptr;
    for (const char* want : {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "text/uri-list"})
        if (!mime && std::ranges::find(src->mime_types, want) != src->mime_types.end()) mime = want;
    if (!mime) return;
    int p[2];
    if (::pipe2(p, O_CLOEXEC) != 0) return;
    (void)::fcntl(p[0], F_SETFL, O_NONBLOCK);
    wl_data_source_send_send(drag_->source, mime, p[1]);
    ::close(p[1]);
    leaving_ = std::shared_ptr<Leaving>(new Leaving{this, p[0], std::strcmp(mime, "text/uri-list") == 0, {}});
    leaving_->source = wl_event_loop_add_fd(event_loop_, p[0], WL_EVENT_READABLE | WL_EVENT_HANGUP, [](int from, uint32_t, void* data) {
        auto* l = static_cast<Leaving*>(data);
        WaylandBridge* self = l->bridge;
        char block[shared::kMostDragged + 1];
        for (;;) {
            const ssize_t n = ::read(from, block, sizeof(block));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && errno == EAGAIN) return 0;
            if (n > 0) {
                l->data.append(block, static_cast<size_t>(n));
                if (l->data.size() <= shared::kMostDragged) continue;
                l->data.clear();                              // (too long; cut short, it'd be something else)
            }
            std::string text = std::exchange(l->data, {});
            if (l->address) {
                text.resize(std::min(text.find_first_of("\r\n"), text.size()));
                if (!text.starts_with("https://") && !text.starts_with("http://")) text.clear();
            }
            self->leaving_.reset();
            if (n >= 0) self->dragHand(std::move(text));
            return 0;
        }
    }, leaving_.get());
    if (!leaving_->source) leaving_.reset();
    wl_display_flush_clients(display_.get());
}

void WaylandBridge::dragHand(std::string text) noexcept {
    if (!drag_ || !drag_->source || !buttons_down_ || text.empty() || text.find('\0') != std::string::npos) return;
    shared::XBusMessage m{};
    m.magic_ = shared::XBUS_MAGIC;
    std::strncpy(m.service_name_, "com.freebsdx.DnD", sizeof(m.service_name_) - 1);
    const auto send = [&](shared::DnDOpcode op, const auto& what) {
        static_assert(sizeof(what) <= sizeof(m.payload_));
        m.opcode_ = static_cast<uint32_t>(op);
        std::memcpy(m.payload_, &what, sizeof(what));
        (void)xserver_client_->sendMessage({reinterpret_cast<const uint8_t*>(&m), sizeof(m)});
    };
    shared::eachPart(text, [&](const shared::DnDPart& p) { send(shared::DnDOpcode::Part, p); });
    // (Of no window: come back to its own, it's told of there too.)
    shared::DnDStartRequest r{};
    std::strncpy(r.mime_type_, "text/plain", sizeof(r.mime_type_) - 1);
    send(shared::DnDOpcode::StartDrag, r);
    dragOnto(nullptr);
    drag_->over = nullptr;
    drag_->out = Drag::Out::Handed;
}

void WaylandBridge::dataDeviceSetSelection(wl_client* /*client*/, wl_resource* dev_res,
                                            wl_resource* source_res,
                                            uint32_t /*serial*/) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(dev_res));

    // Cancel the previous selection source
    if (self->current_selection_source_ &&
        self->current_selection_source_ != source_res)
        wl_data_source_send_cancelled(self->current_selection_source_);

    self->current_selection_source_ = source_res;
    if (source_res) self->copyToDesktop();

    // Notify every data device of the new selection
    self->offerAgain();
}

void WaylandBridge::dataDeviceRelease(wl_client* /*client*/,
                                       wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

// --- wl_data_offer ---

void WaylandBridge::dataOfferAccept(wl_client* /*client*/, wl_resource* offer,
                                     uint32_t /*serial*/, const char* mime_type) noexcept {
    auto* o = static_cast<DataOfferState*>(wl_resource_get_user_data(offer));
    if (!o->bridge->drag_ || o->bridge->drag_->offer != offer) return;
    o->bridge->drag_->accepted = mime_type != nullptr;
    if (o->source_resource) wl_data_source_send_target(o->source_resource, mime_type);
    o->bridge->dragAgreed();
}

void WaylandBridge::dataOfferReceive(wl_client* /*client*/, wl_resource* offer_res,
                                      const char* mime_type, int32_t fd) noexcept {
    auto* state = static_cast<DataOfferState*>(wl_resource_get_user_data(offer_res));
    if (state && state->source_resource) {
        // Ask the source client to write the requested MIME type to fd.
        // libwayland sends fd via SCM_RIGHTS on the source client's socket.
        wl_data_source_send_send(state->source_resource, mime_type, fd);
    } else if (state && state->drag && state->bridge) {
        auto& d = state->bridge->drag_;
        if (state->dropped) return pourText(state->data, fd);
        if (d && d->offer == offer_res && d->asked.size() < 32) { d->asked.emplace_back(mime_type, fd); return; }   // (once it's dropped)
    } else if (state && state->bridge && !state->gone) {
        return state->bridge->pasteFromDesktop(mime_type, fd);
    }
    ::close(fd); // bridge's copy; kernel duplicated it for the source client above
}

void WaylandBridge::dataOfferDestroy(wl_client* /*client*/,
                                      wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::dataOfferFinish(wl_client* /*client*/,
                                     wl_resource* resource) noexcept {
    auto* o = static_cast<DataOfferState*>(wl_resource_get_user_data(resource));
    if (!o->drag || !o->dropped || !o->source_resource) return;
    wl_resource* source = std::exchange(o->source_resource, nullptr);
    if (copes(source, WL_DATA_SOURCE_DND_FINISHED_SINCE_VERSION)) wl_data_source_send_dnd_finished(source);
}

void WaylandBridge::dataOfferSetActions(wl_client* /*client*/, wl_resource* offer,
                                         uint32_t dnd_actions, uint32_t preferred_action) noexcept {
    auto* o = static_cast<DataOfferState*>(wl_resource_get_user_data(offer));
    o->actions   = dnd_actions;
    o->preferred = preferred_action;
    if (o->bridge->drag_ && o->bridge->drag_->offer == offer) o->bridge->dragAgreed();
}

// --- sendSelectionTo helper ---

void WaylandBridge::sendSelectionTo(wl_resource* device_res) noexcept {
    if (!current_selection_source_ && desktop_has_ == Copied::Nothing) {
        wl_data_device_send_selection(device_res, nullptr);
        return;
    }

    auto* src_state = current_selection_source_ ? static_cast<DataSourceState*>(wl_resource_get_user_data(current_selection_source_)) : nullptr;
    if (current_selection_source_ && !src_state) return;
    static const std::vector<std::string> kText{"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT"}, kPicture{"image/png"};
    const auto& mimes = src_state ? src_state->mime_types : desktop_has_ == Copied::Picture ? kPicture : kText;

    if (wl_resource* offer = makeOffer(device_res, current_selection_source_, mimes, false)) wl_data_device_send_selection(device_res, offer);
}

wl_resource* WaylandBridge::makeOffer(wl_resource* device, wl_resource* source, const std::vector<std::string>& mimes, bool drag) noexcept {
    wl_resource* offer = wl_resource_create(wl_resource_get_client(device), &wl_data_offer_interface, wl_resource_get_version(device), 0);
    if (!offer) return nullptr;
    auto* offer_state = new DataOfferState{.bridge = this, .source_resource = source, .drag = drag};
    data_offer_resources_.push_back(offer);
    wl_resource_set_implementation(offer, &data_offer_implementation, offer_state,
        [](wl_resource* r) {
            auto* of = static_cast<DataOfferState*>(wl_resource_get_user_data(r));
            if (of->bridge) {
                of->bridge->dragForget(r);
                std::erase(of->bridge->data_offer_resources_, r);
                // Dropped, and let go of unfinished: the program that began it still waits.
                if (of->drag && of->dropped && of->source_resource && copes(of->source_resource, WL_DATA_SOURCE_DND_FINISHED_SINCE_VERSION))
                    wl_data_source_send_cancelled(of->source_resource);
            }
            delete of;
        });

    // (Before what it's for, so the client knows the object.)
    wl_data_device_send_data_offer(device, offer);

    for (const auto& mime : mimes)
        wl_data_offer_send_offer(offer, mime.c_str());
    return offer;
}

} // namespace fbx::xwayland
