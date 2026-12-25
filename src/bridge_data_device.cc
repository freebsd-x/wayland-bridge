// Copy and paste, and dragging, between Wayland apps: wl_data_device_manager. (clipboard.cc joins
// it to the desktop's own clipboard.)

#include "bridge_common.h"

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

void WaylandBridge::dataSourceSetActions(wl_client* /*client*/, wl_resource* /*res*/,
                                          uint32_t /*dnd_actions*/) noexcept {
    // DnD actions — not needed for clipboard-only implementation
}

// --- wl_data_device ---

void WaylandBridge::dataDeviceStartDrag(wl_client* /*client*/, wl_resource* /*dev*/,
                                         wl_resource* /*source*/, wl_resource* /*origin*/,
                                         wl_resource* /*icon*/, uint32_t /*serial*/) noexcept {
    // DnD not yet implemented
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

void WaylandBridge::dataOfferAccept(wl_client* /*client*/, wl_resource* /*offer*/,
                                     uint32_t /*serial*/, const char* /*mime_type*/) noexcept {
    // DnD accept hint — not needed for clipboard
}

void WaylandBridge::dataOfferReceive(wl_client* /*client*/, wl_resource* offer_res,
                                      const char* mime_type, int32_t fd) noexcept {
    auto* state = static_cast<DataOfferState*>(wl_resource_get_user_data(offer_res));
    if (state && state->source_resource) {
        // Ask the source client to write the requested MIME type to fd.
        // libwayland sends fd via SCM_RIGHTS on the source client's socket.
        wl_data_source_send_send(state->source_resource, mime_type, fd);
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
                                     wl_resource* /*resource*/) noexcept {
    // DnD finish — not needed for clipboard
}

void WaylandBridge::dataOfferSetActions(wl_client* /*client*/, wl_resource* /*offer*/,
                                         uint32_t /*dnd_actions*/,
                                         uint32_t /*preferred_action*/) noexcept {
    // DnD action negotiation — not needed for clipboard
}

// --- sendSelectionTo helper ---

void WaylandBridge::sendSelectionTo(wl_resource* device_res) noexcept {
    wl_client* client = wl_resource_get_client(device_res);

    if (!current_selection_source_ && desktop_has_ == Copied::Nothing) {
        wl_data_device_send_selection(device_res, nullptr);
        return;
    }

    auto* src_state = current_selection_source_ ? static_cast<DataSourceState*>(wl_resource_get_user_data(current_selection_source_)) : nullptr;
    if (current_selection_source_ && !src_state) return;
    static const std::vector<std::string> kText{"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT"}, kPicture{"image/png"};
    const auto& mimes = src_state ? src_state->mime_types : desktop_has_ == Copied::Picture ? kPicture : kText;

    uint32_t ver = wl_resource_get_version(device_res);
    wl_resource* offer = wl_resource_create(client, &wl_data_offer_interface, ver, 0);

    if (!offer) return;
    auto* offer_state = new DataOfferState{this, current_selection_source_};
    data_offer_resources_.push_back(offer);
    wl_resource_set_implementation(offer, &data_offer_implementation, offer_state,
        [](wl_resource* r) {
            auto* of = static_cast<DataOfferState*>(wl_resource_get_user_data(r));
            if (of->bridge) std::erase(of->bridge->data_offer_resources_, r);
            delete of;
        });

    // data_offer event must precede selection so the client knows the object
    wl_data_device_send_data_offer(device_res, offer);

    for (const auto& mime : mimes)
        wl_data_offer_send_offer(offer, mime.c_str());

    wl_data_device_send_selection(device_res, offer);
}

} // namespace fbx::xwayland
