/*
 * Copyright © 2026 Waydroid Project.
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial
 * portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT.  IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS
 * BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
 * ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/*
 * Title bar and resize border for the full UI window
 * (persist.waydroid.decorations):
 *   none   - no decoration (default, the old behaviour)
 *   auto   - ask the host to decorate (xdg-decoration: KDE, Sway, ...); draw
 *            our own where it will not (GNOME/Mutter has no xdg-decoration)
 *   client - always draw our own
 *   server - only ever ask the host
 *
 * Our own decoration is two subsurfaces of the toplevel: a title bar above the
 * Android content with minimize/maximize/close, and an invisible border around
 * the window that starts interactive resizes. Neither ever reaches Android.
 *
 * Everything here runs with display->windowsMutex held, on whichever thread
 * the caller is on, except the xdg-decoration listener which only stores the
 * mode the host picked.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "decoration-render.h"

struct window;
struct wl_surface;
struct wl_subsurface;
struct wl_buffer;
struct wp_viewport;
struct zxdg_toplevel_decoration_v1;

enum class DecorationPolicy { None, Auto, Client, Server };
DecorationPolicy decoration_policy();

struct decoration_shm_buffer;

struct window_decoration {
    ~window_decoration();

    struct window *win = nullptr;
    DecorationPolicy policy = DecorationPolicy::None;

    struct zxdg_toplevel_decoration_v1 *xdg_decoration = nullptr;
    /* zxdg_toplevel_decoration_v1 mode the host last configured, 0 until it
     * has. Written by the listener on the wayland thread. */
    std::atomic<uint32_t> host_mode {0};

    waydroid_deco::State state;
    waydroid_deco::State drawn;
    bool drawn_valid = false;
    double drawn_scale = 0;
    int content_height = 0;

    struct wl_surface *title_surface = nullptr;
    struct wl_subsurface *title_subsurface = nullptr;
    struct wp_viewport *title_viewport = nullptr;
    bool title_mapped = false;

    struct wl_surface *border_surface = nullptr;
    struct wl_subsurface *border_subsurface = nullptr;
    struct wp_viewport *border_viewport = nullptr;
    struct wl_buffer *border_buffer = nullptr;
    bool border_mapped = false;

    std::vector<std::unique_ptr<decoration_shm_buffer>> buffers;

    /* Pointer position over the decoration, in content coordinates. */
    double pointer_x = 0;
    double pointer_y = 0;
    uint32_t cursor_shape = 0;
    uint32_t last_move_press_ms = 0;
    bool last_move_press_valid = false;

    waydroid_deco::Button touch_button = waydroid_deco::Button::None;
};

/* Before the toplevel's first commit: xdg-decoration requires it. Returns
 * null when the policy is none or the window is not an xdg_toplevel. */
std::unique_ptr<window_decoration> decoration_create(struct window *window);

/* Whether we draw (as opposed to the host, or nobody). */
bool decoration_client_side(const window_decoration *d);

/* Height our title bar takes off a window of the given fullscreen state:
 * what separates a configured window size from the Android content size. */
int decoration_title_height(const window_decoration *d, bool fullscreen);

/* Bring the subsurfaces in line with the window's state and content size.
 * Leaves the parent commit (which applies them) to the caller. */
void decoration_update(window_decoration *d, int content_width, int content_height);

bool decoration_owns_surface(const window_decoration *d, const struct wl_surface *surface);

enum class DecorationAction { None, Close };

/* Input on a decoration surface. Coordinates are surface-local. A Close
 * action is the caller's to carry out once it has dropped windowsMutex:
 * closing calls into Android. */
void decoration_pointer_enter(window_decoration *d, struct wl_surface *surface, double x, double y);
void decoration_pointer_motion(window_decoration *d, struct wl_surface *surface, double x, double y);
void decoration_pointer_leave(window_decoration *d);
DecorationAction decoration_pointer_button(window_decoration *d, uint32_t serial, uint32_t time,
                                           uint32_t button, bool pressed);
void decoration_touch_down(window_decoration *d, struct wl_surface *surface, uint32_t serial,
                           double x, double y);
DecorationAction decoration_touch_up(window_decoration *d);

/* Maximize button / title double-click: leave fullscreen first, then toggle. */
void decoration_toggle_maximize(struct window *window);
