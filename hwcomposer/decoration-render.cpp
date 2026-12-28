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

#include "decoration-render.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace waydroid_deco {

bool operator==(const State &a, const State &b) {
    return a.width == b.width && a.activated == b.activated && a.maximized == b.maximized
            && a.fullscreen == b.fullscreen && a.tiled == b.tiled && a.hover == b.hover
            && a.pressed == b.pressed;
}

bool title_visible(const State &s) {
    return !s.fullscreen;
}

bool border_visible(const State &s) {
    return !s.fullscreen && !s.maximized && !s.tiled;
}

bool rounded(const State &s) {
    return !s.fullscreen && !s.maximized && !s.tiled;
}

double button_center_x(const State &s, Button b) {
    switch (b) {
        case Button::Close:
            return s.width - kButtonEdge;
        case Button::Maximize:
            return s.width - kButtonEdge - kButtonPitch;
        case Button::Minimize:
            return s.width - kButtonEdge - 2 * kButtonPitch;
        case Button::None:
            break;
    }
    return -1e9;
}

Hit hit_test(const State &s, int content_height, double x, double y) {
    Hit hit;
    const int w = s.width;
    const int top = title_visible(s) ? -kTitleHeight : 0;

    if (border_visible(s)) {
        uint32_t edge = EDGE_NONE;
        if (x < 0)
            edge |= EDGE_LEFT;
        else if (x >= w)
            edge |= EDGE_RIGHT;
        if (y < top)
            edge |= EDGE_TOP;
        else if (y >= content_height)
            edge |= EDGE_BOTTOM;
        /* The outer border is thin; let the top of the title bar resize too,
         * the way the host's own windows do. */
        if (edge == EDGE_NONE && y < top + kResizeInset)
            edge |= EDGE_TOP;
        if (edge != EDGE_NONE) {
            /* Corner grips reach a little way along each edge. */
            if (edge & (EDGE_TOP | EDGE_BOTTOM)) {
                if (x < kResizeCorner)
                    edge |= EDGE_LEFT;
                else if (x >= w - kResizeCorner)
                    edge |= EDGE_RIGHT;
            }
            if (edge & (EDGE_LEFT | EDGE_RIGHT)) {
                if (y < top + kResizeCorner)
                    edge |= EDGE_TOP;
                else if (y >= content_height - kResizeCorner)
                    edge |= EDGE_BOTTOM;
            }
            hit.kind = Hit::Resize;
            hit.edge = edge;
            return hit;
        }
    }

    if (title_visible(s) && y >= top && y < 0 && x >= 0 && x < w) {
        for (Button b : {Button::Close, Button::Maximize, Button::Minimize}) {
            if (std::fabs(x - button_center_x(s, b)) < kButtonPitch / 2.0) {
                hit.kind = Hit::Press;
                hit.button = b;
                return hit;
            }
        }
        hit.kind = Hit::Move;
        return hit;
    }

    return hit;
}

namespace {

struct Segment {
    float x0, y0, x1, y1;
};

float distance_to_segment(float px, float py, const Segment &s) {
    const float dx = s.x1 - s.x0, dy = s.y1 - s.y0;
    const float len2 = dx * dx + dy * dy;
    float t = len2 > 0 ? ((px - s.x0) * dx + (py - s.y0) * dy) / len2 : 0;
    t = std::clamp(t, 0.0f, 1.0f);
    const float cx = s.x0 + t * dx - px, cy = s.y0 + t * dy - py;
    return std::sqrt(cx * cx + cy * cy);
}

/* Icon strokes, in logical units around the button centre. */
int icon_segments(Button b, bool maximized, Segment out[8]) {
    switch (b) {
        case Button::Close:
            out[0] = {-4, -4, 4, 4};
            out[1] = {-4, 4, 4, -4};
            return 2;
        case Button::Maximize:
            if (!maximized) {
                out[0] = {-4, -4, 4, -4};
                out[1] = {4, -4, 4, 4};
                out[2] = {4, 4, -4, 4};
                out[3] = {-4, 4, -4, -4};
                return 4;
            }
            /* Restore: a front square and the corner of the one behind. */
            out[0] = {-4, -2, 2, -2};
            out[1] = {2, -2, 2, 4};
            out[2] = {2, 4, -4, 4};
            out[3] = {-4, 4, -4, -2};
            out[4] = {-2, -4, 4, -4};
            out[5] = {4, -4, 4, 2};
            out[6] = {-2, -4, -2, -2};
            out[7] = {2, 2, 4, 2};
            return 8;
        case Button::Minimize:
            out[0] = {-4, 3, 4, 3};
            return 1;
        case Button::None:
            break;
    }
    return 0;
}

inline float coverage(float inside_logical, double scale) {
    return std::clamp(float(inside_logical * scale + 0.5), 0.0f, 1.0f);
}

inline float over(float dst, float src, float alpha) {
    return dst + (src - dst) * alpha;
}

}  // namespace

void render_title(const State &s, uint32_t *pixels, int buf_w, int buf_h,
                  int stride_px, double scale) {
    if (!pixels || buf_w <= 0 || buf_h <= 0 || scale <= 0)
        return;

    /* Dark, like the host's dark headerbars; Android TV is dark too. */
    const float bg = s.activated ? 48.0f : 36.0f;
    const float icon_alpha = s.activated ? 0.95f : 0.55f;
    const float stroke_half = 0.75f;

    std::vector<float> grey(size_t(buf_w) * buf_h, bg);

    for (Button b : {Button::Minimize, Button::Maximize, Button::Close}) {
        const double cx = button_center_x(s, b);
        const double cy = kTitleHeight / 2.0;
        float circle_alpha = s.activated ? 0.10f : 0.06f;
        if (s.pressed == b)
            circle_alpha = 0.30f;
        else if (s.hover == b && s.pressed == Button::None)
            circle_alpha = 0.18f;

        Segment segs[8];
        const int nsegs = icon_segments(b, s.maximized, segs);

        const double reach = kButtonRadius + 1;
        const int x0 = std::max(0, int(std::floor((cx - reach) * scale)));
        const int x1 = std::min(buf_w, int(std::ceil((cx + reach) * scale)));
        const int y0 = std::max(0, int(std::floor((cy - reach) * scale)));
        const int y1 = std::min(buf_h, int(std::ceil((cy + reach) * scale)));
        for (int y = y0; y < y1; y++) {
            for (int x = x0; x < x1; x++) {
                const float lx = float((x + 0.5) / scale - cx);
                const float ly = float((y + 0.5) / scale - cy);
                const float d = std::sqrt(lx * lx + ly * ly);
                float g = grey[size_t(y) * buf_w + x];
                g = over(g, 255.0f, circle_alpha * coverage(kButtonRadius - d, scale));

                float icon = 0.0f;
                for (int i = 0; i < nsegs; i++)
                    icon = std::max(icon, coverage(stroke_half - distance_to_segment(lx, ly, segs[i]), scale));
                g = over(g, 255.0f, icon_alpha * icon);
                grey[size_t(y) * buf_w + x] = g;
            }
        }
    }

    const double radius = rounded(s) ? kCornerRadius * scale : 0.0;
    for (int y = 0; y < buf_h; y++) {
        uint32_t *row = pixels + size_t(y) * stride_px;
        for (int x = 0; x < buf_w; x++) {
            float a = 1.0f;
            if (radius > 0 && y + 0.5 < radius) {
                double ccx = -1;
                if (x + 0.5 < radius)
                    ccx = radius;
                else if (x + 0.5 > buf_w - radius)
                    ccx = buf_w - radius;
                if (ccx >= 0) {
                    const double dx = x + 0.5 - ccx, dy = y + 0.5 - radius;
                    a = std::clamp(float(radius - std::sqrt(dx * dx + dy * dy) + 0.5), 0.0f, 1.0f);
                }
            }
            const uint32_t g = uint32_t(std::lround(grey[size_t(y) * buf_w + x] * a));
            const uint32_t alpha = uint32_t(std::lround(255.0f * a));
            row[x] = alpha << 24 | g << 16 | g << 8 | g;
        }
    }
}

Fit fit_content(int android_w, int android_h, int content_w, int content_h) {
    Fit fit;
    if (android_w <= 0 || android_h <= 0 || content_w <= 0 || content_h <= 0)
        return fit;
    fit.scale = std::min(double(content_w) / android_w, double(content_h) / android_h);
    fit.x = int(std::lround((content_w - android_w * fit.scale) / 2.0));
    fit.y = int(std::lround((content_h - android_h * fit.scale) / 2.0));
    return fit;
}

}  // namespace waydroid_deco
