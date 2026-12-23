// Smooths the normal map without rounding off the edges in it, and the height and roughness maps with the very same
// weights, so that all of them stay in step. No Android code here, so it can be tested on any computer.
//
// This is the recursive filter of the domain transform (Gastal and Oliveira, 2011): neighbors are averaged along rows and
// columns, less the more their surface directions differ. Grain goes, while the edge of a tread or a groove stays.
#pragma once
#include "tile.h"

/**
 * All maps are w by h. normals and rough are RGBA, rough gray. amount is from just above 0, a light touch, to 1. height
 * and rough may be null.
 */
inline void smoothMaps(uint8_t* normals, size_t nstride, int w, int h, uint16_t* height, uint8_t* rough, size_t rstride, float amount) {
    using tiling::rows;
    const size_t n = (size_t)w * h;
    const int parts = std::max(1, std::min(8, (int)std::thread::hardware_concurrency()));
    // The maps as they are filtered: the two slopes, the height and the roughness.
    std::vector<std::vector<float>> maps;
    maps.emplace_back(n);
    maps.emplace_back(n);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const uint8_t* q = normals + y * nstride + (size_t)x * 4;
        const float up = std::max(q[2] / 127.5f - 1, 0.1f);
        maps[0][(size_t)y * w + x] = (q[0] / 127.5f - 1) / up;
        maps[1][(size_t)y * w + x] = (q[1] / 127.5f - 1) / up;
    }

    // How far apart neighbors are, in the domain that is averaged over: further, where the surface turns. The turning is
    // judged on a slightly blurred copy, or single noisy pixels would count as edges and stay.
    std::vector<float> acrossX(n, 0), acrossY(n, 0);
    {
        std::vector<float> a = maps[0], b = maps[1];
        tiling::blur(a, w, h, 1, 2);
        tiling::blur(b, w, h, 1, 2);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            const size_t i = (size_t)y * w + x;
            if (x) acrossX[i] = std::abs(a[i] - a[i - 1]) + std::abs(b[i] - b[i - 1]);
            if (y) acrossY[i] = std::abs(a[i] - a[i - w]) + std::abs(b[i] - b[i - w]);
        }
    }
    // What is usual between neighbors is taken for noise, and a good deal more than that for an edge.
    const float usual = std::max(0.5f * (tiling::middle(acrossX) + tiling::middle(acrossY)), 0.002f);
    const float reach = (1.5f + 28 * amount * amount) * std::max(w, h) / 3000.f;
    const float edge = usual * (3 + 9 * amount + 30 * amount * amount * amount);
    for (size_t i = 0; i < n; i++) {
        acrossX[i] = 1 + reach / edge * acrossX[i];
        acrossY[i] = 1 + reach / edge * acrossY[i];
    }

    if (height) {
        maps.emplace_back(n);
        for (size_t i = 0; i < n; i++) maps.back()[i] = height[i];
    }
    if (rough) {
        maps.emplace_back(n);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) maps.back()[(size_t)y * w + x] = rough[y * rstride + (size_t)x * 4];
    }

    // The weights are worked out as they are needed, so that large maps don't need room for them.
    const int rounds = 3;
    for (int r = 1; r <= rounds; r++) {
        const float sigma = reach * std::sqrt(3.f) * (float)(1 << (rounds - r)) / std::sqrt((float)((1 << 2 * rounds) - 1));
        const float fall = -std::sqrt(2.f) / sigma;
        // Along the rows, there and back.
        rows(h, [&](int y) {
            std::vector<float> k((size_t)w);
            for (int x = 0; x < w; x++) k[x] = std::exp(fall * acrossX[(size_t)y * w + x]);
            for (auto& m : maps) {
                float* v = m.data() + (size_t)y * w;
                for (int x = 1; x < w; x++) v[x] += k[x] * (v[x - 1] - v[x]);
                for (int x = w - 2; x >= 0; x--) v[x] += k[x + 1] * (v[x + 1] - v[x]);
            }
        });
        // Down and up the columns, a band of them at a time, row by row.
        rows(parts, [&](int part) {
            const int from = (int)((long)w * part / parts), to = (int)((long)w * (part + 1) / parts);
            std::vector<float> k((size_t)w);
            auto step = [&](int y, int other, int weights) {
                for (int x = from; x < to; x++) k[x] = std::exp(fall * acrossY[(size_t)weights * w + x]);
                for (auto& m : maps) {
                    float* v = m.data() + (size_t)y * w;
                    const float* o = m.data() + (size_t)other * w;
                    for (int x = from; x < to; x++) v[x] += k[x] * (o[x] - v[x]);
                }
            };
            for (int y = 1; y < h; y++) step(y, y - 1, y);
            for (int y = h - 2; y >= 0; y--) step(y, y + 1, y + 1);
        });
    }

    rows(h, [&](int y) {
        for (int x = 0; x < w; x++) {
            const size_t i = (size_t)y * w + x;
            uint8_t* q = normals + y * nstride + (size_t)x * 4;
            const float a = maps[0][i], b = maps[1][i], len = std::sqrt(a * a + b * b + 1);
            q[0] = (uint8_t)std::lround(std::min(std::max((a / len + 1) * 127.5f, 0.f), 255.f));
            q[1] = (uint8_t)std::lround(std::min(std::max((b / len + 1) * 127.5f, 0.f), 255.f));
            q[2] = (uint8_t)std::lround(std::min(std::max((1 / len + 1) * 127.5f, 0.f), 255.f));
            q[3] = 255;
            size_t next = 2;
            if (height) height[i] = (uint16_t)std::lround(std::min(std::max(maps[next++][i], 0.f), 65535.f));
            if (rough) {
                uint8_t* g = rough + y * rstride + (size_t)x * 4;
                g[0] = g[1] = g[2] = (uint8_t)std::lround(std::min(std::max(maps[next][i], 0.f), 255.f));
            }
        }
    });
}
