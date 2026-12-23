// Cuts a seamlessly tiling piece out of a texture. No Android code here, so it can be tested on any computer.
//
// The tile is a little smaller than the texture. Past its right edge the texture goes on, and that continuation is laid
// over the left side of the tile, so the right edge runs straight into the left one. The two are joined along a winding
// seam through the places where they already look alike, and the same is done from bottom to top. Its size and place are
// chosen so that opposite sides match well, which lines up bricks and other repeating shapes. The continuation may also
// sit a little higher or lower (and the one below a little left or right), so that a slightly crooked pattern still
// meets itself. Broad light and dark are evened out first, or every repeat would show as a blotch.
//
// planTile works on a small copy of the color picture. The plan then cuts the full size color, the normal, height and
// roughness maps the same way, whatever their resolution.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

struct TilePlan {
    int aw = 0, ah = 0;                 // Size of the small copy the plan was made on
    int x0 = 0, y0 = 0;                 // Where the tile starts, in the small copy's pixels
    float w = 0, h = 0;                 // Its size
    int ox = 0, oy = 0;                 // How far into the tile the other side's continuation reaches
    float dy = 0;                       // How much lower the right continuation lies, for a crooked pattern
    float dx = 0;                       // How much further right the bottom continuation lies
    float feather = 2;                  // Width of the soft edge along a seam
    std::vector<float> sx;              // For rows 0 .. h+oy of the tile: where the left seam runs
    std::vector<float> sy;              // For columns 0 .. w of the tile: where the top seam runs
    std::vector<float> gain;            // aw * ah * 3, for linear color
    bool ok() const { return w > 0 && h > 0; }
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

/** A small picture as what gets compared: its color and how the brightness changes. */
struct Look {
    int w = 0, h = 0;
    std::vector<float> c;   // w * h * 5: red, green, blue, step to the right, step down
    Look(int w, int h) : w(w), h(h), c((size_t)w * h * 5, 0) {}
    float* at(int x, int y) { return c.data() + ((size_t)y * w + x) * 5; }
    const float* at(int x, int y) const { return c.data() + ((size_t)y * w + x) * 5; }
    /** Between pixels. With wrap the picture repeats sideways. */
    void sample(float x, float y, float* v, bool wrap = false) const {
        if (wrap) x -= w * std::floor(x / w);
        else x = std::min(std::max(x, 0.f), w - 1.f);
        y = std::min(std::max(y, 0.f), h - 1.f);
        const int i = (int)x, j = (int)y, i2 = i + 1 < w ? i + 1 : wrap ? 0 : i, j2 = std::min(j + 1, h - 1);
        const float s = x - i, t = y - j;
        const float *a = at(i % w, j), *b = at(i2, j), *p = at(i % w, j2), *q = at(i2, j2);
        for (int k = 0; k < 5; k++) v[k] = (a[k] * (1 - s) + b[k] * s) * (1 - t) + (p[k] * (1 - s) + q[k] * s) * t;
    }
    /** Grain that differs from place to place anyway must not hide differences in color, so it is smoothed away. */
    void smooth() {
        std::vector<float> plane((size_t)w * h);
        for (int k = 0; k < 5; k++) {
            for (size_t i = 0; i < plane.size(); i++) plane[i] = c[i * 5 + k];
            blur(plane, w, h, 1, 1);
            for (size_t i = 0; i < plane.size(); i++) c[i * 5 + k] = plane[i];
        }
    }
    void steps() {
        auto light = [&](int x, int y) {
            const float* p = at(std::min(std::max(x, 0), w - 1), std::min(std::max(y, 0), h - 1));
            return 0.3f * p[0] + 0.6f * p[1] + 0.1f * p[2];
        };
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            at(x, y)[3] = light(x + 1, y) - light(x - 1, y);
            at(x, y)[4] = light(x, y + 1) - light(x, y - 1);
        }
    }
};

inline float differ(const float* a, const float* b) {
    float s = 0;
    for (int k = 0; k < 5; k++) s += (a[k] - b[k]) * (a[k] - b[k]);
    return s;
}

/** Where a tile starts and how long it is in one direction, and how far its continuation is moved sideways. */
struct Span { int start = 0, length = 0, overlap = 0, shift = 0; };

/**
 * Chooses a Span. size is the room along the direction, lanes across it. at(a, i) is what lies at position a in lane i.
 * With wraps the lanes repeat, otherwise a moved continuation leaves fewer of them.
 */
template <class At>
Span choose(int size, int lanes, int margin, bool wraps, At at) {
    Span best;
    best.overlap = std::max(2 * margin + 4, (int)std::lround(0.12f * size));
    const int longest = size - best.overlap, shortest = (int)std::lround(0.6f * size), overlap = best.overlap, count = overlap - 2 * margin;
    if (longest < shortest) return best;
    auto partner = [&](int a, int i, int shift) { return at(a, wraps ? ((i + shift) % lanes + lanes) % lanes : i + shift); };
    // Bigger tiles repeat less often and straight ones look more natural, so they win when the match is about as good.
    auto cost = [&](int length, int shift) { return (1 + 0.8f * (1 - length / (float)longest)) * (1 + 6.f * std::abs(shift) / length + 300.f * shift * shift / ((float)length * length)); };

    // A quick look at every size, shift and place, on every third lane.
    struct Try { float score; int start, length, shift; };
    std::vector<std::vector<Try>> found(longest - shortest + 1);
    rows(longest - shortest + 1, [&](int l) {
        const int length = shortest + l, n = size - length, most = (int)(0.04f * length);
        std::vector<float> d(n), sums(n + 1), total;
        std::vector<int> queue(n);
        for (int shift = -most; shift <= most; shift++) {
            const int lo = wraps ? 0 : std::max(0, -shift), hi = wraps ? lanes : lanes - std::max(0, shift);
            if (hi - lo < lanes / 2) continue;
            total.assign(n - overlap + 1, 0);
            int used = 0;
            for (int i = lo; i < hi; i += 3, used++) {
                for (int k = 0; k < n; k++) { d[k] = differ(at(k, i), partner(k + length, i, shift)); sums[k + 1] = sums[k] + d[k]; }
                // The average over each window, and its smallest value, which is where a seam could pass.
                int head = 0, tail = 0, next = margin;
                for (int start = 0; start + overlap <= n; start++) {
                    const int from = start + margin, to = from + count;
                    for (; next < to; next++) { while (tail > head && d[queue[tail - 1]] >= d[next]) tail--; queue[tail++] = next; }
                    while (queue[head] < from) head++;
                    total[start] += 0.5f * (sums[to] - sums[from]) / count + 0.5f * d[queue[head]];
                }
            }
            for (int start = 0; start + overlap <= n; start += 2)
                found[l].push_back({(total[start] / used + 1e-4f) * cost(length, shift), start, length, shift});
        }
    });
    std::vector<Try> all;
    for (auto& f : found) all.insert(all.end(), f.begin(), f.end());
    if (all.empty()) return best;
    const size_t keep = std::min<size_t>(all.size(), 300);
    std::partial_sort(all.begin(), all.begin() + keep, all.end(), [](const Try& a, const Try& b) { return a.score < b.score; });

    // The best of those, judged by the seam that would really be cut.
    float low = 1e30f;
    std::vector<float> d;
    for (size_t t = 0; t < keep; t++) {
        const Try& c = all[t];
        const int lo = wraps ? 0 : std::max(0, -c.shift), hi = wraps ? lanes : lanes - std::max(0, c.shift), n = hi - lo;
        d.assign((size_t)count * n, 0);
        for (int i = 0; i < n; i++) for (int k = 0; k < count; k++)
            d[(size_t)i * count + k] = differ(at(c.start + margin + k, lo + i), partner(c.start + margin + k + c.length, lo + i, c.shift));
        // A seam also has to fit its surroundings, not only the pixels right on it.
        blur(d, count, n, 1, 1);
        const float total = seam(count, n, [&](int k, int i) { return d[(size_t)i * count + k]; });
        const float score = (total / n + 1e-4f) * cost(c.length, c.shift);
        if (score < low) { low = score; best.start = c.start; best.length = c.length; best.shift = c.shift; }
    }
    return best;
}

/** The chosen length and shift to a fraction of a pixel, by a parabola through the mismatch beside them. */
template <class At>
void refine(const Span& s, int size, int lanes, int margin, bool wraps, At at, float& length, float& shift) {
    auto mismatch = [&](int len, int sh) {
        const int lo = wraps ? 0 : std::max(0, -sh), hi = wraps ? lanes : lanes - std::max(0, sh);
        double sum = 0;
        long n = 0;
        for (int i = lo; i < hi; i++) for (int k = s.start + margin; k < s.start + s.overlap - margin && k + len < size; k++, n++)
            sum += differ(at(k, i), at(k + len, wraps ? ((i + sh) % lanes + lanes) % lanes : i + sh));
        return (float)(sum / std::max(1l, n));
    };
    auto lowest = [](float a, float b, float c) {
        const float bend = a - 2 * b + c;
        return bend > 1e-9f ? std::min(std::max(0.5f * (a - c) / bend, -0.5f), 0.5f) : 0.f;
    };
    const float here = mismatch(s.length, s.shift);
    length = s.length + lowest(mismatch(s.length - 1, s.shift), here, mismatch(s.length + 1, s.shift));
    shift = s.shift + lowest(mismatch(s.length, s.shift - 1), here, mismatch(s.length, s.shift + 1));
}

} // namespace tiling

/** rgba is a small copy of the color picture, around 500 pixels on its long side. */
inline TilePlan planTile(const uint8_t* rgba, int aw, int ah, size_t stride) {
    using namespace tiling;
    TilePlan plan;
    plan.aw = aw;
    plan.ah = ah;
    int rx, ry, rw, rh;
    covered(rgba, aw, ah, stride, rx, ry, rw, rh);
    if (rw < 64 || rh < 64) return plan;
    const size_t n = (size_t)rw * rh;

    // Even out light and dark that is broader than the details.
    std::vector<float> lin[3], wide[3];
    float decode[256];
    for (int i = 0; i < 256; i++) decode[i] = std::pow(i / 255.f, 2.2f);
    for (int c = 0; c < 3; c++) {
        lin[c].resize(n);
        for (int y = 0; y < rh; y++) for (int x = 0; x < rw; x++) lin[c][(size_t)y * rw + x] = decode[rgba[(ry + y) * stride + (rx + x) * 4 + c]];
        wide[c] = lin[c];
        blur(wide[c], rw, rh, std::max(rw, rh) / 8.f);
    }
    double mean[3] = {0, 0, 0};
    for (int c = 0; c < 3; c++) for (size_t i = 0; i < n; i++) mean[c] += lin[c][i] / (double)n;
    const double meanLight = 0.2126 * mean[0] + 0.7152 * mean[1] + 0.0722 * mean[2];
    plan.gain.assign((size_t)aw * ah * 3, 1);
    for (int y = 0; y < ah; y++) for (int x = 0; x < aw; x++) {
        const size_t i = (size_t)std::min(std::max(y - ry, 0), rh - 1) * rw + std::min(std::max(x - rx, 0), rw - 1);
        const float light = 0.2126f * wide[0][i] + 0.7152f * wide[1][i] + 0.0722f * wide[2][i];
        for (int c = 0; c < 3; c++) {
            const float even = std::sqrt((float)((mean[c] + 0.002) / (wide[c][i] + 0.002) * (meanLight + 0.002) / (light + 0.002)));
            plan.gain[((size_t)y * aw + x) * 3 + c] = std::min(std::max(even, 0.6f), 1.6f);
        }
    }

    Look flat(rw, rh);
    for (int y = 0; y < rh; y++) for (int x = 0; x < rw; x++) for (int c = 0; c < 3; c++)
        flat.at(x, y)[c] = std::pow(std::min(1.f, lin[c][(size_t)y * rw + x] * plan.gain[((size_t)(ry + y) * aw + rx + x) * 3 + c]), 1 / 2.2f);
    flat.steps();
    flat.smooth();

    plan.feather = std::max(2.f, 0.012f * std::max(rw, rh));
    const int margin = (int)std::ceil(plan.feather / 2) + 1;

    // Left to right. Positions are columns and lanes are rows.
    auto column = [&](int x, int y) { return flat.at(x, y); };
    const Span across = choose(rw, rh, margin, false, column);
    if (across.length <= 0) return plan;
    float period, dy;
    refine(across, rw, rh, margin, false, column, period, dy);
    const int w = (int)std::lround(period), ox = across.overlap, x0 = across.start;
    const float slope = dy / period;   // Rows the picture drops per column
    // The rows for which the tile and its continuation both lie inside.
    const int spare = (int)std::ceil(std::abs(slope) * (period + ox)), j0 = dy < 0 ? spare : 0, jh = rh - spare;
    if (jh < 64) return plan;
    auto side = [&](float u, int j, float* v) { flat.sample(x0 + u, j0 + j + u * slope, v); };
    const int count = ox - 2 * margin;
    std::vector<float> d((size_t)count * jh);
    for (int j = 0; j < jh; j++) for (int k = 0; k < count; k++) {
        float a[5], b[5];
        side((float)(margin + k), j, a);
        side(margin + k + period, j, b);
        d[(size_t)j * count + k] = differ(a, b);
    }
    blur(d, count, jh, 1, 1);
    std::vector<float> left;
    seam(count, jh, [&](int k, int j) { return d[(size_t)j * count + k]; }, &left);
    for (float& s : left) s += margin + 0.5f;

    // The picture with its left and right sides already joined, to choose the top seam on.
    Look joined(w, jh);
    for (int j = 0; j < jh; j++) for (int u = 0; u < w; u++) {
        // The features are smoothed already, so they are blended as they are.
        const float keep = u < ox ? std::min(std::max((u + 0.5f - left[j]) / plan.feather + 0.5f, 0.f), 1.f) : 1.f;
        float a[5], b[5] = {};
        side((float)u, j, a);
        if (keep < 1) side(u + period, j, b);
        for (int c = 0; c < 5; c++) joined.at(u, j)[c] = keep * a[c] + (1 - keep) * b[c];
    }

    // Bottom to top, the same way. Positions are rows and lanes are columns, which repeat now.
    auto row = [&](int y, int x) { return joined.at(x, y); };
    const Span down = choose(jh, w, margin, true, row);
    if (down.length <= 0) return plan;
    float height, dx;
    refine(down, jh, w, margin, true, row, height, dx);
    const int h = (int)std::lround(height), oy = down.overlap, y0 = down.start;
    const float lean = dx / height;    // Columns the picture moves right per row
    const int tall = oy - 2 * margin;
    std::vector<float> e((size_t)tall * w);
    for (int k = 0; k < tall; k++) for (int x = 0; x < w; x++) {
        float a[5], b[5];
        joined.sample(x + (margin + k) * lean, (float)(y0 + margin + k), a, true);
        joined.sample(x + (margin + k + height) * lean, y0 + margin + k + height, b, true);
        e[(size_t)k * w + x] = differ(a, b);
    }
    blur(e, w, tall, 1, 1);
    auto cost = [&](int k, int x) { return e[(size_t)k * w + x]; };
    // This seam has to end where it starts, or the repeats would not meet. Try every start.
    int start = 0;
    float low = 1e30f;
    std::vector<float> top;
    for (int k = 0; k < tall; k++) for (int end = std::max(0, k - 1); end <= std::min(tall - 1, k + 1); end++) {
        const float total = seam(tall, w, cost, &top, k, end);
        if (total < low) { low = total; start = k * tall + end; }
    }
    seam(tall, w, cost, &top, start / tall, start % tall);
    for (float& s : top) s += margin + 0.5f;

    plan.x0 = rx + x0; plan.y0 = ry + j0 + y0; plan.w = period; plan.h = height; plan.ox = ox; plan.oy = oy; plan.dx = dx; plan.dy = dy;
    plan.sx.assign(left.begin() + y0, left.begin() + std::min(jh, y0 + h + oy));
    plan.sy = top;
    return plan;
}

/** The tile's size when cut from a picture of this size. */
inline void tileSize(const TilePlan& p, int sw, int sh, int& ow, int& oh) {
    ow = std::max(1, (int)std::lround(p.w * (double)sw / p.aw));
    oh = std::max(1, (int)std::lround(p.h * (double)sh / p.ah));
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
 * Cuts one picture. read(x, y, v) gets up to three numbers from a pixel of it, fix(x, y, v) corrects them for that place
 * and write(x, y, v) stores them in the tile.
 */
template <class Read, class Fix, class Write>
void cut(const TilePlan& p, int sw, int sh, Read read, Fix fix, Write write) {
    int ow, oh;
    tileSize(p, sw, sh, ow, oh);
    const float kx = (float)sw / p.aw, ky = (float)sh / p.ah;
    const float x0 = std::round(p.x0 * kx), y0 = std::round(p.y0 * ky);
    const float slope = p.dy * ky / ow, lean = p.dx * kx / oh;
    const int ex = std::min(ow, (int)std::ceil(p.ox * kx)), ey = std::min(oh, (int)std::ceil(p.oy * ky));
    auto keep = [&](float at, float seamAt) { return std::min(std::max((at - seamAt) / p.feather + 0.5f, 0.f), 1.f); };
    auto take = [&](float x, float y, float* v) {
        between(read, sw, sh, x, y, v);
        fix(x, y, v);
    };
    rows(oh, [&](int y) {
        // A row of the tile with left and right joined, at any column. Rows past the bottom are the continuation.
        auto across = [&](float u, int row, float* v) {
            take(x0 + u, y0 + row + u * slope, v);
            if (u >= ex) return;
            const float at = std::min(std::max((row + 0.5f) / ky - 0.5f, 0.f), (float)p.sx.size() - 1);
            const int i = (int)at, j = std::min(i + 1, (int)p.sx.size() - 1);
            const float k = keep((u + 0.5f) / kx, p.sx[i] + (p.sx[j] - p.sx[i]) * (at - i));
            if (k >= 1) return;
            float other[3] = {0, 0, 0};
            take(x0 + u + ow, y0 + row + (u + ow) * slope, other);
            for (int c = 0; c < 3; c++) v[c] = k * v[c] + (1 - k) * other[c];
        };
        auto wrap = [&](float u) { return u - ow * std::floor(u / ow); };
        for (int x = 0; x < ow; x++) {
            float v[3] = {0, 0, 0};
            across(wrap(x + y * lean), y, v);
            if (y < ey) {
                const int n = (int)p.sy.size();
                const float at = (x + 0.5f) / kx - 0.5f;
                const int i = (int)std::floor(at), a = (i % n + n) % n, b = (a + 1) % n;
                const float k = keep((y + 0.5f) / ky, p.sy[a] + (p.sy[b] - p.sy[a]) * (at - i));
                if (k < 1) {
                    float other[3] = {0, 0, 0};
                    across(wrap(x + (y + oh) * lean), y + oh, other);
                    for (int c = 0; c < 3; c++) v[c] = k * v[c] + (1 - k) * other[c];
                }
            }
            write(x, y, v);
        }
    });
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

/** How far a map's broad level lies from its average, over the part the tile is made from. On the plan's grid. */
template <class Value>
std::vector<float> drift(const TilePlan& p, int sw, int sh, Value value) {
    const int w = (int)std::ceil(p.w) + p.ox, h = (int)std::ceil(p.h) + p.oy;
    std::vector<float> a((size_t)w * h);
    const float kx = (float)sw / p.aw, ky = (float)sh / p.ah;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        // The average of a few samples spread over the pixel.
        float sum = 0;
        for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++)
            sum += value(std::min((int)((p.x0 + x + (i + 0.5f) / 3) * kx), sw - 1), std::min((int)((p.y0 + y + (j + 0.5f) / 3) * ky), sh - 1));
        a[(size_t)y * w + x] = sum / 9;
    }
    double mean = 0;
    for (float v : a) mean += v / (double)a.size();
    blur(a, w, h, std::max(p.w, p.h) / 8.f);
    for (float& v : a) v -= (float)mean;
    return a;
}

} // namespace tiling

/** The color picture, RGBA, with broad light and dark evened out. out is as large as tileSize says. */
inline void tileColor(const TilePlan& p, const uint8_t* src, int sw, int sh, size_t sstride, uint8_t* out, size_t ostride) {
    float decode[256];
    for (int i = 0; i < 256; i++) decode[i] = std::pow(i / 255.f, 2.2f);
    std::vector<uint8_t> encode(4097);   // By the square root, which keeps dark tones apart
    for (int i = 0; i <= 4096; i++) encode[i] = (uint8_t)std::lround(255 * std::pow(i / 4096.f, 2 / 2.2f));
    const float kx = (float)sw / p.aw, ky = (float)sh / p.ah;
    tiling::cut(p, sw, sh,
        [&](int x, int y, float* v) {
            const uint8_t* q = src + y * sstride + (size_t)x * 4;
            for (int c = 0; c < 3; c++) v[c] = decode[q[c]];
        },
        [&](float x, float y, float* v) {
            const float u = (x + 0.5f) / kx - 0.5f, w = (y + 0.5f) / ky - 0.5f;
            for (int c = 0; c < 3; c++) v[c] *= tiling::sample(p.gain, p.aw, p.ah, u, w, 3, c);
        },
        [&](int x, int y, const float* v) {
            uint8_t* q = out + y * ostride + (size_t)x * 4;
            for (int c = 0; c < 3; c++) q[c] = encode[(int)(4096 * std::sqrt(std::min(std::max(v[c], 0.f), 1.f)) + 0.5f)];
            q[3] = 255;
        });
}

/** A normal map: directions are blended and brought back to length one. */
inline void tileNormals(const TilePlan& p, const uint8_t* src, int sw, int sh, size_t sstride, uint8_t* out, size_t ostride) {
    tiling::cut(p, sw, sh,
        [&](int x, int y, float* v) {
            const uint8_t* q = src + y * sstride + (size_t)x * 4;
            for (int c = 0; c < 3; c++) v[c] = q[c] / 127.5f - 1;
        },
        [](float, float, float*) {},
        [&](int x, int y, const float* v) {
            uint8_t* q = out + y * ostride + (size_t)x * 4;
            const float len = std::max(1e-6f, std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
            for (int c = 0; c < 3; c++) q[c] = (uint8_t)std::lround(std::min(std::max((v[c] / len + 1) * 127.5f, 0.f), 255.f));
            q[3] = 255;
        });
}

/** A gray map stored as RGBA, such as roughness, with its broad drift removed. */
inline void tileGray(const TilePlan& p, const uint8_t* src, int sw, int sh, size_t sstride, uint8_t* out, size_t ostride) {
    const int w = (int)std::ceil(p.w) + p.ox, h = (int)std::ceil(p.h) + p.oy;
    const auto off = tiling::drift(p, sw, sh, [&](int x, int y) { return (float)src[y * sstride + (size_t)x * 4]; });
    const float kx = (float)sw / p.aw, ky = (float)sh / p.ah;
    tiling::cut(p, sw, sh,
        [&](int x, int y, float* v) { v[0] = src[y * sstride + (size_t)x * 4]; },
        [&](float x, float y, float* v) { v[0] -= tiling::sample(off, w, h, (x + 0.5f) / kx - 0.5f - p.x0, (y + 0.5f) / ky - 0.5f - p.y0); },
        [&](int x, int y, const float* v) {
            uint8_t* q = out + y * ostride + (size_t)x * 4;
            q[0] = q[1] = q[2] = (uint8_t)std::lround(std::min(std::max(v[0], 0.f), 255.f));
            q[3] = 255;
        });
}

/** The 16 bit height map, with broad slopes and bumps removed so that opposite sides are level. */
inline void tileHeight(const TilePlan& p, const uint16_t* src, int sw, int sh, uint16_t* out) {
    int ow, oh;
    tileSize(p, sw, sh, ow, oh);
    const int w = (int)std::ceil(p.w) + p.ox, h = (int)std::ceil(p.h) + p.oy;
    const auto off = tiling::drift(p, sw, sh, [&](int x, int y) { return (float)src[(size_t)y * sw + x]; });
    const float kx = (float)sw / p.aw, ky = (float)sh / p.ah;
    std::vector<float> level((size_t)ow * oh);
    tiling::cut(p, sw, sh,
        [&](int x, int y, float* v) { v[0] = src[(size_t)y * sw + x]; },
        [&](float x, float y, float* v) { v[0] -= tiling::sample(off, w, h, (x + 0.5f) / kx - 0.5f - p.x0, (y + 0.5f) / ky - 0.5f - p.y0); },
        [&](int x, int y, const float* v) { level[(size_t)y * ow + x] = v[0]; });
    // Without its broad level a bump may reach past the ends of 16 bits. Move everything rather than flatten it.
    const auto ends = std::minmax_element(level.begin(), level.end());
    const float move = *ends.first < 0 ? -*ends.first : *ends.second > 65535 ? std::max(65535 - *ends.second, -*ends.first) : 0;
    for (size_t i = 0; i < level.size(); i++) out[i] = (uint16_t)std::lround(std::min(std::max(level[i] + move, 0.f), 65535.f));
}
