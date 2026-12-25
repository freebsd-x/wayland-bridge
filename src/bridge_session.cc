// Idle and sandboxing: zwp_idle_inhibit_manager_v1, ext_idle_notifier_v1 and
// wp_security_context_manager_v1.

#include "bridge_common.h"

namespace fbx::xwayland {

static const struct zwp_idle_inhibit_manager_v1_interface idle_inhibit_manager_implementation = {
    .destroy           = WaylandBridge::idleInhibitManagerDestroy,
    .create_inhibitor  = WaylandBridge::idleInhibitManagerCreateInhibitor
};

static const struct wp_security_context_manager_v1_interface security_context_manager_implementation = {
    .destroy         = WaylandBridge::securityContextManagerDestroy,
    .create_listener = WaylandBridge::securityContextManagerCreateListener,
};

static const struct wp_security_context_v1_interface security_context_implementation = {
    .destroy            = WaylandBridge::securityContextDestroy,
    .set_sandbox_engine = WaylandBridge::securityContextSetSandboxEngine,
    .set_app_id         = WaylandBridge::securityContextSetAppId,
    .set_instance_id    = WaylandBridge::securityContextSetInstanceId,
    .commit             = WaylandBridge::securityContextCommit,
};

// ============================================================
// zwp_idle_inhibit_manager_v1 + zwp_idle_inhibitor_v1
// ============================================================

void WaylandBridge::bindIdleInhibitManager(wl_client* client, void* data,
                                            uint32_t version, uint32_t id) noexcept {
    wl_resource* res = wl_resource_create(
        client, &zwp_idle_inhibit_manager_v1_interface, version, id);
    wl_resource_set_implementation(res, &idle_inhibit_manager_implementation, data, nullptr);
}

void WaylandBridge::idleInhibitManagerDestroy(wl_client* /*client*/,
                                               wl_resource* resource) noexcept {
    wl_resource_destroy(resource);
}

void WaylandBridge::idleInhibitManagerCreateInhibitor(wl_client* client,
                                                       wl_resource* mgr,
                                                       uint32_t id,
                                                       wl_resource* /*surface*/) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(mgr));

    wl_resource* inhibitor = wl_resource_create(
        client, &zwp_idle_inhibitor_v1_interface, 1, id);
    static const struct zwp_idle_inhibitor_v1_interface idle_inhibitor_implementation = {
        .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
    };
    wl_resource_set_implementation(inhibitor, &idle_inhibitor_implementation, self,
        [](wl_resource* res) {
            // Inhibitor destroyed: decrement count, re-enable idle if now zero
            auto* br = static_cast<WaylandBridge*>(wl_resource_get_user_data(res));
            if (br && br->idle_inhibitor_count_ > 0) {
                --br->idle_inhibitor_count_;
                if (br->idle_inhibitor_count_ == 0) {
                    std::cout << "[xwayland-bridge] Idle inhibition lifted.\n";
                    br->holdIdle(false);
                }
            }
        });

    ++self->idle_inhibitor_count_;
    if (self->idle_inhibitor_count_ == 1) {
        std::cout << "[xwayland-bridge] Idle inhibited by client.\n";
        self->holdIdle(true);
    }
}

// Passed on to the compositor, for all the bridge's clients together (Chromium playing
// a video): it was only counted here, and the screen locked over the film.
void WaylandBridge::holdIdle(bool hold) noexcept {
    if (!xserver_client_) return;
    shared::XBusMessage m{};
    m.magic_ = shared::XBUS_MAGIC;
    std::strncpy(m.service_name_, "com.freebsdx.Idle", sizeof(m.service_name_) - 1);
    m.opcode_ = static_cast<uint32_t>(hold ? shared::IdleOpcode::Hold : shared::IdleOpcode::Release);
    (void)xserver_client_->sendMessage({reinterpret_cast<const uint8_t*>(&m), sizeof(m)});
}

void WaylandBridge::idleInhibitorDestroy(wl_client* /*client*/,
                                          wl_resource* resource) noexcept {
    wl_resource_destroy(resource); // destructor lambda handles the count
}

// ============================================================
// wp_security_context_manager_v1
// ============================================================

void WaylandBridge::bindSecurityContextManager(wl_client* client, void* data,
                                                uint32_t version, uint32_t id) noexcept {
    auto* self = static_cast<WaylandBridge*>(data);
    // Prevent nesting: deny if this client already has a security context.
    if (self->client_security_contexts_.count(client)) {
        wl_client_post_implementation_error(client,
            "wp_security_context_manager_v1: nested security contexts are forbidden");
        return;
    }
    wl_resource* res = wl_resource_create(
        client, &wp_security_context_manager_v1_interface, (int)version, id);
    if (!res) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(res, &security_context_manager_implementation, self, nullptr);
}

void WaylandBridge::securityContextManagerDestroy(wl_client*, wl_resource* res) noexcept {
    wl_resource_destroy(res);
}

// Event-loop callback: accept a new Wayland client from the security-context listen socket.
static int securityContextAcceptClient(int listen_fd, uint32_t mask, void* data) noexcept {
    if (!(mask & WL_EVENT_READABLE)) return 0;
    auto* ctx = static_cast<SecurityContextState*>(data);
    if (!ctx->bridge) return 0;

    int client_fd = accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (client_fd < 0) return 0;

    wl_client* new_client = wl_client_create(ctx->bridge->rawDisplay(), client_fd);
    if (!new_client) { ::close(client_fd); return 0; }

    ctx->bridge->onSecurityContextClientConnect(
        new_client, ctx->app_id, ctx->sandbox_engine, ctx->instance_id);
    return 0;
}

// Event-loop callback: close_fd hung up — stop accepting new connections.
static int securityContextCloseFd(int /*fd*/, uint32_t mask, void* data) noexcept {
    if (!(mask & WL_EVENT_HANGUP)) return 0;
    auto* ctx = static_cast<SecurityContextState*>(data);
    if (ctx->listen_source) {
        wl_event_source_remove(ctx->listen_source);
        ctx->listen_source = nullptr;
    }
    if (ctx->listen_fd >= 0) {
        ::close(ctx->listen_fd);
        ctx->listen_fd = -1;
    }
    return 0;
}

void WaylandBridge::securityContextManagerCreateListener(wl_client* client,
                                                          wl_resource* manager_res,
                                                          uint32_t id,
                                                          int listen_fd,
                                                          int close_fd) noexcept {
    auto* self = static_cast<WaylandBridge*>(wl_resource_get_user_data(manager_res));

    wl_resource* ctx_res = wl_resource_create(
        client, &wp_security_context_v1_interface, 1, id);
    if (!ctx_res) {
        wl_client_post_no_memory(client);
        ::close(listen_fd);
        ::close(close_fd);
        return;
    }

    auto* ctx = new SecurityContextState{};
    ctx->bridge    = self;
    ctx->listen_fd = listen_fd;
    ctx->close_fd  = close_fd;

    wl_resource_set_implementation(ctx_res, &security_context_implementation, ctx,
        [](wl_resource* res) {
            auto* c = static_cast<SecurityContextState*>(wl_resource_get_user_data(res));
            if (c->listen_source) { wl_event_source_remove(c->listen_source); }
            if (c->close_source)  { wl_event_source_remove(c->close_source);  }
            if (c->listen_fd >= 0) ::close(c->listen_fd);
            if (c->close_fd  >= 0) ::close(c->close_fd);
            delete c;
        });
}

void WaylandBridge::securityContextDestroy(wl_client*, wl_resource* res) noexcept {
    wl_resource_destroy(res);
}

void WaylandBridge::securityContextSetSandboxEngine(wl_client*, wl_resource* res,
                                                      const char* name) noexcept {
    auto* ctx = static_cast<SecurityContextState*>(wl_resource_get_user_data(res));
    if (ctx->committed) {
        wl_resource_post_error(res, WP_SECURITY_CONTEXT_V1_ERROR_ALREADY_USED,
                               "security context already committed");
        return;
    }
    if (!ctx->sandbox_engine.empty()) {
        wl_resource_post_error(res, WP_SECURITY_CONTEXT_V1_ERROR_ALREADY_SET,
                               "sandbox_engine already set");
        return;
    }
    ctx->sandbox_engine = name ? name : "";
}

void WaylandBridge::securityContextSetAppId(wl_client*, wl_resource* res,
                                             const char* app_id) noexcept {
    auto* ctx = static_cast<SecurityContextState*>(wl_resource_get_user_data(res));
    if (ctx->committed) {
        wl_resource_post_error(res, WP_SECURITY_CONTEXT_V1_ERROR_ALREADY_USED,
                               "security context already committed");
        return;
    }
    if (!ctx->app_id.empty()) {
        wl_resource_post_error(res, WP_SECURITY_CONTEXT_V1_ERROR_ALREADY_SET,
                               "app_id already set");
        return;
    }
    ctx->app_id = app_id ? app_id : "";
}

void WaylandBridge::securityContextSetInstanceId(wl_client*, wl_resource* res,
                                                   const char* instance_id) noexcept {
    auto* ctx = static_cast<SecurityContextState*>(wl_resource_get_user_data(res));
    if (ctx->committed) {
        wl_resource_post_error(res, WP_SECURITY_CONTEXT_V1_ERROR_ALREADY_USED,
                               "security context already committed");
        return;
    }
    if (!ctx->instance_id.empty()) {
        wl_resource_post_error(res, WP_SECURITY_CONTEXT_V1_ERROR_ALREADY_SET,
                               "instance_id already set");
        return;
    }
    ctx->instance_id = instance_id ? instance_id : "";
}

void WaylandBridge::securityContextCommit(wl_client*, wl_resource* res) noexcept {
    auto* ctx = static_cast<SecurityContextState*>(wl_resource_get_user_data(res));
    if (ctx->committed) {
        wl_resource_post_error(res, WP_SECURITY_CONTEXT_V1_ERROR_ALREADY_USED,
                               "security context already committed");
        return;
    }
    ctx->committed = true;

    // Start listening for new Wayland clients on listen_fd.
    wl_event_loop* loop = wl_display_get_event_loop(ctx->bridge->display_.get());
    ctx->listen_source = wl_event_loop_add_fd(loop, ctx->listen_fd,
                                               WL_EVENT_READABLE,
                                               securityContextAcceptClient, ctx);
    // Monitor close_fd for POLLHUP to know when to stop accepting.
    ctx->close_source = wl_event_loop_add_fd(loop, ctx->close_fd,
                                              WL_EVENT_HANGUP,
                                              securityContextCloseFd, ctx);

    std::cout << "[xwayland-bridge] SecurityContext committed: app_id=" << ctx->app_id
              << " engine=" << ctx->sandbox_engine << "\n";
}

void WaylandBridge::onSecurityContextClientConnect(
        wl_client* client,
        const std::string& app_id,
        const std::string& sandbox_engine,
        const std::string& instance_id) noexcept {
    client_security_contexts_[client] = {app_id, sandbox_engine, instance_id};

    // Register a destroy listener so we clean up the map when the client disconnects.
    auto* dl = new ClientSecCtxDestroyListener{};
    dl->bridge  = this;
    dl->client  = client;
    dl->listener.notify = [](wl_listener* l, void*) noexcept {
        auto* dl2 = reinterpret_cast<ClientSecCtxDestroyListener*>(
            reinterpret_cast<char*>(l) - offsetof(ClientSecCtxDestroyListener, listener));
        dl2->bridge->client_security_contexts_.erase(dl2->client);
        delete dl2;
    };
    wl_client_add_destroy_late_listener(client, &dl->listener);
}

// ============================================================
// ext-idle-notify-v1 implementation
// ============================================================

static const struct ext_idle_notifier_v1_interface ext_idle_notifier_implementation = {
    .destroy              = WaylandBridge::extIdleNotifierDestroy,
    .get_idle_notification = WaylandBridge::extIdleNotifierGetNotification,
};

static const struct ext_idle_notification_v1_interface ext_idle_notification_implementation = {
    .destroy = WaylandBridge::extIdleNotificationDestroy,
};

void WaylandBridge::bindExtIdleNotifier(wl_client* client, void* data,
                                         uint32_t version, uint32_t id) {
    auto* self = static_cast<WaylandBridge*>(data);
    wl_resource* res = wl_resource_create(client,
        &ext_idle_notifier_v1_interface, static_cast<int>(version), id);
    if (!res) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(res, &ext_idle_notifier_implementation, self, nullptr);
}

void WaylandBridge::extIdleNotifierGetNotification(wl_client* client,
                                                     wl_resource* notifier_res,
                                                     uint32_t new_id,
                                                     uint32_t timeout_msec,
                                                     wl_resource* /*seat*/) {
    auto* self = static_cast<WaylandBridge*>(
        wl_resource_get_user_data(notifier_res));
    wl_resource* notif_res = wl_resource_create(client,
        &ext_idle_notification_v1_interface, 1, new_id);
    if (!notif_res) { wl_client_post_no_memory(client); return; }

    // Store pointer back to the bridge and a reference into the vector.
    // We set user_data to the bridge so we can find the notification on destroy.
    wl_resource_set_implementation(notif_res, &ext_idle_notification_implementation,
                                   self, nullptr);

    // Set destructor to remove notification from vector when resource is destroyed
    wl_resource_set_destructor(notif_res, [](wl_resource* r) {
        auto* bridge = static_cast<WaylandBridge*>(wl_resource_get_user_data(r));
        if (!bridge) return;
        auto& nots = bridge->idle_notifications_;
        nots.erase(std::remove_if(nots.begin(), nots.end(),
            [r](const IdleNotification& n) { return n.resource == r; }),
            nots.end());
    });

    self->idle_notifications_.push_back({notif_res, timeout_msec, false});
}

void WaylandBridge::extIdleNotifierDestroy(wl_client*, wl_resource* res) {
    wl_resource_destroy(res);
}

void WaylandBridge::extIdleNotificationDestroy(wl_client*, wl_resource* res) {
    wl_resource_destroy(res);
}

void WaylandBridge::notifyActivity() noexcept {
    // Get current time in ms
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint32_t now_ms = static_cast<uint32_t>(
        (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
    last_activity_ms_ = now_ms;

    for (auto& n : idle_notifications_) {
        if (n.idled) {
            ext_idle_notification_v1_send_resumed(n.resource);
            n.idled = false;
        }
    }
}

void WaylandBridge::pollIdleNotifications(uint32_t now_ms) noexcept {
    if (idle_notifications_.empty()) return;
    uint32_t elapsed = now_ms - last_activity_ms_;
    for (auto& n : idle_notifications_) {
        if (!n.idled && elapsed >= n.timeout_msec) {
            ext_idle_notification_v1_send_idled(n.resource);
            n.idled = true;
        }
    }
}

} // namespace fbx::xwayland
