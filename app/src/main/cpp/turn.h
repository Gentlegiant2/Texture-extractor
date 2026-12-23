// Cuts a turned box out of a picture or map, for a crop that was rotated by hand. No Android code here, so it can be
// tested on any computer.
#pragma once
#include "tile.h"

/**
 * Where each pixel of an ow x oh box comes from. The picture is turned clockwise by angle degrees under the box, whose
 * middle lies at (cx, cy) of the source, counted so that the first pixel's middle is (0.5, 0.5).
 */
struct Turn {
    float cx, cy, c, s, ow, oh;
    Turn(float x, float y, float angle, int w, int h) : cx(x), cy(y), ow((float)w), oh((float)h) {
        const double a = angle * 3.14159265358979323846 / 180;
        c = (float)std::cos(a);
        s = (float)std::sin(a);
        // Quarter turns are exact, so that they don't soften anything.
        if (std::abs(c) < 1e-6f) c = 0, s = s < 0 ? -1.f : 1.f;
        if (std::abs(s) < 1e-6f) s = 0, c = c < 0 ? -1.f : 1.f;
    }
    void from(int x, int y, float& u, float& v) const {
        const float rx = x + 0.5f - ow / 2, ry = y + 0.5f - oh / 2;
        u = cx + rx * c + ry * s - 0.5f;
        v = cy - rx * s + ry * c - 0.5f;
    }
};

/**
 * Pictures are RGBA. kind: 0 color, which is sampled more sharply, 1 a normal map (OpenGL style), whose directions turn
 * with the picture, 2 gray.
 */
inline void turnPicture(const uint8_t* src, int sw, int sh, size_t sstride, uint8_t* out, int ow, int oh, size_t ostride,
                        const Turn& t, int kind) {
    auto read = [&](int x, int y, float* v) {
        const uint8_t* p = src + (size_t)y * sstride + (size_t)x * 4;
        v[0] = p[0];
        v[1] = p[1];
        v[2] = p[2];
    };
    auto byte = [](float v) { return (uint8_t)std::min(std::max(v + 0.5f, 0.f), 255.f); };
    tiling::rows(oh, [&](int y) {
        uint8_t* o = out + (size_t)y * ostride;
        for (int x = 0; x < ow; x++, o += 4) {
            float u, w, v[3];
            t.from(x, y, u, w);
            u = std::min(std::max(u, 0.f), sw - 1.f);
            w = std::min(std::max(w, 0.f), sh - 1.f);
            if (kind == 0) tiling::between(read, sw, sh, u, w, v);
            else {
                const int i = std::min((int)u, sw - 2), j = std::min((int)w, sh - 2);
                const float a = u - i, b = w - j;
                float q[4][3];
                read(i, j, q[0]);
                read(i + 1, j, q[1]);
                read(i, j + 1, q[2]);
                read(i + 1, j + 1, q[3]);
                for (int k = 0; k < 3; k++)
                    v[k] = (q[0][k] * (1 - a) + q[1][k] * a) * (1 - b) + (q[2][k] * (1 - a) + q[3][k] * a) * b;
            }
            if (kind == 1) {
                const float nx = v[0] / 127.5f - 1, ny = v[1] / 127.5f - 1, nz = v[2] / 127.5f - 1;
                const float rx = t.c * nx + t.s * ny, ry = t.c * ny - t.s * nx;
                const float length = std::max(std::sqrt(rx * rx + ry * ry + nz * nz), 1e-6f);
                v[0] = (rx / length + 1) * 127.5f;
                v[1] = (ry / length + 1) * 127.5f;
                v[2] = (nz / length + 1) * 127.5f;
            }
            o[0] = byte(v[0]);
            o[1] = byte(v[1]);
            o[2] = byte(v[2]);
            o[3] = 255;
        }
    });
}

/** The same for 16 bit heights. */
inline void turnHeights(const uint16_t* src, int sw, int sh, uint16_t* out, int ow, int oh, const Turn& t) {
    tiling::rows(oh, [&](int y) {
        for (int x = 0; x < ow; x++) {
            float u, w;
            t.from(x, y, u, w);
            u = std::min(std::max(u, 0.f), sw - 1.f);
            w = std::min(std::max(w, 0.f), sh - 1.f);
            const int i = std::min((int)u, sw - 2), j = std::min((int)w, sh - 2);
            const float a = u - i, b = w - j;
            const uint16_t* p = src + (size_t)j * sw + i;
            const float v = (p[0] * (1 - a) + p[1] * a) * (1 - b) + (p[sw] * (1 - a) + p[sw + 1] * a) * b;
            out[(size_t)y * ow + x] = (uint16_t)std::min(v + 0.5f, 65535.f);
        }
    });
}
