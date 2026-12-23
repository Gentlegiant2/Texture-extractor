// Makes small copies of RAW pictures. No Android code here, so it can be tested on any computer.
// Every value is stored in one byte as 255 * sqrt(level), where level runs from black (0) to white (1). The square root
// keeps the steps below the picture's own noise. 255 is reserved for spots where the sensor was blown out.
#pragma once
#include "dng.h"

#include <algorithm>
#include <cmath>
#include <vector>

inline uint8_t packLevel(float level, bool white) {
    if (white) return 255;
    return (uint8_t)std::min(254l, std::lround(255 * std::sqrt(std::clamp(level, 0.f, 1.f))));
}

// One sweep frame. Green is averaged over 4 x 4 RAW pixels, red and blue over 8 x 8, stored one after the other.
inline size_t sweepSize(int w, int h) { return (size_t)(w / 4) * (h / 4) + 2 * (size_t)(w / 8) * (h / 8); }

// Returns the share of green values that were blown out. cfa as in Dng, stride in bytes.
inline float shrinkSweep(const uint8_t* raw, size_t stride, int w, int h, const int* cfa, const float* black, float white, uint8_t* out) {
    const int gw = w / 4, gh = h / 4, cw = w / 8, ch = h / 8;
    const float clip = white * 0.98f;
    std::vector<float> sum[3], top[3];
    size_t blown = 0;
    for (int c = 0; c < 3; c++) { sum[c].resize(c == 1 ? gw : cw); top[c].resize(sum[c].size()); }
    uint8_t* green = out;
    uint8_t* red = out + (size_t)gw * gh;
    uint8_t* blue = red + (size_t)cw * ch;
    for (int y = 0; y < gh * 4; y++) {
        if (y % 4 == 0) { std::fill(sum[1].begin(), sum[1].end(), 0.f); std::fill(top[1].begin(), top[1].end(), 0.f); }
        if (y % 8 == 0) for (int c = 0; c < 3; c += 2) { std::fill(sum[c].begin(), sum[c].end(), 0.f); std::fill(top[c].begin(), top[c].end(), 0.f); }
        const uint16_t* row = (const uint16_t*)(raw + y * stride);
        for (int k = 0; k < 2; k++) {
            const int q = (y & 1) * 2 + k, c = cfa[q], shift = c == 1 ? 2 : 3, n = (int)sum[c].size();
            for (int i = 0; i < n; i++) for (int x = (i << shift) + k; x < (i + 1) << shift; x += 2) {
                const float v = row[x];
                sum[c][i] += v - black[q];
                top[c][i] = std::max(top[c][i], v);
            }
        }
        if (y % 4 == 3) for (int i = 0; i < gw; i++) {
            const bool over = top[1][i] >= clip;
            blown += over;
            green[(size_t)(y / 4) * gw + i] = packLevel(sum[1][i] / 8 / (white - black[1]), over);
        }
        if (y % 8 == 7 && y / 8 < ch) for (int c = 0; c < 3; c += 2) for (int i = 0; i < cw; i++)
            (c ? blue : red)[(size_t)(y / 8) * cw + i] = packLevel(sum[c][i] / 16 / (white - black[0]), top[c][i] >= clip);
    }
    return (float)blown / ((size_t)gw * gh);
}

// Grain detail: adds variation to a gray roughness picture from the color picture of the same size. Spots lighter than
// their surroundings read rougher, as the open grain in wood or the pits in stone usually are. A guess, not a
// measurement. Both are RGBA; rough is changed in place.
inline void addGrain(const uint8_t* color, size_t colorStride, uint8_t* rough, size_t roughStride, int w, int h) {
    constexpr int R = 12;
    const size_t n = (size_t)w * h;
    // Black corners that no shot covered are holes, kept out of the surroundings.
    std::vector<float> g(n), a(n), m(n), t(n);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const float v = color[(size_t)y * colorStride + 4 * (size_t)x + 1];
        g[(size_t)y * w + x] = v;
        m[(size_t)y * w + x] = v > 3 ? 1.f : 0.f;
        a[(size_t)y * w + x] = v > 3 ? v : 0.f;
    }
    // Running average along lines of count values, step apart, with the ends held.
    auto average = [&](const float* in, float* out, int count, size_t step) {
        float sum = 0;
        for (int i = -R; i <= R; i++) sum += in[step * std::clamp(i, 0, count - 1)];
        for (int i = 0; i < count; i++) {
            out[step * i] = sum / (2 * R + 1);
            sum += in[step * std::min(i + R + 1, count - 1)] - in[step * std::max(i - R, 0)];
        }
    };
    for (std::vector<float>* picture : {&a, &m})
        for (int pass = 0; pass < 3; pass++) {      // Three rounds come close to a smooth bell shaped blur.
            for (int y = 0; y < h; y++) average(&(*picture)[(size_t)y * w], &t[(size_t)y * w], w, 1);
            for (int x = 0; x < w; x++) average(&t[x], &(*picture)[x], h, w);
        }
    // Now lighter or darker than around.
    for (size_t i = 0; i < n; i++) g[i] = g[i] > 3 ? g[i] / std::max(1.f, a[i] / std::max(1e-3f, m[i])) - 1 : 0.f;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        float s = 0;
        for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++)
            s += (2 - std::abs(i)) * (2 - std::abs(j)) * g[(size_t)std::clamp(y + j, 0, h - 1) * w + std::clamp(x + i, 0, w - 1)];
        uint8_t* o = rough + (size_t)y * roughStride + 4 * (size_t)x;
        const long v = std::lround(o[0] + 255 * 0.6f * std::clamp(s / 16, -0.05f, 0.35f));
        o[0] = o[1] = o[2] = (uint8_t)std::clamp(v, 0l, 255l);
    }
}

// Normals (OpenGL style, green up) from upright 16 bit heights. slope turns a difference of 1 between neighbours into a slope.
// Eight bits cannot hold the slopes of a nearly flat surface, so those need a slope larger than the true one.
inline void normalsFromHeight(const uint16_t* h, int w, int hgt, float slope, uint8_t* rgba, size_t stride) {
    for (int y = 0; y < hgt; y++) for (int x = 0; x < w; x++) {
        const size_t row = (size_t)y * w;
        const float gx = ((float)h[row + std::min(x + 1, w - 1)] - h[row + std::max(x - 1, 0)]) / 2 * slope;
        const float gy = ((float)h[(size_t)std::min(y + 1, hgt - 1) * w + x] - h[(size_t)std::max(y - 1, 0) * w + x]) / 2 * slope;
        const float n = 1 / std::sqrt(gx * gx + gy * gy + 1);
        uint8_t* o = rgba + (size_t)y * stride + (size_t)x * 4;
        o[0] = (uint8_t)std::lround(127.5f - 127.5f * gx * n);
        o[1] = (uint8_t)std::lround(127.5f + 127.5f * gy * n);
        o[2] = (uint8_t)std::lround(127.5f + 127.5f * n);
        o[3] = 255;
    }
}

// A half size RGBA copy of a RAW photo: every 2 x 2 group of RAW pixels becomes one pixel.
inline void shrinkPhoto(const Dng& r, uint8_t* rgba, size_t stride) {
    for (int y = 0; y < r.h / 2; y++) for (int x = 0; x < r.w / 2; x++) {
        float sum[3] = {0, 0, 0};
        int n[3] = {0, 0, 0};
        bool over[3] = {false, false, false};
        for (int q = 0; q < 4; q++) {
            const int c = r.cfa[q], a = 2 * x + (q & 1), b = 2 * y + (q >> 1);
            sum[c] += r.at(a, b); n[c]++;
            over[c] |= r.raw(a, b) >= r.white * 0.98f;
        }
        uint8_t* o = rgba + y * stride + 4 * (size_t)x;
        for (int c = 0; c < 3; c++) o[c] = packLevel(sum[c] / std::max(1, n[c]) / (r.white - r.black[0]), over[c]);
        o[3] = 255;
    }
}
