// One clipboard for the desktop's own apps and the Wayland ones. What an app copied is
// offered to the Wayland clients, and fetched when one of them pastes it; what one of them
// copied is read from it and given to the desktop. (The desktop takes and gives only for
// the window in front.)

#include "xwayland-bridge/wayland_bridge.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace fbx::xwayland {

namespace {

constexpr size_t kMostText = 8u << 20, kMostPicture = 64u << 20;

shared::XBusMessage message(shared::ClipboardOpcode op, uint32_t id = 0) {
    shared::XBusMessage m{};
    m.magic_ = shared::XBUS_MAGIC;
    m.transaction_id_ = id;
    std::strncpy(m.service_name_, "com.freebsdx.Clipboard", sizeof(m.service_name_) - 1);
    m.opcode_ = static_cast<uint32_t>(op);
    return m;
}

// Whoever reads it may be slow, or go: on a thread of its own. Takes both.
void pour(std::string head, int from, int to) {
    std::thread([head = std::move(head), from, to] {
        sigset_t pipe;
        sigemptyset(&pipe);
        sigaddset(&pipe, SIGPIPE);
        (void)::pthread_sigmask(SIG_BLOCK, &pipe, nullptr);
        const auto put = [to](const char* at, size_t n) {
            while (n > 0) {
                const ssize_t w = ::write(to, at, n);
                if (w < 0 && errno == EINTR) continue;
                if (w < 0 && errno == EAGAIN) { ::usleep(2000); continue; }
                if (w <= 0) return false;
                at += w;
                n -= static_cast<size_t>(w);
            }
            return true;
        };
        if (from < 0) (void)put(head.data(), head.size());
        else {
            char block[65536];
            off_t at = 0;
            for (ssize_t n; (n = ::pread(from, block, sizeof(block), at)) > 0 && put(block, static_cast<size_t>(n)); at += n) {}
            ::close(from);
        }
        ::close(to);
    }).detach();
}

}  // namespace

void pourText(std::string text, int fd) { pour(std::move(text), -1, fd); }

struct WaylandBridge::Copying {
    WaylandBridge*   bridge;
    int              fd;
    bool             picture;
    std::string      data;
    wl_event_source* source = nullptr;
    ~Copying() {
        if (source) wl_event_source_remove(source);
        ::close(fd);
    }
};

void WaylandBridge::offerAgain() noexcept {
    for (wl_resource* dev : data_device_resources_) sendSelectionTo(dev);
    wl_display_flush_clients(display_.get());
}

void WaylandBridge::clipboardMessage(const shared::XBusMessage& msg, int fd) noexcept {
    if (msg.opcode_ == static_cast<uint32_t>(shared::ClipboardOpcode::Changed)) {
        uint32_t picture = 0;
        std::memcpy(&picture, msg.payload_, sizeof(picture));
        desktop_has_ = picture ? Copied::Picture : Copied::Text;
        copying_.reset();
        if (wl_resource* old = std::exchange(current_selection_source_, nullptr)) wl_data_source_send_cancelled(old);
        offerAgain();
        if (fd >= 0) ::close(fd);
        return;
    }
    const auto it = std::find_if(pastes_.begin(), pastes_.end(), [&](const Paste& p) { return p.id == msg.transaction_id_; });
    if (it == pastes_.end()) { if (fd >= 0) ::close(fd); return; }
    const int to = it->fd;
    pastes_.erase(it);
    const char* text = reinterpret_cast<const char*>(msg.payload_);
    const bool is_text = msg.opcode_ == static_cast<uint32_t>(shared::ClipboardOpcode::GetText);
    pour(is_text ? std::string(text, ::strnlen(text, sizeof(msg.payload_))) : std::string{}, fd, to);
}

void WaylandBridge::pasteFromDesktop(const char* mime, int fd) noexcept {
    const bool picture = std::strcmp(mime, "image/png") == 0;
    if (!ipc_connected_ || picture != (desktop_has_ == Copied::Picture)) { ::close(fd); return; }
    // One it never answered (its window isn't in front any more) isn't waited for for ever.
    if (pastes_.size() >= 8) { ::close(pastes_.front().fd); pastes_.erase(pastes_.begin()); }
    pastes_.push_back({next_paste_++, fd});
    const auto m = message(picture ? shared::ClipboardOpcode::GetPicture : shared::ClipboardOpcode::GetText, pastes_.back().id);
    (void)xserver_client_->sendMessage({reinterpret_cast<const uint8_t*>(&m), sizeof(m)});
}

void WaylandBridge::copyToDesktop() noexcept {
    copying_.reset();
    const auto* src = static_cast<DataSourceState*>(wl_resource_get_user_data(current_selection_source_));
    if (!src || !ipc_connected_) return;
    // Text if it has any: a table's cells are also offered as a picture of them.
    const char* mime = nullptr;
    bool picture = false;
    const auto has = [&](const char* want) { return std::find(src->mime_types.begin(), src->mime_types.end(), want) != src->mime_types.end(); };
    for (const char* want : {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"}) if (!mime && has(want)) mime = want;
    if (!mime && has("image/png")) { mime = "image/png"; picture = true; }
    if (!mime) return;
    int p[2];
    if (::pipe2(p, O_CLOEXEC) != 0) return;
    (void)::fcntl(p[0], F_SETFL, O_NONBLOCK);
    wl_data_source_send_send(current_selection_source_, mime, p[1]);
    ::close(p[1]);
    copying_ = std::shared_ptr<Copying>(new Copying{this, p[0], picture, {}});
    copying_->source = wl_event_loop_add_fd(event_loop_, p[0], WL_EVENT_READABLE | WL_EVENT_HANGUP, [](int from, uint32_t, void* data) {
        auto* c = static_cast<Copying*>(data);
        WaylandBridge* self = c->bridge;
        const size_t most = c->picture ? kMostPicture : kMostText;
        char block[65536];
        for (int i = 0; i < 16; ++i) {                  // (the windows aren't kept waiting)
            const ssize_t n = ::read(from, block, sizeof(block));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && errno == EAGAIN) return 0;
            if (n > 0 && c->data.size() + static_cast<size_t>(n) <= most) { c->data.append(block, static_cast<size_t>(n)); continue; }
            if (n == 0 && !c->data.empty()) {
                auto m = message(c->picture ? shared::ClipboardOpcode::SetPicture : shared::ClipboardOpcode::SetText);
                int file = -1;
                if (c->picture || c->data.size() >= sizeof(m.payload_)) {
                    file = ::shm_open(SHM_ANON, O_RDWR | O_CLOEXEC, 0600);
                    if (file < 0 || ::ftruncate(file, static_cast<off_t>(c->data.size())) != 0 ||
                        ::pwrite(file, c->data.data(), c->data.size(), 0) != static_cast<ssize_t>(c->data.size())) {
                        if (file >= 0) ::close(file);
                        self->copying_.reset();
                        return 0;
                    }
                } else std::memcpy(m.payload_, c->data.data(), c->data.size());
                (void)self->xserver_client_->sendMessage({reinterpret_cast<const uint8_t*>(&m), sizeof(m)}, file);
                if (file >= 0) ::close(file);
                self->desktop_has_ = c->picture ? Copied::Picture : Copied::Text;
            }
            self->copying_.reset();                     // (all of it, or too much, or it broke off)
            return 0;
        }
        return 0;
    }, copying_.get());
    if (!copying_->source) copying_.reset();
    wl_display_flush_clients(display_.get());
}

}  // namespace fbx::xwayland
