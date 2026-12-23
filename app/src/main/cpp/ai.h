// AI normals. A small network (DeepBump by Hugo Tini) guesses normals from the color picture. The network itself is run
// from Kotlin (AiNormals.kt). This cuts the picture into its tiles, joins its answers and turns them into the app's maps.
// To take the AI part out again, see "AI normals" in CLAUDE.md.
#pragma once
#include "merge.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

class AiNormals {
public:
    static constexpr int TILE = 256;

    // rgba: the color picture at the size the network should see it. Black is where no shot looked.
    AiNormals(const uint8_t* rgba, size_t strideBytes, int width, int height) : w(width), h(height) {
        across = std::max(1, (w + 2 * PAD - TILE + STRIDE - 1) / STRIDE + 1);
        down = std::max(1, (h + 2 * PAD - TILE + STRIDE - 1) / STRIDE + 1);
        const size_t n = (size_t)w * h;
        gray.resize(n);
        seen.resize(n);
        double sum = 0;
        size_t count = 0;
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            const uint8_t* p = rgba + (size_t)y * strideBytes + (size_t)x * 4;
            const float v = (p[0] + p[1] + p[2]) / 3.f;
            const size_t i = (size_t)y * w + x;
            gray[i] = v / 255;
            seen[i] = v > 2;
            if (seen[i]) { sum += gray[i]; count++; }
        }
        // A black corner would look like a cliff to the network, so the picture is carried on outwards from its edge:
        // along each row first, then down and up for rows with nothing in them.
        const float usual = count ? (float)(sum / count) : 0.5f;
        std::vector<uint8_t> row(h, 0);
        for (int y = 0; y < h; y++) {
            float* g = gray.data() + (size_t)y * w;
            const uint8_t* s = seen.data() + (size_t)y * w;
            int last = -1;
            for (int x = 0; x < w; x++) {
                if (!s[x]) continue;
                if (last < x - 1) {
                    if (last < 0) std::fill(g, g + x, g[x]);
                    else for (int k = last + 1; k < x; k++) g[k] = g[k - last <= x - k ? last : x];
                }
                last = x;
            }
            if (last >= 0) { std::fill(g + last + 1, g + w, g[last]); row[y] = 1; }
        }
        int from = -1;
        for (int y = 0; y < h; y++) {
            if (row[y]) from = y;
            else if (from >= 0) std::copy_n(gray.data() + (size_t)from * w, w, gray.data() + (size_t)y * w);
        }
        from = -1;
        for (int y = h - 1; y >= 0; y--) {
            if (row[y]) from = y;
            else if (from >= 0) std::copy_n(gray.data() + (size_t)from * w, w, gray.data() + (size_t)y * w);
        }
        if (!count) std::fill(gray.begin(), gray.end(), usual);

        // Each tile counts fully in its middle and not at all near its rim, where the network is unsure.
        window.resize((size_t)TILE * TILE);
        float r[TILE];
        for (int i = 0; i < TILE; i++) r[i] = std::clamp((std::min(i, TILE - 1 - i) - EDGE + 1) / (float)RAMP, 0.f, 1.f);
        for (int y = 0; y < TILE; y++) for (int x = 0; x < TILE; x++) window[(size_t)y * TILE + x] = r[x] * r[y];

        weight.assign(n, 0.f);
        for (auto& c : out) c.assign(n, 0.f);
        for (auto& c : total) c.assign((size_t)TILE * TILE, 0.f);
    }

    int tiles() const { return across * down; }

    // The gray input of one tile, TILE x TILE. Past the border the picture is mirrored.
    void tile(int i, float* input) const {
        const int ox = i % across * STRIDE - PAD, oy = i / across * STRIDE - PAD;
        for (int y = 0; y < TILE; y++) for (int x = 0; x < TILE; x++)
            input[(size_t)y * TILE + x] = gray[(size_t)mirror(oy + y, h) * w + mirror(ox + x, w)];
    }

    // The network's answer for that tile: 3 x TILE x TILE, each 0 to 1.
    void add(int i, const float* answer) {
        const int ox = i % across * STRIDE - PAD, oy = i / across * STRIDE - PAD;
        bool all = ox >= 0 && oy >= 0 && ox + TILE <= w && oy + TILE <= h;
        for (int y = 0; y < TILE && all; y++) for (int x = 0; x < TILE && all; x++) all = seen[(size_t)(oy + y) * w + ox + x];
        for (int y = 0; y < TILE; y++) {
            if (oy + y < 0 || oy + y >= h) continue;
            for (int x = 0; x < TILE; x++) {
                if (ox + x < 0 || ox + x >= w) continue;
                const size_t q = (size_t)(oy + y) * w + ox + x, t = (size_t)y * TILE + x;
                weight[q] += window[t];
                for (int c = 0; c < 3; c++) out[c][q] += answer[(size_t)c * TILE * TILE + t] * window[t];
            }
        }
        if (!all) return;
        whole++;
        for (int c = 0; c < 3; c++) for (size_t t = 0; t < (size_t)TILE * TILE; t++) total[c][t] += answer[(size_t)c * TILE * TILE + t];
    }

    // After all tiles: normals (RGBA, green up) and 16 bit heights at the size of the app's maps. Returns the height range
    // in map pixels, never less than leastRange, so that a flat answer stays flat.
    // "measured" is the engine's height map, "measuredRange" its range in map pixels, and "angles" how much of it was
    // measured from the shots' angles. That part is plain geometry: it gives the shape, and the network only the fine
    // detail, because it guesses from color and may take a raised spot for a dent.
    double finish(int mapW, int mapH, uint8_t* normals, size_t strideBytes, uint16_t* height, double leastRange,
                  const uint16_t* measured = nullptr, double measuredRange = 0, float angles = 0) {
        removeLean();
        const std::vector<uint8_t> inside = shrink(16);
        const size_t n = (size_t)w * h;
        for (size_t i = 0; i < n; i++) {
            float v[3] = {0, 0, 1};
            if (inside[i] && weight[i] > 0) {
                for (int c = 0; c < 3; c++) v[c] = out[c][i] / weight[i] - 0.5f;
                const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                if (len > 1e-6f) for (float& c : v) c /= len; else { v[0] = v[1] = 0; v[2] = 1; }
            }
            for (int c = 0; c < 3; c++) out[c][i] = v[c];
        }
        std::vector<float>().swap(weight);
        std::vector<float>().swap(gray);

        const size_t m = (size_t)mapW * mapH;
        std::vector<float> gx(m), gy(m);
        for (int y = 0; y < mapH; y++) {
            const float sy = std::clamp((y + 0.5f) * h / mapH - 0.5f, 0.f, h - 1.f);
            const int y0 = (int)sy, y1 = std::min(y0 + 1, h - 1);
            const float fy = sy - y0;
            for (int x = 0; x < mapW; x++) {
                const float sx = std::clamp((x + 0.5f) * w / mapW - 0.5f, 0.f, w - 1.f);
                const int x0 = (int)sx, x1 = std::min(x0 + 1, w - 1);
                const float fx = sx - x0;
                float v[3];
                for (int c = 0; c < 3; c++) {
                    const float* a = out[c].data() + (size_t)y0 * w;
                    const float* b = out[c].data() + (size_t)y1 * w;
                    v[c] = (a[x0] * (1 - fx) + a[x1] * fx) * (1 - fy) + (b[x0] * (1 - fx) + b[x1] * fx) * fy;
                }
                const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                for (float& c : v) c /= len > 1e-6f ? len : 1;
                uint8_t* p = normals + (size_t)y * strideBytes + (size_t)x * 4;
                for (int c = 0; c < 3; c++) p[c] = (uint8_t)std::lround(127.5f + 127.5f * v[c]);
                p[3] = 255;
                // Slopes to the right and downwards. A normal leans away from the uphill side.
                const float nz = std::max(v[2], 0.2f);
                gx[(size_t)y * mapW + x] = -v[0] / nz;
                gy[(size_t)y * mapW + x] = v[1] / nz;
            }
        }
        for (auto& c : out) std::vector<float>().swap(c);

        std::vector<float> shape;
        if (measured && angles > 0) shape = underShape(mapW, mapH, measured, measuredRange, angles, gx, gy, normals, strideBytes);

        // Added up over long distances, the network's small errors would turn into hills. A strong pull towards flat
        // keeps only the detail, a few millimeters across.
        std::vector<float> z = Merger::integrateSlopes(std::move(gx), std::move(gy), mapW, mapH, 3.f);
        if (!shape.empty()) for (size_t i = 0; i < m; i++) z[i] += shape[i];
        std::vector<float> some;
        for (size_t i = 0; i < m; i += 7) {
            const size_t x = i % mapW * w / mapW, y = i / mapW * h / mapH;
            if (inside[y * w + x]) some.push_back(z[i]);
        }
        if (some.empty()) some.push_back(0);
        std::sort(some.begin(), some.end());
        double low = some[(size_t)((some.size() - 1) * 0.0005)], high = some[(size_t)((some.size() - 1) * 0.9995)];
        if (high - low < leastRange) {
            const double mid = (high + low) / 2;
            low = mid - leastRange / 2;
            high = mid + leastRange / 2;
        }
        const float scale = (float)(65535 / std::max(high - low, 1e-6));
        for (size_t i = 0; i < m; i++) height[i] = (uint16_t)std::lround(std::clamp((z[i] - (float)low) * scale, 0.f, 65535.f));
        return high - low;
    }

private:
    static constexpr int STRIDE = 160, EDGE = 24, RAMP = 64, PAD = TILE - STRIDE + EDGE;
    int w, h, across = 1, down = 1, whole = 0;
    std::vector<float> gray, window, weight, out[3], total[3];
    std::vector<uint8_t> seen;

    // Puts the network's detail on the measured shape. Rewrites the normals, leaves in gx and gy only the slopes that
    // still need to be added up, and returns the measured heights they go on top of, in map pixels.
    static std::vector<float> underShape(int w, int h, const uint16_t* measured, double range, float angles,
                                         std::vector<float>& gx, std::vector<float>& gy, uint8_t* normals, size_t strideBytes) {
        const size_t n = (size_t)w * h;
        std::vector<float> z(n), mx(n), my(n), steep(n);
        for (size_t i = 0; i < n; i++) z[i] = (float)(measured[i] * range / 65535);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            const size_t i = (size_t)y * w + x;
            mx[i] = (z[x < w - 1 ? i + 1 : i] - z[x > 0 ? i - 1 : i]) / 2;
            my[i] = (z[y < h - 1 ? i + w : i] - z[y > 0 ? i - w : i]) / 2;
            steep[i] = std::hypot(mx[i], my[i]);
        }
        blur(steep, w, h, 3);
        std::vector<float> broadX = gx, broadY = gy;
        blur(broadX, w, h, 4);
        blur(broadY, w, h, 4);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            const size_t i = (size_t)y * w + x;
            // Where the measured surface is steep, the network is only listened to as far as it agrees which way it leans.
            const float s = steep[i] / 0.08f, flat = 1 / (1 + s * s);
            const float len2 = std::hypot(mx[i], my[i]) * std::hypot(broadX[i], broadY[i]);
            const float agree = len2 > 1e-6f ? std::max(0.f, (mx[i] * broadX[i] + my[i] * broadY[i]) / len2) : 0;
            const float keep = flat + (1 - flat) * agree * agree;
            const float dx = angles * keep * (gx[i] - broadX[i]) + (1 - angles) * gx[i];
            const float dy = angles * keep * (gy[i] - broadY[i]) + (1 - angles) * gy[i];
            gx[i] = dx;
            gy[i] = dy;
            const float vx = -(angles * mx[i] + dx), vy = angles * my[i] + dy, len = std::sqrt(vx * vx + vy * vy + 1);
            uint8_t* p = normals + (size_t)y * strideBytes + (size_t)x * 4;
            p[0] = (uint8_t)std::lround(127.5f + 127.5f * vx / len);
            p[1] = (uint8_t)std::lround(127.5f + 127.5f * vy / len);
            p[2] = (uint8_t)std::lround(127.5f + 127.5f / len);
            p[3] = 255;
        }
        for (float& v : z) v *= angles;
        return z;
    }

    // The average over a square around each spot.
    static void blur(std::vector<float>& a, int w, int h, int r) {
        std::vector<float> t(a.size());
        for (int y = 0; y < h; y++) {
            const float* row = a.data() + (size_t)y * w;
            double s = 0;
            for (int x = -r; x <= r; x++) s += row[std::clamp(x, 0, w - 1)];
            for (int x = 0; x < w; x++) {
                t[(size_t)y * w + x] = (float)(s / (2 * r + 1));
                s += row[std::min(x + r + 1, w - 1)] - row[std::max(x - r, 0)];
            }
        }
        std::vector<double> s(w, 0);
        for (int y = -r; y <= r; y++) for (int x = 0; x < w; x++) s[x] += t[(size_t)std::clamp(y, 0, h - 1) * w + x];
        for (int y = 0; y < h; y++) {
            const size_t add = (size_t)std::min(y + r + 1, h - 1) * w, drop = (size_t)std::max(y - r, 0) * w;
            for (int x = 0; x < w; x++) {
                a[(size_t)y * w + x] = (float)(s[x] / (2 * r + 1));
                s[x] += t[add + x] - t[drop + x];
            }
        }
    }

    static int mirror(int i, int n) {
        if (n < 2) return 0;
        i = std::abs(i) % (2 * n - 2);
        return i < n ? i : 2 * n - 2 - i;
    }

    // The network answers with a slight tilt that depends on the place within a tile, which would show as a grid. It is
    // the same in every tile, so the average answer shows it, and it is taken out again.
    void removeLean() {
        if (whole < 16) return;
        std::vector<float> lean[2];
        for (int c = 0; c < 2; c++) {
            lean[c].resize((size_t)TILE * TILE);
            for (size_t t = 0; t < lean[c].size(); t++) lean[c][t] = total[c][t] / whole - 0.5f;
        }
        for (int i = 0; i < tiles(); i++) {
            const int ox = i % across * STRIDE - PAD, oy = i / across * STRIDE - PAD;
            for (int y = std::max(0, -oy); y < std::min(TILE, h - oy); y++) for (int x = std::max(0, -ox); x < std::min(TILE, w - ox); x++) {
                const size_t q = (size_t)(oy + y) * w + ox + x, t = (size_t)y * TILE + x;
                for (int c = 0; c < 2; c++) out[c][q] -= lean[c][t] * window[t];
            }
        }
    }

    // The seen area made smaller by r pixels on every side, as the network makes an edge of the picture's border.
    std::vector<uint8_t> shrink(int r) const {
        std::vector<uint8_t> a(seen.size()), b(seen.size());
        auto run = [&](const std::vector<uint8_t>& from, std::vector<uint8_t>& to, int lines, int length, size_t next, size_t along) {
            std::vector<int> sum((size_t)length + 1);
            for (int l = 0; l < lines; l++) {
                const size_t start = (size_t)l * next;
                for (int i = 0; i < length; i++) sum[i + 1] = sum[i] + from[start + i * along];
                for (int i = 0; i < length; i++) {
                    const int lo = std::max(0, i - r), hi = std::min(length, i + r + 1);
                    to[start + i * along] = sum[hi] - sum[lo] == hi - lo;
                }
            }
        };
        run(seen, a, h, w, (size_t)w, 1);
        run(a, b, w, h, 1, (size_t)w);
        return b;
    }
};
