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
 * Client-side window decoration for the full UI window: the geometry, the hit
 * testing and the drawing. Nothing in here knows about Wayland or Android, so
 * it can be exercised on its own (see decoration.cpp for the glue).
 *
 * Coordinates are logical (surface) units relative to the top-left corner of
 * the Android content. The title bar sits above the content, at
 * y in [-kTitleHeight, 0); the invisible resize border runs kResizeBorder
 * units around the whole window (title bar included).
 */

#pragma once

#include <cstdint>

namespace waydroid_deco {

constexpr int kTitleHeight = 36;
constexpr int kResizeBorder = 10;
/* How far a corner grip runs along each edge. */
constexpr int kResizeCorner = 20;
/* Band at the top of the title bar that resizes instead of moving. */
constexpr int kResizeInset = 4;
constexpr int kCornerRadius = 12;
constexpr int kButtonRadius = 12;
/* Distance between button centres, and from the last centre to the edge. */
constexpr int kButtonPitch = 32;
constexpr int kButtonEdge = 20;

enum class Button { None, Minimize, Maximize, Close };

/* Same values as xdg_toplevel.resize_edge, so they combine and pass through. */
enum Edge : uint32_t {
    EDGE_NONE = 0,
    EDGE_TOP = 1,
    EDGE_BOTTOM = 2,
    EDGE_LEFT = 4,
    EDGE_RIGHT = 8,
};

struct State {
    int width = 0;           /* content width == title bar width */
    bool activated = true;
    bool maximized = false;
    bool fullscreen = false;
    bool tiled = false;
    Button hover = Button::None;
    Button pressed = Button::None;
};

bool operator==(const State &a, const State &b);
inline bool operator!=(const State &a, const State &b) { return !(a == b); }

struct Hit {
    enum Kind { None, Move, Resize, Press } kind = None;
    uint32_t edge = EDGE_NONE;   /* for Resize */
    Button button = Button::None; /* for Press */
};

/* The title bar goes away in fullscreen. */
bool title_visible(const State &s);
/* Resize grips only make sense for a free-floating window. */
bool border_visible(const State &s);
/* Rounded top corners, like the host's own windows; square when the window
 * is flush with something (maximized, tiled, fullscreen). */
bool rounded(const State &s);

/* Centre of a button, x relative to the content's left edge. */
double button_center_x(const State &s, Button b);

/* x, y relative to the content's top-left; content_height is needed for the
 * bottom resize grip. */
Hit hit_test(const State &s, int content_height, double x, double y);

/* Draw the title bar into premultiplied ARGB8888 pixels (little endian, as
 * WL_SHM_FORMAT_ARGB8888). buf_scale is buffer pixels per logical unit;
 * the buffer is expected to be ceil(width * scale) x ceil(kTitleHeight * scale). */
void render_title(const State &s, uint32_t *pixels, int buf_w, int buf_h,
                  int stride_px, double buf_scale);

/* Letterbox an Android display of android_w x android_h logical units into a
 * content area of content_w x content_h: uniform scale, centred. */
struct Fit {
    double scale = 1.0;
    int x = 0;
    int y = 0;
};
Fit fit_content(int android_w, int android_h, int content_w, int content_h);

}  // namespace waydroid_deco
