// The color settings picked by hand (ColorLook.kt), put into a saved picture. Edges are sharpened first and the matrix
// comes after, as assets/model.frag does on screen. Plain C++, so it can be tested on a computer.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

// rgba is changed in place. m is three rows of red, green, blue and an added amount, for colors from 0 to 1. radius is
// how far apart, in pixels, sharpening compares. wrap is for a tile, whose opposite edges are neighbours.
inline void adjustColors(uint8_t* rgba, int w, int h, size_t stride, const float* m, float sharpen, int radius, bool wrap) {
    // How light each pixel was before anything changed. Sharpening looks only at this, so colors get no fringes.
    std::vector<uint8_t> light;
    if (sharpen > 0) {
        light.resize((size_t)w * h);
        for (int y = 0; y < h; y++) {
            const uint8_t* p = rgba + y * stride;
            for (int x = 0; x < w; x++, p += 4) light[(size_t)y * w + x] = (uint8_t)((54 * p[0] + 183 * p[1] + 19 * p[2] + 128) >> 8);
        }
    }
    int q[12];      // In steps of 1/65536, so that 100 MP stays quick.
    for (int i = 0; i < 12; i++) q[i] = (int)std::lround(m[i] * (i % 4 == 3 ? 255 * 65536.f : 65536.f));
    const int amount = (int)std::lround(sharpen * 256 / 4);
    auto at = [wrap](int v, int n) { return wrap ? ((v % n) + n) % n : std::clamp(v, 0, n - 1); };
    for (int y = 0; y < h; y++) {
        uint8_t* p = rgba + y * stride;
        const uint8_t* here = light.empty() ? nullptr : light.data() + (size_t)y * w;
        const uint8_t* up = light.empty() ? nullptr : light.data() + (size_t)at(y - radius, h) * w;
        const uint8_t* down = light.empty() ? nullptr : light.data() + (size_t)at(y + radius, h) * w;
        for (int x = 0; x < w; x++, p += 4) {
            int c[3] = {p[0], p[1], p[2]};
            if (here) {
                const int edge = 4 * here[x] - up[x] - down[x] - here[at(x - radius, w)] - here[at(x + radius, w)];
                const int add = (edge * amount) >> 8;
                for (int& v : c) v = std::clamp(v + add, 0, 255);
            }
            for (int k = 0; k < 3; k++)
                p[k] = (uint8_t)std::clamp((q[4 * k] * c[0] + q[4 * k + 1] * c[1] + q[4 * k + 2] * c[2] + q[4 * k + 3] + 32768) >> 16, 0, 255);
        }
    }
}
