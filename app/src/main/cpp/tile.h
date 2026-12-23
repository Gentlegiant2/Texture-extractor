// Builds a texture that repeats without seams, and larger than the scan it comes from, so that repeats are fewer and
// harder to spot. No Android code here, so it can be tested on any computer.
//
// The tile joins up with itself on all sides like the surface of a ring. It is filled with square patches of the scan,
// each chosen to agree with what already surrounds it and joined to it along the path where the two differ least. Marks
// that stand out are not used again and again, or they would give the repeat away. When the scan shows a regular pattern
// (bricks, tiles, tread plate), its lattice is found first, the scan is straightened so that a whole number of periods
// fits the tile, and patches only move by whole periods. What is left of brightness steps at the joins is spread out
// smoothly (a Poisson solve). Broad light and dark are evened out first, or every repeat would show as a blotch.
//
// planTile works on a small copy of the color picture. The plan then builds the full size color, the normal, height and
// roughness maps from the same patches, whatever their resolution.
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <thread>
#include <vector>

struct TilePlan {
    int aw = 0, ah = 0;                 // Size of the small copy the plan was made on
    int tw = 0, th = 0;                 // The tile's size on the plan's grid
    int rw = 0, rh = 0;                 // Size of the straightened source the patches are taken from
    float ox = 0, oy = 0;               // A straightened position (u, v) lies on the small copy at
    float m[4] = {1, 0, 0, 1};          // (ox + m0 u + m1 v, oy + m2 u + m3 v)
    int patch = 0;                      // Size of the patches
    float period = 0;                   // The longer of a regular pattern's two steps
    std::vector<uint16_t> at;           // tw * th * 2: the straightened position each pixel of the tile shows
    std::vector<float> gain;            // rw * rh * 3: evens broad light and color, for gamma coded values
    bool ok() const { return tw > 0 && th > 0; }
};

namespace tiling {

/** Gaussian blur, near enough, by three box blurs. Edges repeat. */
inline void blur(std::vector<float>& a, int w, int h, float sigma, int passes = 3) {
    const int r = std::max(1, (int)std::lround(sigma));
    std::vector<float> line;
    auto pass = [&](int lines, int length, int step, int jump) {
        line.resize(length);
        for (int l = 0; l < lines; l++) {
            float* p = a.data() + (size_t)l * jump;
            for (int i = 0; i < length; i++) line[i] = p[(size_t)i * step];
            auto at = [&](int i) { return line[std::min(std::max(i, 0), length - 1)]; };
            double sum = 0;
            for (int i = -r; i <= r; i++) sum += at(i);
            for (int i = 0; i < length; i++) { p[(size_t)i * step] = (float)(sum / (2 * r + 1)); sum += at(i + r + 1) - at(i - r); }
        }
    };
    for (int k = 0; k < passes; k++) { pass(h, w, 1, w); pass(w, h, w, 1); }
}

/** The largest rectangle without any uncovered (black, and joined to the border) pixels. */
inline void covered(const uint8_t* rgba, int w, int h, size_t stride, int& rx, int& ry, int& rw, int& rh) {
    std::vector<uint8_t> out((size_t)w * h, 0);
    std::vector<int> todo;
    auto visit = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h || out[(size_t)y * w + x]) return;
        const uint8_t* p = rgba + y * stride + x * 4;
        if (std::max(p[0], std::max(p[1], p[2])) > 4) return;
        out[(size_t)y * w + x] = 1;
        todo.push_back(y * w + x);
    };
    for (int x = 0; x < w; x++) { visit(x, 0); visit(x, h - 1); }
    for (int y = 0; y < h; y++) { visit(0, y); visit(w - 1, y); }
    while (!todo.empty()) {
        const int i = todo.back();
        todo.pop_back();
        const int x = i % w, y = i / w;
        visit(x - 1, y); visit(x + 1, y); visit(x, y - 1); visit(x, y + 1);
    }
    // Pixels beside an uncovered one are partly black.
    std::vector<uint8_t> wide = out;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (out[(size_t)y * w + x])
        for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++)
            if (x + i >= 0 && y + j >= 0 && x + i < w && y + j < h) wide[(size_t)(y + j) * w + x + i] = 1;
    std::vector<int> tall(w + 1, 0), stack;
    long best = 0;
    rx = ry = rw = rh = 0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) tall[x] = wide[(size_t)y * w + x] ? 0 : tall[x] + 1;
        stack.clear();
        for (int x = 0; x <= w; x++) {
            while (!stack.empty() && tall[stack.back()] >= tall[x]) {
                const int top = tall[stack.back()];
                stack.pop_back();
                const int left = stack.empty() ? 0 : stack.back() + 1;
                if ((long)top * (x - left) > best) { best = (long)top * (x - left); rx = left; ry = y - top + 1; rw = x - left; rh = top; }
            }
            stack.push_back(x);
        }
    }
}

/**
 * The cheapest connected path down a strip. Each row it may move to a neighbouring column, and it may also run sideways
 * within a row, paying for every pixel it passes. That lets it follow a mortar line, say, instead of cutting a brick.
 * cost(k, i) is for column k of n in row i of rows. Returns the total. With path given, a column per row is filled in,
 * and first and last may fix where it starts and ends.
 */
template <class Cost>
float seam(int n, int rows, Cost cost, std::vector<float>* path = nullptr, int first = -1, int last = -1) {
    std::vector<float> now(n), next(n), c(n);
    std::vector<int8_t> from(path ? (size_t)n * rows : 0);   // -1, 0, 1: from the row above. 2, 3: from the left or right
    for (int k = 0; k < n; k++) now[k] = first < 0 || k == first ? cost(k, 0) : 1e30f;
    for (int i = 1; i < rows; i++) {
        int8_t* mark = path ? &from[(size_t)i * n] : nullptr;
        for (int k = 0; k < n; k++) {
            float best = now[k];
            int step = 0;
            if (k > 0 && now[k - 1] < best) { best = now[k - 1]; step = -1; }
            if (k + 1 < n && now[k + 1] < best) { best = now[k + 1]; step = 1; }
            c[k] = cost(k, i);
            next[k] = best + c[k];
            if (mark) mark[k] = (int8_t)step;
        }
        for (int k = 1; k < n; k++) if (next[k - 1] + c[k] < next[k]) { next[k] = next[k - 1] + c[k]; if (mark) mark[k] = 2; }
        for (int k = n - 2; k >= 0; k--) if (next[k + 1] + c[k] < next[k]) { next[k] = next[k + 1] + c[k]; if (mark) mark[k] = 3; }
        now.swap(next);
    }
    int k = last >= 0 ? last : (int)(std::min_element(now.begin(), now.end()) - now.begin());
    const float total = now[k];
    if (path) {
        path->resize(rows);
        for (int i = rows - 1; i >= 0; i--) {
            (*path)[i] = (float)k;
            if (i == 0) break;
            while (from[(size_t)i * n + k] >= 2) k += from[(size_t)i * n + k] == 2 ? -1 : 1;
            k += from[(size_t)i * n + k];
        }
    }
    return total;
}

/** Runs job(y) for every row, on all cores. */
template <class Job>
void rows(int count, Job job) {
    const int n = std::max(1, std::min(8, (int)std::thread::hardware_concurrency()));
    std::vector<std::thread> team;
    for (int t = 1; t < n; t++) team.emplace_back([=] { for (int y = t; y < count; y += n) job(y); });
    for (int y = 0; y < count; y += n) job(y);
    for (auto& t : team) t.join();
}

/** A value from a small picture at a position given in its pixels. */
inline float sample(const std::vector<float>& a, int w, int h, float x, float y, int step = 1, int c = 0) {
    x = std::min(std::max(x, 0.f), w - 1.f);
    y = std::min(std::max(y, 0.f), h - 1.f);
    const int i = std::min((int)x, w - 2), j = std::min((int)y, h - 2);
    const float u = x - i, v = y - j;
    const float* p = a.data() + ((size_t)j * w + i) * step + c;
    const float* q = p + (size_t)w * step;
    return (p[0] * (1 - u) + p[step] * u) * (1 - v) + (q[0] * (1 - u) + q[step] * u) * v;
}


struct Random {
    uint64_t s;
    uint32_t next() { s = s * 6364136223846793005ull + 1442695040888963407ull; return (uint32_t)(s >> 33); }
    int below(int n) { return n > 1 ? (int)(next() % (uint32_t)n) : 0; }
};

// The lattice of a regular pattern.

inline void fft(std::complex<float>* a, int n, bool back) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j |= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (int len = 2; len <= n; len <<= 1) {
        const float angle = (back ? 2 : -2) * 3.14159265f / len;
        std::vector<std::complex<float>> turn(len / 2);
        for (int k = 0; k < len / 2; k++) turn[k] = {std::cos(angle * k), std::sin(angle * k)};
        for (int i = 0; i < n; i += len) for (int k = 0; k < len / 2; k++) {
            const std::complex<float> u = a[i + k], v = a[i + k + len / 2] * turn[k];
            a[i + k] = u + v;
            a[i + k + len / 2] = u - v;
        }
    }
}

struct Lattice {
    bool found = false;
    float ax = 0, ay = 0, bx = 0, by = 0;   // The two shortest steps that map the pattern onto itself
};

/** Looks for shifts under which the picture matches itself sharply. Grain in one direction does not count. */
inline Lattice findLattice(const std::vector<float>& light, int w, int h) {
    Lattice none;
    const float f = std::max(1.f, std::max(w, h) / 512.f);
    const int sw = (int)(w / f), sh = (int)(h / f);
    if (sw < 48 || sh < 48) return none;
    std::vector<float> a((size_t)sw * sh);
    for (int y = 0; y < sh; y++) for (int x = 0; x < sw; x++)
        a[(size_t)y * sw + x] = sample(light, w, h, (x + 0.5f) * f - 0.5f, (y + 0.5f) * f - 0.5f);
    std::vector<float> low = a;
    blur(low, sw, sh, std::max(sw, sh) / 24.f);
    for (size_t i = 0; i < a.size(); i++) a[i] -= low[i];
    int nx = 1, ny = 1;
    while (nx < sw * 5 / 3 + 2) nx *= 2;
    while (ny < sh * 5 / 3 + 2) ny *= 2;
    std::vector<std::complex<float>> g((size_t)nx * ny);
    for (int y = 0; y < sh; y++) for (int x = 0; x < sw; x++) g[(size_t)y * nx + x] = a[(size_t)y * sw + x];
    auto both = [&](bool back) {
        for (int y = 0; y < ny; y++) fft(g.data() + (size_t)y * nx, nx, back);
        std::vector<std::complex<float>> column(ny);
        for (int x = 0; x < nx; x++) {
            for (int y = 0; y < ny; y++) column[y] = g[(size_t)y * nx + x];
            fft(column.data(), ny, back);
            for (int y = 0; y < ny; y++) g[(size_t)y * nx + x] = column[y];
        }
    };
    both(false);
    for (auto& v : g) v = std::norm(v);
    both(true);
    const float zero = g[0].real() / ((float)sw * sh);
    if (!(zero > 1e-12f)) return none;
    const int mostX = sw * 2 / 3, mostY = sh * 2 / 3;
    auto match = [&](int dx, int dy) {
        if (std::abs(dx) > mostX || std::abs(dy) > mostY) return 0.f;
        return g[(size_t)((dy + ny) % ny) * nx + (dx + nx) % nx].real() / ((float)(sw - std::abs(dx)) * (sh - std::abs(dy))) / zero;
    };
    struct Peak { float x, y, v; };
    std::vector<Peak> peaks;
    for (int dy = 0; dy <= sh / 2; dy++) for (int dx = -sw / 2; dx <= sw / 2; dx++) {
        if (dy == 0 && dx <= 0) continue;
        const float len = std::hypot((float)dx, (float)dy), v = match(dx, dy);
        if (len < 7 || v < 0.2f) continue;
        bool top = true;
        for (int j = -2; j <= 2 && top; j++) for (int i = -2; i <= 2; i++) if ((i || j) && match(dx + i, dy + j) > v) { top = false; break; }
        if (!top) continue;
        // Standing out in every direction. A ridge, as along wood grain, does not.
        const float r = std::min(std::max(len / 4, 3.f), 10.f);
        for (int k = 0; k < 16 && top; k++)
            if (v - match(dx + (int)std::lround(r * std::cos(k * 0.3927f)), dy + (int)std::lround(r * std::sin(k * 0.3927f))) < 0.07f) top = false;
        if (top) peaks.push_back({(float)dx, (float)dy, v});
    }
    if (peaks.empty()) return none;
    float best = 0;
    for (const Peak& p : peaks) best = std::max(best, p.v);
    std::vector<Peak> strong;
    for (const Peak& p : peaks) if (p.v >= std::max(0.22f, 0.6f * best)) strong.push_back(p);
    std::sort(strong.begin(), strong.end(), [](const Peak& a, const Peak& b) { return std::hypot(a.x, a.y) < std::hypot(b.x, b.y); });
    if (strong.empty()) return none;
    Peak first = strong[0], second{0, 0, 0};
    for (const Peak& p : strong)
        if (std::abs(first.x * p.y - first.y * p.x) > 0.35f * std::hypot(first.x, first.y) * std::hypot(p.x, p.y)) { second = p; break; }
    if (second.v <= 0) return none;
    // A lattice also matches at the sum or the difference of its steps.
    auto near = [&](float x, float y) {
        float v = 0;
        for (int j = -2; j <= 2; j++) for (int i = -2; i <= 2; i++) v = std::max(v, match((int)std::lround(x) + i, (int)std::lround(y) + j));
        return v;
    };
    if (std::max(near(first.x + second.x, first.y + second.y), near(first.x - second.x, first.y - second.y)) < 0.15f) return none;
    // To a fraction of a pixel, and then by the match many periods away, which pins the period down far better.
    auto sharpen = [&](Peak& p) {
        auto fine = [&](int x, int y, float& fx, float& fy) {
            auto vertex = [](float a, float b, float c) {
                const float bend = a - 2 * b + c;
                return bend < -1e-9f ? std::min(std::max(0.5f * (a - c) / bend, -0.5f), 0.5f) : 0.f;
            };
            fx = x + vertex(match(x - 1, y), match(x, y), match(x + 1, y));
            fy = y + vertex(match(x, y - 1), match(x, y), match(x, y + 1));
        };
        fine((int)p.x, (int)p.y, p.x, p.y);
        for (int k = 2; k <= 12; k++) {
            const int cx = (int)std::lround(k * p.x), cy = (int)std::lround(k * p.y);
            if (std::abs(cx) > mostX - 3 || std::abs(cy) > mostY - 3) break;
            int bx = cx, by = cy;
            for (int j = -2; j <= 2; j++) for (int i = -2; i <= 2; i++) if (match(cx + i, cy + j) > match(bx, by)) { bx = cx + i; by = cy + j; }
            if (match(bx, by) < 0.15f || std::abs(bx - cx) == 2 || std::abs(by - cy) == 2) break;
            float fx, fy;
            fine(bx, by, fx, fy);
            p.x = fx / k;
            p.y = fy / k;
        }
    };
    sharpen(first);
    sharpen(second);
    return {true, first.x * f, first.y * f, second.x * f, second.y * f};
}

// What stands out.

/** The value most of an evenly spaced part of the list lies below. */
inline float middle(const std::vector<float>& a) {
    std::vector<float> sorted;
    sorted.reserve(a.size() / 4 + 1);
    for (size_t i = 0; i < a.size(); i += 4) sorted.push_back(a[i]);
    std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
    return sorted[sorted.size() / 2];
}

/**
 * 0 to 1 for every pixel of the straightened source: how much of a one off it is. Marks of another color, small specks,
 * places with much more going on than usual and, in a regular pattern, whatever differs from the same spot in the
 * periods around it.
 */
inline std::vector<float> standOut(const std::vector<float>& source, const std::vector<float>& gray, int w, int h, int patch, const Lattice& lattice) {
    const size_t n = (size_t)w * h;
    std::vector<float> odd(n, 0), plane(n), distance(n);
    auto judge = [&](const std::vector<float>& a, float least, float from) {
        const float usual = middle(a) + least;
        for (size_t i = 0; i < n; i++) odd[i] = std::max(odd[i], std::min(std::max((a[i] / usual - from) / 2.5f, 0.f), 1.f));
    };
    std::vector<float> fine[3];
    for (int c = 0; c < 3; c++) {
        for (size_t i = 0; i < n; i++) plane[i] = source[i * 3 + c];
        fine[c] = plane;
        blur(fine[c], w, h, 1, 1);
    }
    // Marks, seen against the whole picture.
    std::fill(distance.begin(), distance.end(), 0.f);
    for (int c = 0; c < 3; c++) {
        for (size_t i = 0; i < n; i++) plane[i] = source[i * 3 + c];
        blur(plane, w, h, std::max(2.f, patch / 20.f));
        const float usual = middle(plane);
        for (size_t i = 0; i < n; i++) distance[i] += std::abs(plane[i] - usual);
    }
    judge(distance, 0.02f, 3.5f);
    // Specks, seen against their surroundings.
    std::fill(distance.begin(), distance.end(), 0.f);
    for (int c = 0; c < 3; c++) {
        plane = fine[c];
        blur(plane, w, h, 5);
        for (size_t i = 0; i < n; i++) distance[i] += std::abs(fine[c][i] - plane[i]);
    }
    judge(distance, 0.02f, 4.f);
    // Busy places.
    std::fill(plane.begin(), plane.end(), 0.f);
    for (int y = 1; y + 1 < h; y++) for (int x = 1; x + 1 < w; x++) {
        const size_t i = (size_t)y * w + x;
        plane[i] = std::abs(gray[i + 1] - gray[i - 1]) + std::abs(gray[i + w] - gray[i - w]);
    }
    blur(plane, w, h, std::max(2.f, patch / 10.f));
    const float usual = middle(plane);
    for (size_t i = 0; i < n; i++) distance[i] = std::abs(plane[i] - usual);
    judge(distance, 0.01f, 3.5f);
    if (!lattice.found) return odd;

    // Against the neighboring periods, one direction of the lattice at a time: something is off if it matches neither the
    // period before nor the one after. Looking at both directions together would miss a line that runs along one of them.
    // The closest of the pixels around there counts, as the pattern is never exact.
    const float step[4][2] = {{lattice.ax, lattice.ay}, {-lattice.ax, -lattice.ay}, {lattice.bx, lattice.by}, {-lattice.bx, -lattice.by}};
    std::vector<float> signedOff(n, 0);   // How much lighter than the same spot elsewhere
    rows(h, [&](int y) {
        for (int x = 0; x < w; x++) {
            float off = 0, lighter = 0;
            for (int pair = 0; pair < 2; pair++) {
                float best = 1e9f, by = 0;
                for (int side = 0; side < 2; side++) {
                    const float* s = step[pair * 2 + side];
                    const int a = (int)std::lround(x + s[0]), b = (int)std::lround(y + s[1]);
                    if (a < 2 || b < 2 || a >= w - 2 || b >= h - 2) continue;
                    for (int j = -2; j <= 2; j++) for (int i = -2; i <= 2; i++) {
                        float d = 0, sum = 0;
                        for (int c = 0; c < 3; c++) {
                            const float e = fine[c][(size_t)y * w + x] - fine[c][(size_t)(b + j) * w + a + i];
                            d += std::abs(e);
                            sum += e / 3;
                        }
                        if (d < best) { best = d; by = sum; }
                    }
                }
                if (best < 1e8f && best > off) { off = best; lighter = by; }
            }
            distance[(size_t)y * w + x] = off;
            signedOff[(size_t)y * w + x] = lighter;
        }
    });
    judge(distance, 0.015f, 3.f);
    // A thin line, such as the gap between two plates, differs too little at any one pixel. All along it, it shows.
    const int half = 16;
    rows(h, [&](int y) {
        for (int x = 0; x < w; x++) {
            float most = 0;
            for (int turn = 0; turn < 14; turn++) {
                const float angle = (turn < 7 ? 0 : 1.5707963f) + (turn % 7 - 3) * 0.052f, dx = std::cos(angle), dy = std::sin(angle);
                float sum = 0;
                int count = 0;
                for (int k = -half; k <= half; k++) {
                    const int a = (int)std::lround(x + k * dx), b = (int)std::lround(y + k * dy);
                    if (a < 0 || b < 0 || a >= w || b >= h) continue;
                    sum += std::min(std::max(signedOff[(size_t)b * w + a], -0.1f), 0.1f);
                    count++;
                }
                if (count > half) most = std::max(most, std::abs(sum / count));
            }
            plane[(size_t)y * w + x] = most;
        }
    });
    judge(plane, 0.006f, 2.5f);
    return odd;
}

// Filling the tile.

/**
 * Covers one offs that made it onto the tile, one blot at a time, with clean source a move away. In a regular pattern the
 * moves are whole periods, and every blot of damage and every stray line goes. Elsewhere only a small speck that is on the
 * tile a second time goes, and only where such specks are few, as they would give the repeat away. now holds the tile's
 * colors.
 */
inline void heal(TilePlan& p, const std::vector<float>& src, const std::vector<float>& odd, const std::vector<float>& now, const Lattice& lattice) {
    const int rw = p.rw, rh = p.rh, tw = p.tw, th = p.th;
    const size_t n = (size_t)tw * th;
    auto wrap = [&](int x, int y) { return (size_t)((y + th) % th) * tw + (x + tw) % tw; };
    // 2: part of a blot. 1: the rim around it, which has to fit what is put in.
    std::vector<uint8_t> part(n, 0);
    for (int y = 0; y < th; y++) for (int x = 0; x < tw; x++) {
        const size_t k = wrap(x, y);
        if (odd[(size_t)p.at[k * 2 + 1] * rw + p.at[k * 2]] < 0.25f) continue;
        for (int j = -3; j <= 3; j++) for (int i = -3; i <= 3; i++) part[wrap(x + i, y + j)] = 2;
    }
    if (!lattice.found) {
        size_t many = 0;
        for (float o : odd) many += o >= 0.25f;
        if (many > odd.size() / 80) return;
    }
    std::vector<uint8_t> seen(lattice.found ? 0 : odd.size(), 0);   // Source pixels of specks that are on the tile
    std::vector<std::pair<int, int>> moves;
    for (int j = -6; j <= 6; j++) for (int i = -6; i <= 6; i++) if (i || j)
        moves.push_back(lattice.found ?
            std::make_pair((int)std::lround(i * lattice.ax + j * lattice.bx), (int)std::lround(i * lattice.ay + j * lattice.by)) :
            std::make_pair(i * 9, j * 9));
    std::sort(moves.begin(), moves.end(), [](const std::pair<int, int>& a, const std::pair<int, int>& b) {
        return a.first * a.first + a.second * a.second < b.first * b.first + b.second * b.second;
    });
    std::vector<uint8_t> done(n, 0);
    std::vector<size_t> blot, rim;
    for (size_t start = 0; start < n; start++) {
        if (part[start] != 2 || done[start]) continue;
        blot.assign(1, start);
        done[start] = 1;
        for (size_t at = 0; at < blot.size(); at++) {
            const int x = (int)(blot[at] % tw), y = (int)(blot[at] / tw);
            for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
                const size_t k = wrap(x + i, y + j);
                if (part[k] == 2 && !done[k]) { done[k] = 1; blot.push_back(k); }
            }
        }
        if (!lattice.found) {
            if (blot.size() > (size_t)p.patch * p.patch / 12) continue;
            bool again = false;
            for (size_t k : blot) {
                const size_t from = (size_t)p.at[k * 2 + 1] * rw + p.at[k * 2];
                if (odd[from] >= 0.25f && seen[from] == 1) again = true;
            }
            if (!again) {
                for (size_t k : blot) seen[(size_t)p.at[k * 2 + 1] * rw + p.at[k * 2]] = 1;
                continue;
            }
        }
        rim.clear();
        for (size_t k : blot) {
            const int x = (int)(k % tw), y = (int)(k / tw);
            for (int j = -4; j <= 4; j += 4) for (int i = -4; i <= 4; i += 4) if (part[wrap(x + i, y + j)] == 0) rim.push_back(wrap(x + i, y + j));
        }
        float low = 1e9f;
        int tried = 0, bx = 0, by = 0;
        for (const auto& move : moves) {
            // Every pixel of the blot has to come from a clean one.
            size_t bad = 0;
            for (size_t k : blot) {
                const int sx = p.at[k * 2] + move.first, sy = p.at[k * 2 + 1] + move.second;
                if (sx < 0 || sy < 0 || sx >= rw || sy >= rh || odd[(size_t)sy * rw + sx] >= 0.25f) if (++bad > blot.size() / 25) break;
            }
            if (bad > blot.size() / 25) continue;
            float sum = 0;
            int count = 0;
            for (size_t k : rim) {
                const int sx = p.at[k * 2] + move.first, sy = p.at[k * 2 + 1] + move.second;
                if (sx < 0 || sy < 0 || sx >= rw || sy >= rh) continue;
                for (int c = 0; c < 3; c++) sum += std::abs(src[((size_t)sy * rw + sx) * 3 + c] - now[k * 3 + c]);
                count++;
            }
            const float score = count ? sum / count : 1;
            if (score < low) { low = score; bx = move.first; by = move.second; }
            if (++tried >= 12) break;
        }
        if (!tried) continue;
        for (size_t k : blot) {
            p.at[k * 2] = (uint16_t)std::min(std::max(p.at[k * 2] + bx, 0), rw - 1);
            p.at[k * 2 + 1] = (uint16_t)std::min(std::max(p.at[k * 2 + 1] + by, 0), rh - 1);
        }
    }
}

/** Chooses the patches. src is the straightened source (rw * rh * 3), odd says how much each of its pixels stands out. */
inline void quilt(TilePlan& p, const std::vector<float>& src, const std::vector<float>& odd, const std::vector<float>& dead,
                  const Lattice& lattice) {
    const int rw = p.rw, rh = p.rh, tw = p.tw, th = p.th, size = p.patch;
    const int overlap = std::max(10, size / 4), step = size - overlap;
    const int nx = std::max(2, (tw + step - 1) / step), ny = std::max(2, (th + step - 1) / step);
    const int maxX = rw - size, maxY = rh - size;
    p.at.assign((size_t)tw * th * 2, 0);
    std::vector<float> now((size_t)tw * th * 3, 0);
    std::vector<uint8_t> filled((size_t)tw * th, 0);
    // How often each part of the source is on the tile already, and how much it stands out, in cells.
    const int cell = 8, cw = (rw + cell - 1) / cell, ch = (rh + cell - 1) / cell;
    std::vector<float> used((size_t)cw * ch, 0), rare((size_t)cw * ch, 0), bare((size_t)cw * ch, 0);
    for (int y = 0; y < rh; y++) for (int x = 0; x < rw; x++) {
        float& most = rare[(size_t)(y / cell) * cw + x / cell];
        most = std::max(most, odd[(size_t)y * rw + x]);
        if (!dead.empty()) bare[(size_t)(y / cell) * cw + x / cell] += dead[(size_t)y * rw + x] / (cell * cell);
    }
    const float fair = (float)tw * th / ((float)rw * rh);   // How often everything would be used if all were used alike
    struct Placed { int x, y, sx, sy; };
    std::vector<Placed> placed;
    double seed = 0;
    for (size_t i = 0; i < src.size(); i += 101) seed += src[i];
    Random random{(uint64_t)(seed * 1000) + 12345};

    for (int j = 0; j < ny; j++) for (int i = 0; i < nx; i++) {
        const int px = (int)((long)i * tw / nx), py = (int)((long)j * th / ny);
        // How far this patch reaches into its neighbors on each side.
        const int left = i ? (int)((long)(i - 1) * tw / nx) + size - px : 0, right = std::max(0, px + size - tw);
        const int top = j ? (int)((long)(j - 1) * th / ny) + size - py : 0, bottom = std::max(0, py + size - th);
        std::vector<float> have((size_t)size * size * 3);
        std::vector<int> list;
        for (int v = 0; v < size; v++) for (int u = 0; u < size; u++) {
            const size_t k = (size_t)((py + v) % th) * tw + (px + u) % tw;
            const int q = v * size + u;
            if (filled[k]) list.push_back(q);
            for (int c = 0; c < 3; c++) have[(size_t)q * 3 + c] = now[k * 3 + c];
        }
        auto error = [&](int sx, int sy, size_t every) {
            float sum = 0;
            int count = 0;
            for (size_t n = every / 2; n < list.size(); n += every, count++) {
                const int q = list[n], u = q % size, v = q / size;
                const float* s = &src[((size_t)(sy + v) * rw + sx + u) * 3];
                const float* h = &have[(size_t)q * 3];
                sum += (s[0] - h[0]) * (s[0] - h[0]) + (s[1] - h[1]) * (s[1] - h[1]) + (s[2] - h[2]) * (s[2] - h[2]);
            }
            return count ? sum / count : 0.f;
        };
        auto penalty = [&](int sx, int sy) {
            float more = 0, again = 0, here = 0, fresh = 0, flat = 0;
            int count = 0;
            for (int cy = sy / cell; cy < std::min(ch, (sy + size) / cell); cy++)
                for (int cx = sx / cell; cx < std::min(cw, (sx + size) / cell); cx++, count++) {
                    const size_t k = (size_t)cy * cw + cx;
                    more += std::max(0.f, used[k] - fair);
                    again += rare[k] * std::min(std::max(used[k] - 2.f, 0.f), 2.f);
                    here += rare[k];
                    flat += bare[k];
                    fresh += used[k] < 0.3f ? 1 : 0;
                }
            // Parts not used yet are welcome, so that the tile has as much variety as the scan.
            float cost = (1 + 0.6f * more / std::max(1, count) + 0.02f * again) * (1 - 0.3f * fresh / std::max(1, count));
            // Damage and stray lines in a regular pattern look wrong anywhere else, so they are left out.
            if (lattice.found) cost *= 1 + 25 * here / std::max(1, count);
            cost *= 1 + 30 * flat / std::max(1, count);
            // The same piece twice close together is the easiest repeat to see.
            for (const Placed& o : placed) {
                int dx = px - o.x, dy = py - o.y;
                if (dx > tw / 2) dx -= tw; else if (dx < -tw / 2) dx += tw;
                if (dy > th / 2) dy -= th; else if (dy < -th / 2) dy += th;
                if (std::abs(dx) >= 2 * size || std::abs(dy) >= 2 * size) continue;
                const int ex = sx - o.sx, ey = sy - o.sy;
                if (std::abs(ex) < size / 2 && std::abs(ey) < size / 2 && (std::abs(ex - dx) > 3 || std::abs(ey - dy) > 3)) cost *= 1.6f;
            }
            return cost;
        };
        const float floor = 0.0003f;
        auto score = [&](int sx, int sy, size_t every) { return (error(sx, sy, every) + floor) * penalty(sx, sy); };

        struct Try { float score; int x, y; };
        std::vector<Try> tries;
        if (lattice.found) {
            // Only whole periods away from here, so the pattern stays in step.
            const float det = lattice.ax * lattice.by - lattice.bx * lattice.ay;
            float lowI = 1e9f, highI = -1e9f, lowJ = 1e9f, highJ = -1e9f;
            for (int k = 0; k < 4; k++) {
                const float x = (float)((k & 1 ? maxX : 0) - px), y = (float)((k & 2 ? maxY : 0) - py);
                const float a = (x * lattice.by - lattice.bx * y) / det, b = (lattice.ax * y - x * lattice.ay) / det;
                lowI = std::min(lowI, a); highI = std::max(highI, a); lowJ = std::min(lowJ, b); highJ = std::max(highJ, b);
            }
            for (int b = (int)std::floor(lowJ); b <= (int)std::ceil(highJ); b++)
                for (int a = (int)std::floor(lowI); a <= (int)std::ceil(highI); a++) {
                    const int sx = (int)std::lround(px + a * lattice.ax + b * lattice.bx), sy = (int)std::lround(py + a * lattice.ay + b * lattice.by);
                    if (sx >= 0 && sy >= 0 && sx <= maxX && sy <= maxY) tries.push_back({0, sx, sy});
                }
            while (tries.size() > 3000) { tries[random.below((int)tries.size())] = tries.back(); tries.pop_back(); }
        }
        if (tries.size() < 3) for (int k = 0; k < 2500; k++) tries.push_back({0, random.below(maxX + 1), random.below(maxY + 1)});
        const size_t rough = std::max<size_t>(1, list.size() / 350), finer = std::max<size_t>(1, list.size() / 2500);
        const int lanes = std::max(1, std::min(8, (int)std::thread::hardware_concurrency()));
        rows(lanes, [&](int lane) {
            for (size_t n = lane; n < tries.size(); n += lanes) {
                Try& t = tries[n];
                t.score = score(t.x, t.y, rough);
                // The first patch has nothing to agree with. An ordinary piece is the best start.
                if (list.empty()) for (int cy = t.y / cell; cy < std::min(ch, (t.y + size) / cell); cy++)
                    for (int cx = t.x / cell; cx < std::min(cw, (t.x + size) / cell); cx++) t.score += floor * rare[(size_t)cy * cw + cx];
            }
        });
        const auto lower = [](const Try& a, const Try& b) { return a.score < b.score; };
        const size_t keep = std::min<size_t>(48, tries.size());
        std::partial_sort(tries.begin(), tries.begin() + keep, tries.end(), lower);
        tries.resize(keep);
        if (!list.empty()) {
            for (Try& t : tries) t.score = score(t.x, t.y, finer);
            std::sort(tries.begin(), tries.end(), lower);
            // Small moves from the best, which also takes up what the lattice is off by.
            const size_t few = std::min<size_t>(6, tries.size());
            for (size_t n = 0; n < few; n++) {
                Try best = tries[n];
                for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) {
                    const int sx = best.x + dx, sy = best.y + dy;
                    if ((!dx && !dy) || sx < 0 || sy < 0 || sx > maxX || sy > maxY) continue;
                    const float s = score(sx, sy, finer);
                    if (s < tries[n].score) tries[n] = {s, sx, sy};
                }
            }
        }
        std::sort(tries.begin(), tries.end(), lower);
        size_t good = 1;
        while (good < tries.size() && tries[good].score <= tries[0].score * 1.12f) good++;
        const Try pick = tries[random.below((int)good)];

        // Join it to what is there along the paths where the two differ least.
        std::vector<float> differ((size_t)size * size, 0);
        for (int q : list) {
            const float* s = &src[((size_t)(pick.y + q / size) * rw + pick.x + q % size) * 3];
            const float* h = &have[(size_t)q * 3];
            differ[q] = (s[0] - h[0]) * (s[0] - h[0]) + (s[1] - h[1]) * (s[1] - h[1]) + (s[2] - h[2]) * (s[2] - h[2]) + 1e-6f;
        }
        std::vector<float> l, r, t, b;
        if (left > 1) seam(left, size, [&](int k, int v) { return differ[(size_t)v * size + k]; }, &l);
        if (right > 1) seam(right, size, [&](int k, int v) { return differ[(size_t)v * size + size - right + k]; }, &r);
        if (top > 1) seam(top, size, [&](int k, int u) { return differ[(size_t)k * size + u]; }, &t);
        if (bottom > 1) seam(bottom, size, [&](int k, int u) { return differ[(size_t)(size - bottom + k) * size + u]; }, &b);
        for (int v = 0; v < size; v++) for (int u = 0; u < size; u++) {
            const size_t k = (size_t)((py + v) % th) * tw + (px + u) % tw;
            if (filled[k]) {
                if (!l.empty() && u < l[v]) continue;
                if (!r.empty() && u > size - right + r[v]) continue;
                if (!t.empty() && v < t[u]) continue;
                if (!b.empty() && v > size - bottom + b[u]) continue;
            }
            const int sx = pick.x + u, sy = pick.y + v;
            filled[k] = 1;
            p.at[k * 2] = (uint16_t)sx;
            p.at[k * 2 + 1] = (uint16_t)sy;
            for (int c = 0; c < 3; c++) now[k * 3 + c] = src[((size_t)sy * rw + sx) * 3 + c];
            used[(size_t)(sy / cell) * cw + sx / cell] += 1.f / (cell * cell);
        }
        placed.push_back({px, py, pick.x, pick.y});
    }
    heal(p, src, odd, now, lattice);
}

// Spreading out what is left of steps at the joins.

/** Red-black Gauss-Seidel for (4 + lambda) c - its four neighbors = b on a picture that wraps around. */
inline void relax(float* c, const float* b, int w, int h, float lambda, int sweeps) {
    const float k = 1 / (4 + lambda);
    for (int s = 0; s < sweeps * 2; s++) for (int y = 0; y < h; y++) {
        float* row = c + (size_t)y * w;
        const float *up = c + (size_t)(y ? y - 1 : h - 1) * w, *down = c + (size_t)(y + 1 < h ? y + 1 : 0) * w, *rhs = b + (size_t)y * w;
        for (int x = (y + s) & 1; x < w; x += 2) row[x] = (rhs[x] + up[x] + down[x] + row[x ? x - 1 : w - 1] + row[x + 1 < w ? x + 1 : 0]) * k;
    }
}

/** One multigrid V cycle on it. */
inline void cycle(std::vector<float>& c, const std::vector<float>& b, int w, int h, float lambda) {
    if (w < 16 || h < 16 || (w & 1) || (h & 1)) { relax(c.data(), b.data(), w, h, lambda, 60); return; }
    relax(c.data(), b.data(), w, h, lambda, 2);
    const int hw = w / 2, hh = h / 2;
    std::vector<float> coarse((size_t)hw * hh, 0), rest((size_t)hw * hh, 0);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const size_t i = (size_t)y * w + x;
        const float around = c[(size_t)(y ? y - 1 : h - 1) * w + x] + c[(size_t)(y + 1 < h ? y + 1 : 0) * w + x] +
            c[(size_t)y * w + (x ? x - 1 : w - 1)] + c[(size_t)y * w + (x + 1 < w ? x + 1 : 0)];
        rest[(size_t)(y / 2) * hw + x / 2] += b[i] - (4 + lambda) * c[i] + around;
    }
    cycle(coarse, rest, hw, hh, 4 * lambda);
    for (int y = 0; y < h; y++) {
        const int j = y / 2, j2 = (j + (y & 1 ? 1 : hh - 1)) % hh;
        for (int x = 0; x < w; x++) {
            const int i = x / 2, i2 = (i + (x & 1 ? 1 : hw - 1)) % hw;
            c[(size_t)y * w + x] += 0.5625f * coarse[(size_t)j * hw + i] + 0.1875f * (coarse[(size_t)j * hw + i2] + coarse[(size_t)j2 * hw + i]) +
                0.0625f * coarse[(size_t)j2 * hw + i2];
        }
    }
    relax(c.data(), b.data(), w, h, lambda, 2);
}

} // namespace tiling

/**
 * rgba is a small copy of the color picture, around 768 pixels on its long side. The tile is about grow times as wide and
 * as tall as the part of the picture it is made from. normals, if given, is a copy of the normal map at the same size:
 * where it has next to no relief while the rest has, nothing was measured, and patches avoid the place.
 */
inline TilePlan planTile(const uint8_t* rgba, int aw, int ah, size_t stride, float grow = 2, const uint8_t* normals = nullptr,
                         size_t nstride = 0) {
    using namespace tiling;
    TilePlan plan;
    plan.aw = aw;
    plan.ah = ah;
    int rx, ry, w, h;
    covered(rgba, aw, ah, stride, rx, ry, w, h);
    if (w < 64 || h < 64) return plan;
    const size_t n = (size_t)w * h;

    // Even out light and dark that is broader than the details.
    std::vector<float> lin[3], wide[3];
    float decode[256];
    for (int i = 0; i < 256; i++) decode[i] = std::pow(i / 255.f, 2.2f);
    double mean[3] = {0, 0, 0};
    for (int c = 0; c < 3; c++) {
        lin[c].resize(n);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) lin[c][(size_t)y * w + x] = decode[rgba[(ry + y) * stride + (rx + x) * 4 + c]];
        wide[c] = lin[c];
        blur(wide[c], w, h, std::max(w, h) / 10.f);
        for (size_t i = 0; i < n; i++) mean[c] += lin[c][i] / (double)n;
    }
    const double meanLight = 0.2126 * mean[0] + 0.7152 * mean[1] + 0.0722 * mean[2];
    std::vector<float> even(n * 3), color(n * 3), light(n);
    for (size_t i = 0; i < n; i++) {
        const float level = 0.2126f * wide[0][i] + 0.7152f * wide[1][i] + 0.0722f * wide[2][i];
        for (int c = 0; c < 3; c++) {
            const float g = std::sqrt((float)((mean[c] + 0.002) / (wide[c][i] + 0.002) * (meanLight + 0.002) / (level + 0.002)));
            even[i * 3 + c] = std::pow(std::min(std::max(g, 0.6f), 1.6f), 1 / 2.2f);
            color[i * 3 + c] = std::min(1.f, std::pow(lin[c][i], 1 / 2.2f) * even[i * 3 + c]);
        }
        light[i] = 0.3f * color[i * 3] + 0.6f * color[i * 3 + 1] + 0.1f * color[i * 3 + 2];
    }

    // A regular pattern: straighten it, so that the tile's sides are whole periods of it.
    Lattice lattice = findLattice(light, w, h);
    int tw = 0, th = 0;
    float m[4] = {1, 0, 0, 1};
    if (lattice.found) {
        const float det = lattice.ax * lattice.by - lattice.bx * lattice.ay;
        auto closest = [&](float wantX, float wantY, float& outX, float& outY) {
            const float a = (wantX * lattice.by - lattice.bx * wantY) / det, b = (lattice.ax * wantY - wantX * lattice.ay) / det;
            float low = 1e9f;
            for (int j = -3; j <= 3; j++) for (int i = -3; i <= 3; i++) {
                const int p = (int)std::lround(a) + i, q = (int)std::lround(b) + j;
                const float x = p * lattice.ax + q * lattice.bx, y = p * lattice.ay + q * lattice.by;
                const float along = wantX > 0 ? x : y, across = wantX > 0 ? y : x, want = wantX + wantY;
                if (along < 0.75f * want) continue;
                const float cost = 6 * std::abs(across) / want + std::abs(along - want) / want;
                if (cost < low) { low = cost; outX = x; outY = y; }
            }
            return low < 1e9f;
        };
        float ux = 0, uy = 0, vx = 0, vy = 0;
        if (closest(grow * w, 0, ux, uy) && closest(0, grow * h, vx, vy) && std::abs(uy) < 0.25f * ux && std::abs(vx) < 0.25f * vy) {
            tw = std::max(64, (int)std::lround(ux / 16) * 16);
            th = std::max(64, (int)std::lround(vy / 16) * 16);
            m[0] = ux / tw; m[1] = vx / th; m[2] = uy / tw; m[3] = vy / th;
        } else lattice.found = false;
    }
    if (!lattice.found) {
        tw = std::max(64, (int)std::lround(grow * w / 16) * 16);
        th = std::max(64, (int)std::lround(grow * h / 16) * 16);
    }

    // The largest straightened rectangle that stays inside the picture.
    float rw = (float)w, rh = (float)h, lowX = 0, lowY = 0;
    for (;; rw *= 0.99f, rh *= 0.99f) {
        float highX = 0, highY = 0;
        lowX = lowY = 0;
        for (int k = 1; k < 4; k++) {
            const float x = m[0] * (k & 1 ? rw - 1 : 0) + m[1] * (k & 2 ? rh - 1 : 0), y = m[2] * (k & 1 ? rw - 1 : 0) + m[3] * (k & 2 ? rh - 1 : 0);
            lowX = std::min(lowX, x); highX = std::max(highX, x); lowY = std::min(lowY, y); highY = std::max(highY, y);
        }
        if (highX - lowX <= w - 1 && highY - lowY <= h - 1) break;
    }
    plan.rw = (int)rw;
    plan.rh = (int)rh;
    if (plan.rw < 56 || plan.rh < 56) return plan;
    plan.ox = rx - lowX;
    plan.oy = ry - lowY;
    for (int k = 0; k < 4; k++) plan.m[k] = m[k];

    const size_t s = (size_t)plan.rw * plan.rh;
    std::vector<float> source(s * 3), gray(s);
    plan.gain.resize(s * 3);
    for (int y = 0; y < plan.rh; y++) for (int x = 0; x < plan.rw; x++) {
        const float qx = m[0] * x + m[1] * y - lowX, qy = m[2] * x + m[3] * y - lowY;
        const size_t i = (size_t)y * plan.rw + x;
        for (int c = 0; c < 3; c++) {
            source[i * 3 + c] = sample(color, w, h, qx, qy, 3, c);
            plan.gain[i * 3 + c] = sample(even, w, h, qx, qy, 3, c);
        }
        gray[i] = 0.3f * source[i * 3] + 0.6f * source[i * 3 + 1] + 0.1f * source[i * 3 + 2];
    }

    // The straightened lattice. Its steps add up to the tile's sides.
    if (lattice.found) {
        const float det = m[0] * m[3] - m[1] * m[2];
        auto back = [&](float& x, float& y) {
            const float a = (m[3] * x - m[1] * y) / det, b = (m[0] * y - m[2] * x) / det;
            x = a; y = b;
        };
        back(lattice.ax, lattice.ay);
        back(lattice.bx, lattice.by);
    }
    if (lattice.found) plan.period = std::max(std::hypot(lattice.ax, lattice.ay), std::hypot(lattice.bx, lattice.by));

    const int short_side = std::min(plan.rw, plan.rh);
    int patch = std::min(std::max(short_side / 4, 40), 144);
    if (lattice.found) patch = std::max(patch, (int)(2.5f * std::max(std::hypot(lattice.ax, lattice.ay), std::hypot(lattice.bx, lattice.by))));
    plan.patch = std::min({patch, short_side * 2 / 3, tw / 2, th / 2});

    std::vector<float> odd = standOut(source, gray, plan.rw, plan.rh, plan.patch, lattice), dead;
    if (normals) {
        dead.assign(s, 0);
        auto lean = [&](int x, int y, int c) { return (float)normals[std::min(std::max(y, 0), ah - 1) * nstride + (size_t)std::min(std::max(x, 0), aw - 1) * 4 + c]; };
        for (int y = 0; y < plan.rh; y++) for (int x = 0; x < plan.rw; x++) {
            const int a = (int)std::lround(plan.ox + m[0] * x + m[1] * y), b = (int)std::lround(plan.oy + m[2] * x + m[3] * y);
            float d = 0;
            for (int c = 0; c < 2; c++) d += std::abs(lean(a + 1, b, c) - lean(a - 1, b, c)) + std::abs(lean(a, b + 1, c) - lean(a, b - 1, c));
            dead[(size_t)y * plan.rw + x] = d;
        }
        blur(dead, plan.rw, plan.rh, std::max(3.f, plan.patch / 16.f));
        const float usual = middle(dead);
        // A map that is smooth all over has nothing to tell.
        for (size_t i = 0; i < s; i++) dead[i] = usual > 3 && dead[i] < 0.3f * usual ? 1.f : 0.f;
        if (lattice.found) for (size_t i = 0; i < s; i++) odd[i] = std::max(odd[i], dead[i]);
    }

    plan.tw = tw;
    plan.th = th;
    quilt(plan, source, odd, dead, lattice);
    return plan;
}

/** The tile's size when made from a picture of this size. */
inline void tileSize(const TilePlan& p, int sw, int sh, int& ow, int& oh) {
    ow = std::max(1, (int)std::lround(p.tw * (double)sw / p.aw));
    oh = std::max(1, (int)std::lround(p.th * (double)sh / p.ah));
}

namespace tiling {
/** Cubic interpolation of up to three numbers, so that moving by parts of a pixel does not soften the picture. */
template <class Read>
void between(Read& read, int sw, int sh, float x, float y, float* v) {
    const int i = (int)std::floor(x), j = (int)std::floor(y);
    const float s = x - i, t = y - j;
    auto get = [&](int a, int b, float* out) { read(std::min(std::max(a, 0), sw - 1), std::min(std::max(b, 0), sh - 1), out); };
    if (s < 0.02f && t < 0.02f) { get(i, j, v); return; }
    auto weights = [](float t, float* k) {
        k[0] = ((-0.5f * t + 1) * t - 0.5f) * t;
        k[1] = (1.5f * t - 2.5f) * t * t + 1;
        k[2] = ((-1.5f * t + 2) * t + 0.5f) * t;
        k[3] = (0.5f * t - 0.5f) * t * t;
    };
    float kx[4], ky[4];
    weights(s, kx);
    weights(t, ky);
    float sum[3] = {0, 0, 0};
    for (int b = 0; b < 4; b++) {
        if (std::abs(ky[b]) < 1e-3f) continue;
        for (int a = 0; a < 4; a++) {
            const float k = kx[a] * ky[b];
            if (std::abs(k) < 1e-3f) continue;
            float q[3] = {0, 0, 0};
            get(i - 1 + a, j - 1 + b, q);
            for (int c = 0; c < 3; c++) sum[c] += k * q[c];
        }
    }
    for (int c = 0; c < 3; c++) v[c] = sum[c];
}


/**
 * Builds one picture from the plan's patches. read(x, y, v) gets up to three numbers (n of them) from a pixel of the
 * source picture, fix(u, w, v) corrects them for that straightened position and write(x, y, v) stores them in the tile.
 */
template <class Read, class Fix, class Write>
void build(const TilePlan& p, int sw, int sh, int n, Read read, Fix fix, Write write) {
    int ow, oh;
    tileSize(p, sw, sh, ow, oh);
    const float kx = (float)sw / p.aw, ky = (float)sh / p.ah;
    const int rw = p.rw, rh = p.rh, tw = p.tw, th = p.th;
    auto placeX = [&](float u, float w) { return (p.ox + p.m[0] * u + p.m[1] * w + 0.5f) * kx - 0.5f; };
    auto placeY = [&](float u, float w) { return (p.oy + p.m[2] * u + p.m[3] * w + 0.5f) * ky - 0.5f; };

    // The source at the plan's size, to measure the steps at the joins on.
    std::vector<float> small((size_t)rw * rh * n);
    rows(rh, [&](int w) {
        for (int u = 0; u < rw; u++) {
            float sum[3] = {0, 0, 0};
            for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
                const float a = u + i / 3.f, b = w + j / 3.f;
                float v[3] = {0, 0, 0};
                read(std::min(std::max((int)std::lround(placeX(a, b)), 0), sw - 1), std::min(std::max((int)std::lround(placeY(a, b)), 0), sh - 1), v);
                for (int c = 0; c < n; c++) sum[c] += v[c] / 9;
            }
            fix((float)u, (float)w, sum);
            for (int c = 0; c < n; c++) small[((size_t)w * rw + u) * n + c] = sum[c];
        }
    });

    // Where two patches meet, each pixel should differ from the next as it does within them. What it takes is c.
    std::vector<std::vector<float>> extra(n, std::vector<float>((size_t)tw * th, 0)), want = extra;
    auto value = [&](int u, int w, int c) { return small[((size_t)std::min(std::max(w, 0), rh - 1) * rw + std::min(std::max(u, 0), rw - 1)) * n + c]; };
    for (int y = 0; y < th; y++) for (int x = 0; x < tw; x++) for (int e = 0; e < 2; e++) {
        const size_t k = (size_t)y * tw + x, q = (size_t)((y + e) % th) * tw + (x + 1 - e) % tw;
        const int su = p.at[k * 2], sv = p.at[k * 2 + 1], tu = p.at[q * 2], tv = p.at[q * 2 + 1], ex = 1 - e, ey = e;
        if (tu == su + ex && tv == sv + ey) continue;
        for (int c = 0; c < n; c++) {
            const float d = 0.5f * (value(su + ex, sv + ey, c) - value(su, sv, c) + value(tu, tv, c) - value(tu - ex, tv - ey, c)) -
                (value(tu, tv, c) - value(su, sv, c));
            want[c][q] += d;
            want[c][k] -= d;
        }
    }
    const float reach = std::max(8, p.patch / 2);
    rows(n, [&](int c) { for (int k = 0; k < 6; k++) cycle(extra[c], want[c], tw, th, 1 / (reach * reach)); });

    rows(oh, [&](int y) {
        const float ty = (y + 0.5f) * th / oh - 0.5f;
        const int j = (int)std::floor(ty);
        const float fy = ty - j;
        for (int x = 0; x < ow; x++) {
            const float tx = (x + 0.5f) * tw / ow - 0.5f;
            const int i = (int)std::floor(tx);
            const float fx = tx - i;
            float u[4], w[4], share[4], out[3] = {0, 0, 0};
            size_t index[4];
            int looks = 0;
            for (int k = 0; k < 4; k++) {
                const int a = i + (k & 1), b = j + (k >> 1);
                index[k] = (size_t)((b + th) % th) * tw + (a + tw) % tw;
                const float weight = (k & 1 ? fx : 1 - fx) * (k >> 1 ? fy : 1 - fy);
                const float su = p.at[index[k] * 2] + (tx - a), sv = p.at[index[k] * 2 + 1] + (ty - b);
                for (int c = 0; c < n; c++) out[c] += weight * extra[c][index[k]];
                // Neighbors showing the same patch need one look only.
                int l = 0;
                while (l < looks && (std::abs(u[l] - su) > 0.01f || std::abs(w[l] - sv) > 0.01f)) l++;
                if (l == looks) { u[l] = su; w[l] = sv; share[l] = 0; looks++; }
                share[l] += weight;
            }
            for (int l = 0; l < looks; l++) {
                if (share[l] < 0.001f) continue;
                float v[3] = {0, 0, 0};
                between(read, sw, sh, placeX(u[l], w[l]), placeY(u[l], w[l]), v);
                fix(u[l], w[l], v);
                for (int c = 0; c < n; c++) out[c] += share[l] * v[c];
            }
            write(x, y, out);
        }
    });
}

/** How far around a place its level is judged. A regular pattern's periods have to fit, or they would be flattened. */
inline float levelRadius(const TilePlan& p) { return p.period > 0 ? p.period : p.patch / 3.f; }

/** How far a map's broad level lies from its average, on the straightened source's grid. */
template <class Value>
std::vector<float> drift(const TilePlan& p, int sw, int sh, float radius, Value value) {
    std::vector<float> a((size_t)p.rw * p.rh);
    const float kx = (float)sw / p.aw, ky = (float)sh / p.ah;
    for (int w = 0; w < p.rh; w++) for (int u = 0; u < p.rw; u++) {
        // The average of a few samples spread over the pixel.
        float sum = 0;
        for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
            const float a0 = u + i / 3.f, b0 = w + j / 3.f;
            const int x = (int)std::lround((p.ox + p.m[0] * a0 + p.m[1] * b0 + 0.5f) * kx - 0.5f);
            const int y = (int)std::lround((p.oy + p.m[2] * a0 + p.m[3] * b0 + 0.5f) * ky - 0.5f);
            sum += value(std::min(std::max(x, 0), sw - 1), std::min(std::max(y, 0), sh - 1));
        }
        a[(size_t)w * p.rw + u] = sum / 9;
    }
    double mean = 0;
    for (float v : a) mean += v / (double)a.size();
    blur(a, p.rw, p.rh, radius);
    for (float& v : a) v -= (float)mean;
    return a;
}

} // namespace tiling

/** The color picture, RGBA, with broad light and dark evened out. out is as large as tileSize says. */
inline void tileColor(const TilePlan& p, const uint8_t* src, int sw, int sh, size_t sstride, uint8_t* out, size_t ostride) {
    tiling::build(p, sw, sh, 3,
        [&](int x, int y, float* v) {
            const uint8_t* q = src + y * sstride + (size_t)x * 4;
            for (int c = 0; c < 3; c++) v[c] = q[c] * (1 / 255.f);
        },
        [&](float u, float w, float* v) {
            for (int c = 0; c < 3; c++) v[c] *= tiling::sample(p.gain, p.rw, p.rh, u, w, 3, c);
        },
        [&](int x, int y, const float* v) {
            uint8_t* q = out + y * ostride + (size_t)x * 4;
            for (int c = 0; c < 3; c++) q[c] = (uint8_t)(std::min(std::max(v[c], 0.f), 1.f) * 255 + 0.5f);
            q[3] = 255;
        });
}

/** A normal map: turned as far as the picture was straightened, blended, and brought back to length one. */
inline void tileNormals(const TilePlan& p, const uint8_t* src, int sw, int sh, size_t sstride, uint8_t* out, size_t ostride) {
    // The turn that the straightening makes, from the inverse of its matrix.
    const float turn = std::atan2(-p.m[2] + p.m[1], p.m[3] + p.m[0]), cs = std::cos(turn), sn = std::sin(turn);
    // A patch that leans as a whole would stand out from its neighbors in any light.
    std::vector<float> lean[2];
    for (int c = 0; c < 2; c++) {
        lean[c] = tiling::drift(p, sw, sh, tiling::levelRadius(p), [&](int x, int y) { return src[y * sstride + (size_t)x * 4 + c] / 127.5f - 1; });
        double mean = 0;   // drift() takes the average out of what it returns, and here the lean as a whole goes too.
        for (int w = 0; w < p.rh; w++) for (int u = 0; u < p.rw; u++) {
            const int x = std::min(std::max((int)std::lround((p.ox + p.m[0] * u + p.m[1] * w + 0.5f) * sw / p.aw - 0.5f), 0), sw - 1);
            const int y = std::min(std::max((int)std::lround((p.oy + p.m[2] * u + p.m[3] * w + 0.5f) * sh / p.ah - 0.5f), 0), sh - 1);
            mean += (src[y * sstride + (size_t)x * 4 + c] / 127.5f - 1) / ((double)p.rw * p.rh);
        }
        for (float& v : lean[c]) v += (float)mean;
    }
    tiling::build(p, sw, sh, 3,
        [&](int x, int y, float* v) {
            const uint8_t* q = src + y * sstride + (size_t)x * 4;
            for (int c = 0; c < 3; c++) v[c] = q[c] / 127.5f - 1;
        },
        [&](float u, float w, float* v) {
            const float x = v[0] - tiling::sample(lean[0], p.rw, p.rh, u, w), y = v[1] - tiling::sample(lean[1], p.rw, p.rh, u, w);
            v[0] = cs * x + sn * y;
            v[1] = -sn * x + cs * y;
        },
        [&](int x, int y, const float* v) {
            uint8_t* q = out + y * ostride + (size_t)x * 4;
            const float len = std::max(1e-6f, std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
            for (int c = 0; c < 3; c++) q[c] = (uint8_t)std::lround(std::min(std::max((v[c] / len + 1) * 127.5f, 0.f), 255.f));
            q[3] = 255;
        });
}

/** A gray map stored as RGBA, such as roughness, with its broad drift removed. */
inline void tileGray(const TilePlan& p, const uint8_t* src, int sw, int sh, size_t sstride, uint8_t* out, size_t ostride) {
    const auto off = tiling::drift(p, sw, sh, std::max(p.rw, p.rh) / 8.f, [&](int x, int y) { return (float)src[y * sstride + (size_t)x * 4]; });
    tiling::build(p, sw, sh, 1,
        [&](int x, int y, float* v) { v[0] = src[y * sstride + (size_t)x * 4]; },
        [&](float u, float w, float* v) { v[0] -= tiling::sample(off, p.rw, p.rh, u, w); },
        [&](int x, int y, const float* v) {
            uint8_t* q = out + y * ostride + (size_t)x * 4;
            q[0] = q[1] = q[2] = (uint8_t)std::lround(std::min(std::max(v[0], 0.f), 255.f));
            q[3] = 255;
        });
}

/** The 16 bit height map, with broad slopes and bumps removed so that every patch lies level with the others. */
inline void tileHeight(const TilePlan& p, const uint16_t* src, int sw, int sh, uint16_t* out) {
    int ow, oh;
    tileSize(p, sw, sh, ow, oh);
    const auto off = tiling::drift(p, sw, sh, tiling::levelRadius(p), [&](int x, int y) { return (float)src[(size_t)y * sw + x]; });
    std::vector<float> level((size_t)ow * oh);
    tiling::build(p, sw, sh, 1,
        [&](int x, int y, float* v) { v[0] = src[(size_t)y * sw + x]; },
        [&](float u, float w, float* v) { v[0] -= tiling::sample(off, p.rw, p.rh, u, w); },
        [&](int x, int y, const float* v) { level[(size_t)y * ow + x] = v[0]; });
    // Without its broad level a bump may reach past the ends of 16 bits. Move everything rather than flatten it.
    const auto ends = std::minmax_element(level.begin(), level.end());
    const float move = *ends.first < 0 ? -*ends.first : *ends.second > 65535 ? std::max(65535 - *ends.second, -*ends.first) : 0;
    for (size_t i = 0; i < level.size(); i++) out[i] = (uint16_t)std::lround(std::min(std::max(level[i] + move, 0.f), 65535.f));
}
