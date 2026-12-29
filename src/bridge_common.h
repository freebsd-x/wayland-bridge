#pragma once
// What the bridge's files share: the protocols' headers, and the one table that more than
// one of them hands out.

#include "xserver/shm_frame.h"
#include "xwayland-bridge/wayland_bridge.h"
#include "xdg-shell-protocol.h"
#include "single-pixel-buffer-v1-protocol.h"
#include "wayland-drm-protocol.h"
#include "idle-inhibit-unstable-v1-protocol.h"
// wlr-layer-shell uses 'namespace' as a parameter name, which is a C++ keyword.
#define namespace wlr_namespace
#include "wlr-layer-shell-unstable-v1-protocol.h"
#undef namespace
#include "xdg-dialog-v1-protocol.h"
#include "fractional-scale-v1-protocol.h"
#include "cursor-shape-v1-protocol.h"
#include "text-input-unstable-v3-protocol.h"
#include "linux-dmabuf-unstable-v1-protocol.h"
#include "xdg-output-unstable-v1-protocol.h"
#include "relative-pointer-unstable-v1-protocol.h"
#include "pointer-constraints-unstable-v1-protocol.h"
#include "wlr-screencopy-unstable-v1-protocol.h"
#include "xdg-decoration-unstable-v1-protocol.h"
#include "presentation-time-protocol.h"
#include "viewporter-protocol.h"
#include "xdg-activation-v1-protocol.h"
#include "security-context-v1-protocol.h"
#include "ext-idle-notify-v1-protocol.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utility>
#include <xkbcommon/xkbcommon.h>

#include <cctype>
#include <cstdio>

namespace fbx::xwayland {
// Writes it all and closes it, on a thread of its own (clipboard.cc).
void pourText(std::string text, int fd);


// Every kind of buffer (shared memory, graphics memory, one pixel) answers the same way.
extern const struct wl_buffer_interface buffer_implementation;

} // namespace fbx::xwayland
