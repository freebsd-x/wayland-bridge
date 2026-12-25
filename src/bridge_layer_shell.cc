// Panels and overlays: zwlr_layer_shell_v1.

#include "bridge_common.h"

namespace fbx::xwayland {

static const struct zwlr_layer_shell_v1_interface layer_shell_implementation = {
    .get_layer_surface = WaylandBridge::layerShellGetLayerSurface,
    .destroy           = WaylandBridge::layerShellDestroy
};

static const struct zwlr_layer_surface_v1_interface layer_surface_implementation = {
    .set_size                   = WaylandBridge::layerSurfaceSetSize,
    .set_anchor                 = WaylandBridge::layerSurfaceSetAnchor,
    .set_exclusive_zone         = WaylandBridge::layerSurfaceSetExclusiveZone,
    .set_margin                 = WaylandBridge::layerSurfaceSetMargin,
    .set_keyboard_interactivity = WaylandBridge::layerSurfaceSetKeyboardInteractivity,
    .get_popup                  = WaylandBridge::layerSurfaceGetPopup,
    .ack_configure              = WaylandBridge::layerSurfaceAckConfigure,
    .destroy                    = WaylandBridge::layerSurfaceDestroy
};

// ============================================================
// zwlr_layer_shell_v1
// ============================================================

void WaylandBridge::bindLayerShell(wl_client* client, void* data,
                                    uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(client, &zwlr_layer_shell_v1_interface, version, id);
    if (!res) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(res, &layer_shell_implementation, data, nullptr);
}

void WaylandBridge::layerShellGetLayerSurface(wl_client* client, wl_resource* shell_res,
    uint32_t id, wl_resource* surface_res, wl_resource* /*output*/,
    uint32_t layer, const char* /*ns*/) noexcept {
    auto* br = static_cast<WaylandBridge*>(wl_resource_get_user_data(shell_res));
    auto* ss = static_cast<SurfaceState*>(wl_resource_get_user_data(surface_res));

    wl_resource* layer_res = wl_resource_create(client, &zwlr_layer_surface_v1_interface,
                                                 wl_resource_get_version(shell_res), id);
    if (!layer_res) { wl_client_post_no_memory(client); return; }

    auto* lss = new LayerSurfaceState{};
    lss->bridge        = br;
    lss->surface_state = ss;
    lss->layer         = layer;

    wl_resource_set_implementation(layer_res, &layer_surface_implementation, lss,
        [](wl_resource* r) {
            delete static_cast<LayerSurfaceState*>(wl_resource_get_user_data(r));
        });

    ss->layer_surface = layer_res;
}

void WaylandBridge::layerShellDestroy(wl_client* /*client*/, wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

// ============================================================
// zwlr_layer_surface_v1
// ============================================================

void WaylandBridge::layerSurfaceSetSize(wl_client* /*client*/, wl_resource* resource,
                                         uint32_t width, uint32_t height) noexcept {
    auto* lss = static_cast<LayerSurfaceState*>(wl_resource_get_user_data(resource));
    lss->pending_w = width;
    lss->pending_h = height;
}

void WaylandBridge::layerSurfaceSetAnchor(wl_client* /*client*/, wl_resource* resource,
                                           uint32_t anchor) noexcept {
    auto* lss = static_cast<LayerSurfaceState*>(wl_resource_get_user_data(resource));
    lss->anchor = anchor;
}

void WaylandBridge::layerSurfaceSetExclusiveZone(wl_client* /*client*/, wl_resource* resource,
                                                   int32_t zone) noexcept {
    auto* lss = static_cast<LayerSurfaceState*>(wl_resource_get_user_data(resource));
    lss->exclusive_zone = zone;
}

void WaylandBridge::layerSurfaceSetMargin(wl_client* /*client*/, wl_resource* resource,
                                           int32_t top, int32_t right,
                                           int32_t bottom, int32_t left) noexcept {
    auto* lss = static_cast<LayerSurfaceState*>(wl_resource_get_user_data(resource));
    lss->margin_top    = top;
    lss->margin_right  = right;
    lss->margin_bottom = bottom;
    lss->margin_left   = left;
}

void WaylandBridge::layerSurfaceSetKeyboardInteractivity(wl_client* /*client*/,
    wl_resource* /*resource*/, uint32_t /*interactivity*/) noexcept {
    // Keyboard focus for layer surfaces is handled by the normal focus mechanism.
}

void WaylandBridge::layerSurfaceGetPopup(wl_client* /*client*/,
    wl_resource* /*resource*/, wl_resource* /*popup*/) noexcept {
    // Popups parented to layer surfaces — not yet implemented.
}

void WaylandBridge::layerSurfaceAckConfigure(wl_client* /*client*/, wl_resource* resource,
                                              uint32_t /*serial*/) noexcept {
    auto* lss = static_cast<LayerSurfaceState*>(wl_resource_get_user_data(resource));
    lss->acked = true;
}

void WaylandBridge::layerSurfaceDestroy(wl_client* /*client*/, wl_resource* resource) noexcept {
    auto* lss = static_cast<LayerSurfaceState*>(wl_resource_get_user_data(resource));
    if (lss && lss->surface_state)
        lss->surface_state->layer_surface = nullptr;
    wl_resource_destroy(resource);
}

} // namespace fbx::xwayland
