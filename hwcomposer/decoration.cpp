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

#include "decoration.h"

#include <cmath>
#include <cstring>
#include <string>

#include <fcntl.h>
#include <linux/input.h>
#include <linux/memfd.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cutils/properties.h>
#include <log/log.h>

#include <wayland-client.h>
#include "wayland-hwc.h"
#include "xdg-shell-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"

using namespace waydroid_deco;

DecorationPolicy decoration_policy() {
    char value[PROPERTY_VALUE_MAX];
    property_get("persist.waydroid.decorations", value, "none");
    const std::string v(value);
    if (v == "auto" || v == "true" || v == "1")
        return DecorationPolicy::Auto;
    if (v == "client" || v == "csd")
        return DecorationPolicy::Client;
    if (v == "server" || v == "ssd")
        return DecorationPolicy::Server;
    return DecorationPolicy::None;
}

struct decoration_shm_buffer {
    struct wl_conn *conn = nullptr;
    struct wl_buffer *buffer = nullptr;
    void *data = nullptr;
    size_t size = 0;
    int width = 0;
    int height = 0;
    std::atomic<bool> busy {false};

    ~decoration_shm_buffer() {
        /* After a disconnect the proxy is already gone with the display. */
        if (buffer && conn->proxies_valid)
            wl_buffer_destroy(buffer);
        if (data)
            munmap(data, size);
    }
};

static void shm_buffer_release(void *data, struct wl_buffer *) {
    /* Null for the border's pixel, which is never redrawn. */
    if (data)
        static_cast<decoration_shm_buffer *>(data)->busy = false;
}

static const struct wl_buffer_listener shm_buffer_listener = {
    .release = shm_buffer_release,
};

static std::unique_ptr<decoration_shm_buffer>
create_shm_buffer(struct wl_conn *conn, int width, int height)
{
    if (!conn->shm || width <= 0 || height <= 0)
        return nullptr;

    auto buf = std::make_unique<decoration_shm_buffer>();
    buf->conn = conn;
    buf->width = width;
    buf->height = height;
    buf->size = size_t(width) * height * 4;

    int fd = syscall(SYS_memfd_create, "waydroid-decoration", MFD_CLOEXEC);
    if (fd < 0) {
        ALOGE("decoration: memfd_create failed: %s", strerror(errno));
        return nullptr;
    }
    if (ftruncate(fd, buf->size) < 0) {
        ALOGE("decoration: ftruncate failed: %s", strerror(errno));
        close(fd);
        return nullptr;
    }
    buf->data = mmap(nullptr, buf->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (buf->data == MAP_FAILED) {
        ALOGE("decoration: mmap failed: %s", strerror(errno));
        buf->data = nullptr;
        close(fd);
        return nullptr;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(conn->shm, fd, buf->size);
    buf->buffer = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4,
                                            WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(buf->buffer, &shm_buffer_listener, buf.get());
    return buf;
}

/* A buffer the host is not reading, of the requested size. Keeps at most a
 * few around: they are only redrawn on resize, hover and focus changes. */
static decoration_shm_buffer *
get_shm_buffer(window_decoration *d, int width, int height)
{
    for (auto &buf : d->buffers) {
        if (!buf->busy && buf->width == width && buf->height == height)
            return buf.get();
    }
    if (d->buffers.size() >= 3) {
        for (auto it = d->buffers.begin(); it != d->buffers.end();) {
            if (!(*it)->busy)
                it = d->buffers.erase(it);
            else
                ++it;
        }
    }
    auto buf = create_shm_buffer(d->win->conn, width, height);
    if (!buf)
        return nullptr;
    d->buffers.push_back(std::move(buf));
    return d->buffers.back().get();
}

static void decoration_handle_configure(void *data, struct zxdg_toplevel_decoration_v1 *,
                                        uint32_t mode)
{
    auto *d = static_cast<window_decoration *>(data);
    d->host_mode = mode;
    ALOGI("decoration: host picked %s-side decorations",
          mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE ? "server" : "client");
}

static const struct zxdg_toplevel_decoration_v1_listener decoration_listener = {
    .configure = decoration_handle_configure,
};

std::unique_ptr<window_decoration> decoration_create(struct window *window)
{
    DecorationPolicy policy = decoration_policy();
    if (policy == DecorationPolicy::None || !window->xdg_toplevel)
        return nullptr;

    auto d = std::make_unique<window_decoration>();
    d->win = window;
    d->policy = policy;

    struct wl_conn *conn = window->conn;
    if (conn->decoration_manager) {
        d->xdg_decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(
                conn->decoration_manager, window->xdg_toplevel);
        zxdg_toplevel_decoration_v1_add_listener(d->xdg_decoration, &decoration_listener, d.get());
        zxdg_toplevel_decoration_v1_set_mode(d->xdg_decoration,
                policy == DecorationPolicy::Client ? ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE
                                                   : ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    ALOGI("decoration: policy %d, host %s xdg-decoration", int(policy),
          conn->decoration_manager ? "supports" : "does not support");
    return d;
}

window_decoration::~window_decoration()
{
    struct wl_conn *conn = win ? win->conn : nullptr;
    if (!conn || !conn->proxies_valid) {
        buffers.clear();
        return;
    }

    if (title_subsurface)
        wl_subsurface_destroy(title_subsurface);
    if (title_viewport)
        wp_viewport_destroy(title_viewport);
    if (title_surface)
        wl_surface_destroy(title_surface);
    if (border_subsurface)
        wl_subsurface_destroy(border_subsurface);
    if (border_viewport)
        wp_viewport_destroy(border_viewport);
    if (border_surface)
        wl_surface_destroy(border_surface);
    if (border_buffer)
        wl_buffer_destroy(border_buffer);
    buffers.clear();
    /* Must go before the xdg_toplevel, or it is an orphaned error. */
    if (xdg_decoration)
        zxdg_toplevel_decoration_v1_destroy(xdg_decoration);
}

static bool can_draw(const window_decoration *d)
{
    const struct wl_conn *conn = d->win->conn;
    return conn->compositor && conn->subcompositor && conn->viewporter && conn->shm;
}

bool decoration_client_side(const window_decoration *d)
{
    if (!d || !can_draw(d))
        return false;
    switch (d->policy) {
        case DecorationPolicy::Client:
            return true;
        case DecorationPolicy::Auto:
            /* No xdg-decoration (GNOME): nobody else will. With it, only when
             * the host turned down server-side. */
            return !d->xdg_decoration
                    || d->host_mode.load() == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
        case DecorationPolicy::Server:
        case DecorationPolicy::None:
            break;
    }
    return false;
}

int decoration_title_height(const window_decoration *d, bool fullscreen)
{
    return decoration_client_side(d) && !fullscreen ? kTitleHeight : 0;
}

bool decoration_owns_surface(const window_decoration *d, const struct wl_surface *surface)
{
    return d && surface && (surface == d->title_surface || surface == d->border_surface);
}

static double decoration_scale(const window_decoration *d)
{
    const double scale = d->win->conn->dpy->scale;
    return scale > 0 ? scale : 1.0;
}

static bool ensure_surfaces(window_decoration *d)
{
    if (d->title_surface)
        return true;

    struct window *win = d->win;
    struct wl_conn *conn = win->conn;

    d->title_surface = wl_compositor_create_surface(conn->compositor);
    d->title_subsurface = wl_subcompositor_get_subsurface(conn->subcompositor,
                                                          d->title_surface, win->surface);
    d->title_viewport = wp_viewporter_get_viewport(conn->viewporter, d->title_surface);

    d->border_surface = wl_compositor_create_surface(conn->compositor);
    d->border_subsurface = wl_subcompositor_get_subsurface(conn->subcompositor,
                                                           d->border_surface, win->surface);
    /* Under the window: only the part sticking out around it takes input. */
    wl_subsurface_place_below(d->border_subsurface, win->surface);
    d->border_viewport = wp_viewporter_get_viewport(conn->viewporter, d->border_surface);

    /* One transparent pixel, stretched. */
    auto pixel = create_shm_buffer(conn, 1, 1);
    if (pixel) {
        memset(pixel->data, 0, pixel->size);
        /* Keep the wl_buffer, drop the rest: the listener must not write
         * through a pointer that is about to die. */
        d->border_buffer = pixel->buffer;
        wl_buffer_set_user_data(pixel->buffer, nullptr);
        pixel->buffer = nullptr;
    }
    return true;
}

static void draw_title(window_decoration *d)
{
    const double scale = decoration_scale(d);
    const int width = d->state.width;
    const int buf_w = int(std::ceil(width * scale));
    const int buf_h = int(std::ceil(kTitleHeight * scale));

    decoration_shm_buffer *buf = get_shm_buffer(d, buf_w, buf_h);
    if (!buf)
        return;

    render_title(d->state, static_cast<uint32_t *>(buf->data), buf_w, buf_h, buf_w, scale);
    buf->busy = true;
    wl_surface_attach(d->title_surface, buf->buffer, 0, 0);
    wl_surface_damage(d->title_surface, 0, 0, INT32_MAX, INT32_MAX);
    wp_viewport_set_destination(d->title_viewport, width, kTitleHeight);
    wl_surface_commit(d->title_surface);

    d->drawn = d->state;
    d->drawn_valid = true;
    d->drawn_scale = scale;
    d->title_mapped = true;
}

void decoration_update(window_decoration *d, int content_width, int content_height)
{
    if (!d)
        return;
    struct window *win = d->win;

    d->state.width = content_width;
    d->state.activated = win->activated;
    d->state.maximized = win->maximized;
    d->state.fullscreen = win->fullscreen;
    d->state.tiled = win->tiled;
    d->content_height = content_height;

    const bool csd = decoration_client_side(d) && content_width > 0 && content_height > 0;
    const bool want_title = csd && title_visible(d->state);
    const bool want_border = csd && border_visible(d->state);

    if ((want_title || want_border) && !ensure_surfaces(d))
        return;

    if (want_title) {
        wl_subsurface_set_position(d->title_subsurface, 0, -kTitleHeight);
        if (!d->title_mapped || !d->drawn_valid || d->drawn != d->state
                || d->drawn_scale != decoration_scale(d))
            draw_title(d);
    } else if (d->title_mapped) {
        wl_surface_attach(d->title_surface, nullptr, 0, 0);
        wl_surface_commit(d->title_surface);
        d->title_mapped = false;
        d->state.hover = d->state.pressed = Button::None;
    }

    if (want_border && d->border_buffer) {
        const int top = title_visible(d->state) ? kTitleHeight : 0;
        wl_subsurface_set_position(d->border_subsurface, -kResizeBorder, -top - kResizeBorder);
        if (!d->border_mapped) {
            wl_surface_attach(d->border_surface, d->border_buffer, 0, 0);
            wp_viewport_set_source(d->border_viewport, wl_fixed_from_int(0), wl_fixed_from_int(0),
                                   wl_fixed_from_int(1), wl_fixed_from_int(1));
        }
        wp_viewport_set_destination(d->border_viewport, content_width + 2 * kResizeBorder,
                                    content_height + top + 2 * kResizeBorder);
        wl_surface_commit(d->border_surface);
        d->border_mapped = true;
    } else if (d->border_mapped) {
        wl_surface_attach(d->border_surface, nullptr, 0, 0);
        wl_surface_commit(d->border_surface);
        d->border_mapped = false;
    }
}

/* Surface-local to content coordinates. */
static void to_content(const window_decoration *d, const struct wl_surface *surface,
                       double x, double y, double *cx, double *cy)
{
    const int top = title_visible(d->state) ? kTitleHeight : 0;
    if (surface == d->title_surface) {
        *cx = x;
        *cy = y - kTitleHeight;
    } else {
        *cx = x - kResizeBorder;
        *cy = y - top - kResizeBorder;
    }
}

static uint32_t cursor_shape_for(const Hit &hit)
{
    if (hit.kind != Hit::Resize)
        return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
    switch (hit.edge) {
        case EDGE_TOP: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_N_RESIZE;
        case EDGE_BOTTOM: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_S_RESIZE;
        case EDGE_LEFT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_W_RESIZE;
        case EDGE_RIGHT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_E_RESIZE;
        case EDGE_TOP | EDGE_LEFT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NW_RESIZE;
        case EDGE_TOP | EDGE_RIGHT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NE_RESIZE;
        case EDGE_BOTTOM | EDGE_LEFT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SW_RESIZE;
        case EDGE_BOTTOM | EDGE_RIGHT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SE_RESIZE;
    }
    return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
}

/* Without wp_cursor_shape the Android pointer image stays up, which is fine
 * over the title bar and merely unhelpful over the border. */
static void set_cursor(window_decoration *d, const Hit &hit)
{
    struct wl_conn *conn = d->win->conn;
    if (!conn->cursor_shape_manager || !conn->pointer)
        return;
    if (!conn->cursor_shape_device)
        conn->cursor_shape_device = wp_cursor_shape_manager_v1_get_pointer(conn->cursor_shape_manager,
                                                                           conn->pointer);
    const uint32_t shape = cursor_shape_for(hit);
    if (shape == d->cursor_shape)
        return;
    wp_cursor_shape_device_v1_set_shape(conn->cursor_shape_device, conn->pointer_enter_serial, shape);
    d->cursor_shape = shape;
}

/* Redraw now for hover and press feedback; the title bar is a synchronized
 * subsurface, so its new buffer shows with the parent's next commit. */
static void refresh_title(window_decoration *d)
{
    if (!d->title_mapped || (d->drawn_valid && d->drawn == d->state))
        return;
    draw_title(d);
    wl_surface_commit(d->win->surface);
    wl_display_flush(d->win->conn->display);
}

static void track_pointer(window_decoration *d, struct wl_surface *surface, double x, double y)
{
    to_content(d, surface, x, y, &d->pointer_x, &d->pointer_y);
    const Hit hit = hit_test(d->state, d->content_height, d->pointer_x, d->pointer_y);
    d->state.hover = hit.kind == Hit::Press ? hit.button : Button::None;
    set_cursor(d, hit);
    refresh_title(d);
}

void decoration_pointer_enter(window_decoration *d, struct wl_surface *surface, double x, double y)
{
    /* The enter just put the Android cursor image back up. */
    d->cursor_shape = 0;
    track_pointer(d, surface, x, y);
}

void decoration_pointer_motion(window_decoration *d, struct wl_surface *surface, double x, double y)
{
    track_pointer(d, surface, x, y);
}

void decoration_pointer_leave(window_decoration *d)
{
    d->state.hover = Button::None;
    d->state.pressed = Button::None;
    d->cursor_shape = 0;
    refresh_title(d);
}

void decoration_toggle_maximize(struct window *window)
{
    if (!window->xdg_toplevel)
        return;
    if (window->fullscreen)
        xdg_toplevel_unset_fullscreen(window->xdg_toplevel);
    else if (window->maximized)
        xdg_toplevel_unset_maximized(window->xdg_toplevel);
    else
        xdg_toplevel_set_maximized(window->xdg_toplevel);
    wl_display_flush(window->conn->display);
}

static DecorationAction activate(window_decoration *d, Button b)
{
    switch (b) {
        case Button::Minimize:
            d->win->minimize();
            break;
        case Button::Maximize:
            decoration_toggle_maximize(d->win);
            break;
        case Button::Close:
            return DecorationAction::Close;
        case Button::None:
            break;
    }
    return DecorationAction::None;
}

DecorationAction decoration_pointer_button(window_decoration *d, uint32_t serial, uint32_t time,
                                           uint32_t button, bool pressed)
{
    struct window *win = d->win;
    struct wl_conn *conn = win->conn;
    const Hit hit = hit_test(d->state, d->content_height, d->pointer_x, d->pointer_y);

    if (pressed) {
        if (button == BTN_LEFT) {
            switch (hit.kind) {
                case Hit::Press:
                    d->state.pressed = hit.button;
                    refresh_title(d);
                    break;
                case Hit::Move:
                    if (d->last_move_press_valid && time - d->last_move_press_ms < 400) {
                        d->last_move_press_valid = false;
                        decoration_toggle_maximize(win);
                    } else {
                        d->last_move_press_ms = time;
                        d->last_move_press_valid = true;
                        if (conn->seat)
                            xdg_toplevel_move(win->xdg_toplevel, conn->seat, serial);
                    }
                    break;
                case Hit::Resize:
                    if (conn->seat)
                        xdg_toplevel_resize(win->xdg_toplevel, conn->seat, serial, hit.edge);
                    break;
                case Hit::None:
                    break;
            }
        } else if (button == BTN_RIGHT && (hit.kind == Hit::Move || hit.kind == Hit::Press)) {
            /* Window geometry coordinates: its origin is the title bar's. */
            if (conn->seat)
                xdg_toplevel_show_window_menu(win->xdg_toplevel, conn->seat, serial,
                                              int(d->pointer_x), int(d->pointer_y) + kTitleHeight);
        }
        wl_display_flush(conn->display);
        return DecorationAction::None;
    }

    if (button != BTN_LEFT)
        return DecorationAction::None;
    const Button was = d->state.pressed;
    d->state.pressed = Button::None;
    refresh_title(d);
    if (was != Button::None && hit.kind == Hit::Press && hit.button == was)
        return activate(d, was);
    return DecorationAction::None;
}

void decoration_touch_down(window_decoration *d, struct wl_surface *surface, uint32_t serial,
                           double x, double y)
{
    struct window *win = d->win;
    struct wl_conn *conn = win->conn;
    double cx, cy;
    to_content(d, surface, x, y, &cx, &cy);
    const Hit hit = hit_test(d->state, d->content_height, cx, cy);
    d->touch_button = Button::None;
    switch (hit.kind) {
        case Hit::Press:
            d->touch_button = hit.button;
            d->state.pressed = hit.button;
            refresh_title(d);
            break;
        case Hit::Move:
            if (conn->seat)
                xdg_toplevel_move(win->xdg_toplevel, conn->seat, serial);
            break;
        case Hit::Resize:
            if (conn->seat)
                xdg_toplevel_resize(win->xdg_toplevel, conn->seat, serial, hit.edge);
            break;
        case Hit::None:
            break;
    }
    wl_display_flush(conn->display);
}

DecorationAction decoration_touch_up(window_decoration *d)
{
    const Button was = d->touch_button;
    d->touch_button = Button::None;
    d->state.pressed = Button::None;
    refresh_title(d);
    return activate(d, was);
}
