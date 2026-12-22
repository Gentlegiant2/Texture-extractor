#include "merge.h"
#include "dng.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <random>
#include <thread>

// Coordinates: "full" is RAW pixels. "half" is the 2x2-binned image, where full = 2 * half + 0.5.
namespace {

constexpr int NODE = 16;      // Spacing of the local alignment grid, in half pixels.
constexpr int CELL = 32;      // Spacing of the brightness matching grid, in half pixels.

struct Img {
    int w = 0, h = 0;
    std::vector<float> d;
    Img() = default;
    Img(int w, int h, float v = 0) : w(w), h(h), d((size_t)w * h, v) {}
    float& at(int x, int y) { return d[(size_t)y * w + x]; }
    float at(int x, int y) const { return d[(size_t)y * w + x]; }
    float clampAt(int x, int y) const { return at(std::clamp(x, 0, w - 1), std::clamp(y, 0, h - 1)); }
    float bilinear(float x, float y) const {
        x = std::clamp(x, 0.f, w - 1.001f);
        y = std::clamp(y, 0.f, h - 1.001f);
        int i = (int)x, j = (int)y;
        float u = x - i, v = y - j;
        const float* p = &d[(size_t)j * w + i];
        return (p[0] * (1 - u) + p[1] * u) * (1 - v) + (p[w] * (1 - u) + p[w + 1] * u) * v;
    }
};

void parallel(int n, int maxThreads, const std::function<void(int)>& f) {
    int t = std::min({n, maxThreads, (int)std::max(1u, std::thread::hardware_concurrency())});
    std::atomic<int> next{0};
    auto work = [&] { for (int i; (i = next++) < n;) f(i); };
    std::vector<std::thread> pool;
    for (int i = 1; i < t; i++) pool.emplace_back(work);
    work();
    for (auto& x : pool) x.join();
}

Img box(const Img& a, int r) {
    Img t(a.w, a.h), o(a.w, a.h);
    for (int y = 0; y < a.h; y++) {
        double s = 0;
        for (int x = -r; x <= r; x++) s += a.clampAt(x, y);
        for (int x = 0; x < a.w; x++) {
            t.at(x, y) = (float)(s / (2 * r + 1));
            s += a.clampAt(x + r + 1, y) - a.clampAt(x - r, y);
        }
    }
    std::vector<double> s(a.w, 0);
    for (int y = -r; y <= r; y++) for (int x = 0; x < a.w; x++) s[x] += t.clampAt(x, y);
    for (int y = 0; y < a.h; y++) {
        const int p = std::min(y + r + 1, a.h - 1), m = std::max(y - r, 0);
        for (int x = 0; x < a.w; x++) {
            o.at(x, y) = (float)(s[x] / (2 * r + 1));
            s[x] += t.at(x, p) - t.at(x, m);
        }
    }
    return o;
}

Img down(const Img& a) {
    Img o(a.w / 2, a.h / 2);
    for (int y = 0; y < o.h; y++) for (int x = 0; x < o.w; x++)
        o.at(x, y) = (a.at(2 * x, 2 * y) + a.at(2 * x + 1, 2 * y) + a.at(2 * x, 2 * y + 1) + a.at(2 * x + 1, 2 * y + 1)) / 4;
    return o;
}

Img halfLuma(const Dng& r) {
    Img o(r.w / 2, r.h / 2);
    for (int y = 0; y < o.h; y++) for (int x = 0; x < o.w; x++)
        o.at(x, y) = (r.at(2 * x, 2 * y) + r.at(2 * x + 1, 2 * y) + r.at(2 * x, 2 * y + 1) + r.at(2 * x + 1, 2 * y + 1)) / 4;
    return o;
}

// Local contrast. Dividing by the surrounding brightness removes most of the flash's uneven light.
Img contrast(const Img& y) {
    Img m = box(y, 16);
    Img o(y.w, y.h);
    for (size_t i = 0; i < o.d.size(); i++) o.d[i] = std::clamp(y.d[i] / std::max(m.d[i], 1.f) - 1, -1.f, 3.f);
    return o;
}

// ---- Homography: reference half pixels to frame half pixels ----

using Mat = std::array<double, 9>;

inline bool apply(const Mat& m, double x, double y, double& u, double& v) {
    double w = m[6] * x + m[7] * y + m[8];
    if (w < 1e-6) { u = v = -1e6; return false; }
    u = (m[0] * x + m[1] * y + m[2]) / w;
    v = (m[3] * x + m[4] * y + m[5]) / w;
    return true;
}

bool solve(std::vector<double>& a, std::vector<double>& b, int n) {
    for (int c = 0; c < n; c++) {
        int p = c;
        for (int r = c + 1; r < n; r++) if (std::fabs(a[r * n + c]) > std::fabs(a[p * n + c])) p = r;
        if (std::fabs(a[p * n + c]) < 1e-12) return false;
        if (p != c) { for (int k = 0; k < n; k++) std::swap(a[p * n + k], a[c * n + k]); std::swap(b[p], b[c]); }
        for (int r = c + 1; r < n; r++) {
            double f = a[r * n + c] / a[c * n + c];
            if (f == 0) continue;
            for (int k = c; k < n; k++) a[r * n + k] -= f * a[c * n + k];
            b[r] -= f * b[c];
        }
    }
    for (int c = n - 1; c >= 0; c--) {
        for (int k = c + 1; k < n; k++) b[c] -= a[c * n + k] * b[k];
        b[c] /= a[c * n + c];
    }
    return true;
}

struct Match { double x, y, u, v; };

bool fit(const std::vector<Match>& m, const std::vector<int>& idx, double size, Mat& out) {
    std::vector<double> a(64, 0), b(8, 0);
    const double s = 1 / size;
    for (int i : idx) {
        double x = m[i].x * s, y = m[i].y * s, u = m[i].u * s, v = m[i].v * s;
        double r1[8] = {x, y, 1, 0, 0, 0, -u * x, -u * y}, r2[8] = {0, 0, 0, x, y, 1, -v * x, -v * y};
        for (int j = 0; j < 8; j++) {
            for (int k = 0; k < 8; k++) a[j * 8 + k] += r1[j] * r1[k] + r2[j] * r2[k];
            b[j] += r1[j] * u + r2[j] * v;
        }
    }
    if (!solve(a, b, 8)) return false;
    out = {b[0], b[1], b[2] * size, b[3], b[4], b[5] * size, b[6] * s, b[7] * s, 1};
    return true;
}

// A phone held roughly over a surface cannot flip or squash the picture.
bool plausible(const Mat& m, int w, int h) {
    double p[4][2];
    const double c[4][2] = {{0, 0}, {(double)w, 0}, {(double)w, (double)h}, {0, (double)h}};
    for (int i = 0; i < 4; i++) if (!apply(m, c[i][0], c[i][1], p[i][0], p[i][1])) return false;
    double area = 0;
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) % 4, k = (i + 2) % 4;
        double cross = (p[j][0] - p[i][0]) * (p[k][1] - p[j][1]) - (p[j][1] - p[i][1]) * (p[k][0] - p[j][0]);
        if (cross <= 0) return false;
        area += p[i][0] * p[j][1] - p[j][0] * p[i][1];
    }
    area /= 2.0 * w * h;
    return area > 0.3 && area < 3;
}

// ---- Feature matching, on the quarter resolution contrast image ----

struct Feature { float x, y; std::array<float, 128> d; };

std::vector<std::pair<float, float>> corners(const Img& a) {
    Img xx(a.w, a.h), yy(a.w, a.h), xy(a.w, a.h);
    for (int y = 1; y < a.h - 1; y++) for (int x = 1; x < a.w - 1; x++) {
        float gx = a.at(x + 1, y) - a.at(x - 1, y), gy = a.at(x, y + 1) - a.at(x, y - 1);
        xx.at(x, y) = gx * gx; yy.at(x, y) = gy * gy; xy.at(x, y) = gx * gy;
    }
    xx = box(xx, 2); yy = box(yy, 2); xy = box(xy, 2);
    std::vector<std::pair<float, float>> out;
    const int edge = 14, cell = std::max(10, (int)std::sqrt(a.w * (double)a.h / 1600));
    for (int cy = edge; cy + cell < a.h - edge; cy += cell) for (int cx = edge; cx + cell < a.w - edge; cx += cell) {
        float best = 1e-7f; int bx = -1, by = 0;
        for (int y = cy; y < cy + cell; y++) for (int x = cx; x < cx + cell; x++) {
            float t = xx.at(x, y) + yy.at(x, y), det = xx.at(x, y) * yy.at(x, y) - xy.at(x, y) * xy.at(x, y);
            float s = det / (t + 1e-9f);
            if (s > best) { best = s; bx = x; by = y; }
        }
        if (bx >= 0) out.push_back({(float)bx, (float)by});
    }
    return out;
}

// Histogram of edge directions around each corner. "turn" undoes a rotation of the phone.
std::vector<Feature> describe(const Img& a, const std::vector<std::pair<float, float>>& pts, double turn) {
    std::vector<Feature> out;
    out.reserve(pts.size());
    const float c = (float)std::cos(turn), s = (float)std::sin(turn);
    for (auto [px, py] : pts) {
        Feature f{px, py, {}};
        for (int j = -12; j < 12; j++) for (int i = -12; i < 12; i++) {
            float lx = i + 0.5f, ly = j + 0.5f;
            float x = px + c * lx - s * ly, y = py + s * lx + c * ly;
            float ex = a.bilinear(x + c, y + s) - a.bilinear(x - c, y - s);
            float ey = a.bilinear(x - s, y + c) - a.bilinear(x + s, y - c);
            float mag = std::sqrt(ex * ex + ey * ey) * std::exp(-(lx * lx + ly * ly) / 128);
            float bin = (std::atan2(ey, ex) + (float)M_PI) * (8 / (2 * (float)M_PI));
            int b0 = (int)bin; float fb = bin - b0;
            float gx = (lx + 12) / 6 - 0.5f, gy = (ly + 12) / 6 - 0.5f;
            int x0 = (int)std::floor(gx), y0 = (int)std::floor(gy);
            for (int v = 0; v < 2; v++) for (int u = 0; u < 2; u++) {
                int X = x0 + u, Y = y0 + v;
                if (X < 0 || Y < 0 || X > 3 || Y > 3) continue;
                float w = mag * (u ? gx - x0 : 1 - gx + x0) * (v ? gy - y0 : 1 - gy + y0);
                f.d[(Y * 4 + X) * 8 + (b0 & 7)] += w * (1 - fb);
                f.d[(Y * 4 + X) * 8 + ((b0 + 1) & 7)] += w * fb;
            }
        }
        for (int pass = 0; pass < 2; pass++) {
            float n = 1e-9f;
            for (float v : f.d) n += v * v;
            n = 1 / std::sqrt(n);
            for (float& v : f.d) v = pass ? v * n : std::min(v * n, 0.2f);
        }
        out.push_back(f);
    }
    return out;
}

std::vector<Match> match(const std::vector<Feature>& a, const std::vector<Feature>& b, double dx, double dy, double radius) {
    std::vector<int> bestA(a.size(), -1), bestB(b.size(), -1);
    std::vector<float> scoreB(b.size(), -1);
    for (size_t i = 0; i < a.size(); i++) {
        float s1 = -1, s2 = -1;
        int k = -1;
        for (size_t j = 0; j < b.size(); j++) {
            if (radius > 0 && std::hypot(b[j].x - a[i].x - dx, b[j].y - a[i].y - dy) > radius) continue;
            float s = 0;
            for (int q = 0; q < 128; q++) s += a[i].d[q] * b[j].d[q];
            if (s > s1) { s2 = s1; s1 = s; k = (int)j; } else if (s > s2) s2 = s;
            if (s > scoreB[j]) { scoreB[j] = s; bestB[j] = (int)i; }
        }
        // Keep only matches clearly better than the runner-up.
        if (k >= 0 && (1 - s1) < 0.8f * (1 - s2)) bestA[i] = k;
    }
    std::vector<Match> m;
    for (size_t i = 0; i < a.size(); i++) if (bestA[i] >= 0 && bestB[bestA[i]] == (int)i)
        m.push_back({a[i].x, a[i].y, b[bestA[i]].x, b[bestA[i]].y});
    return m;
}

int ransac(const std::vector<Match>& m, int w, int h, Mat& best) {
    if (m.size() < 12) return 0;
    std::mt19937 rng(7);
    const double tol = 4;
    int most = 0;
    auto inliers = [&](const Mat& H, double t) {
        std::vector<int> in;
        for (size_t i = 0; i < m.size(); i++) {
            double u, v;
            if (apply(H, m[i].x, m[i].y, u, v) && std::hypot(u - m[i].u, v - m[i].v) < t) in.push_back((int)i);
        }
        return in;
    };
    for (int it = 0; it < 3000; it++) {
        std::vector<int> s;
        while (s.size() < 4) { int i = rng() % m.size(); if (std::find(s.begin(), s.end(), i) == s.end()) s.push_back(i); }
        Mat H;
        if (!fit(m, s, w, H) || !plausible(H, w, h)) continue;
        int n = (int)inliers(H, tol).size();
        if (n > most) { most = n; best = H; }
    }
    for (int k = 0; k < 4 && most >= 8; k++) {
        auto in = inliers(best, tol);
        Mat H;
        if (in.size() < 8 || !fit(m, in, w, H) || !plausible(H, w, h)) break;
        best = H;
        most = (int)in.size();
    }
    return most;
}

// ---- Local alignment ----

struct Flow {
    int w = 0, h = 0;
    std::vector<float> x, y, ok;
    void at(float px, float py, float& fx, float& fy) const {
        float gx = std::clamp(px / NODE, 0.f, w - 1.001f), gy = std::clamp(py / NODE, 0.f, h - 1.001f);
        int i = (int)gx, j = (int)gy;
        float u = gx - i, v = gy - j;
        size_t k = (size_t)j * w + i;
        float a = (1 - u) * (1 - v), b = u * (1 - v), c = (1 - u) * v, d = u * v;
        fx = a * x[k] + b * x[k + 1] + c * x[k + w] + d * x[k + w + 1];
        fy = a * y[k] + b * y[k + 1] + c * y[k + w] + d * y[k + w + 1];
    }
};

struct Pyramid { Img l[3]; };
Pyramid pyramid(Img a) { Pyramid p; p.l[1] = down(a); p.l[2] = down(p.l[1]); p.l[0] = std::move(a); return p; }

float ncc(const Img& a, const Img& b, int cx, int cy, int dx, int dy, int r) {
    float sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
    int n = 0;
    for (int j = -r; j <= r; j++) for (int i = -r; i <= r; i++) {
        float p = a.clampAt(cx + i, cy + j), q = b.clampAt(cx + i + dx, cy + j + dy);
        sa += p; sb += q; saa += p * p; sbb += q * q; sab += p * q; n++;
    }
    float va = saa - sa * sa / n, vb = sbb - sb * sb / n;
    if (va < 1e-5f * n || vb < 1e-5f * n) return -1;
    return (sab - sa * sb / n) / std::sqrt(va * vb);
}

// Finds the sub-pixel shift between two patches, ignoring differences in brightness and contrast.
float refine(const Img& a, const Img& b, float cx, float cy, int r, float& dx, float& dy, float limit) {
    const int side = 2 * r + 1, n = side * side, x0 = (int)std::lround(cx), y0 = (int)std::lround(cy);
    if (x0 - r < 1 || y0 - r < 1 || x0 + r >= a.w - 1 || y0 + r >= a.h - 1) return -1;
    static thread_local std::vector<float> A, X, Y, W, B;
    A.resize(n); X.resize(n); Y.resize(n); W.resize(n); B.resize(n);
    float sw = 0, ma = 0, mx = 0, my = 0;
    for (int j = -r, k = 0; j <= r; j++) for (int i = -r; i <= r; i++, k++) {
        W[k] = std::exp(-(i * i + j * j) / (0.5f * r * r));
        A[k] = a.at(x0 + i, y0 + j);
        X[k] = (a.at(x0 + i + 1, y0 + j) - a.at(x0 + i - 1, y0 + j)) / 2;
        Y[k] = (a.at(x0 + i, y0 + j + 1) - a.at(x0 + i, y0 + j - 1)) / 2;
        sw += W[k]; ma += W[k] * A[k]; mx += W[k] * X[k]; my += W[k] * Y[k];
    }
    ma /= sw; mx /= sw; my /= sw;
    float va = 0, gxx = 0, gyy = 0, gxy = 0;
    for (int k = 0; k < n; k++) {
        A[k] -= ma; X[k] -= mx; Y[k] -= my;
        va += W[k] * A[k] * A[k];
        gxx += W[k] * X[k] * X[k]; gyy += W[k] * Y[k] * Y[k]; gxy += W[k] * X[k] * Y[k];
    }
    if (va < 1e-6f * sw) return -1;
    const float ridge = 0.01f * (gxx + gyy) + 1e-9f;
    gxx += ridge; gyy += ridge;
    const float det = gxx * gyy - gxy * gxy, sx = dx, sy = dy;
    float score = -1;
    for (int it = 0; it < 6; it++) {
        float mb = 0, vb = 0, ab = 0;
        for (int j = -r, k = 0; j <= r; j++) for (int i = -r; i <= r; i++, k++) {
            B[k] = b.bilinear(x0 + i + dx, y0 + j + dy);
            mb += W[k] * B[k];
        }
        mb /= sw;
        for (int k = 0; k < n; k++) { B[k] -= mb; vb += W[k] * B[k] * B[k]; ab += W[k] * A[k] * B[k]; }
        if (vb < 1e-6f * sw) return -1;
        score = ab / std::sqrt(va * vb);
        if (it == 5) break;
        const float g = std::sqrt(va / vb);
        float ex = 0, ey = 0;
        for (int k = 0; k < n; k++) { float e = A[k] - g * B[k]; ex += W[k] * e * X[k]; ey += W[k] * e * Y[k]; }
        float ux = (gyy * ex - gxy * ey) / det, uy = (gxx * ey - gxy * ex) / det;
        float len = std::hypot(ux, uy);
        if (len > 1) { ux /= len; uy /= len; }
        dx += ux; dy += uy;
        if (std::hypot(dx - sx, dy - sy) > limit) return -1;
        if (len < 0.005f) it = 4;
    }
    return score;
}

// Drops shifts that disagree with their neighbours, then fills the gaps from the good ones.
void clean(Flow& f, float tolerance) {
    std::vector<float> ok = f.ok;
    for (int y = 0; y < f.h; y++) for (int x = 0; x < f.w; x++) {
        std::vector<float> a, b;
        for (int j = std::max(0, y - 2); j <= std::min(f.h - 1, y + 2); j++)
            for (int i = std::max(0, x - 2); i <= std::min(f.w - 1, x + 2); i++) if (f.ok[j * f.w + i] > 0) {
                a.push_back(f.x[j * f.w + i]); b.push_back(f.y[j * f.w + i]);
            }
        int k = y * f.w + x;
        if (a.size() < 4) { ok[k] = 0; continue; }
        std::nth_element(a.begin(), a.begin() + a.size() / 2, a.end());
        std::nth_element(b.begin(), b.begin() + b.size() / 2, b.end());
        if (std::hypot(f.x[k] - a[a.size() / 2], f.y[k] - b[b.size() / 2]) > tolerance) ok[k] = 0;
    }
    Flow o = f;
    for (int y = 0; y < f.h; y++) for (int x = 0; x < f.w; x++) {
        int k = y * f.w + x;
        float sx = 0, sy = 0, sw = 0;
        for (int r = ok[k] > 0 ? 1 : 3; r <= 24 && sw < 0.5f; r = r * 2) {
            sx = sy = sw = 0;
            const float s2 = ok[k] > 0 ? 0.5f : r * r / 2.f;
            for (int j = std::max(0, y - r); j <= std::min(f.h - 1, y + r); j++)
                for (int i = std::max(0, x - r); i <= std::min(f.w - 1, x + r); i++) {
                    int q = j * f.w + i;
                    if (ok[q] <= 0) continue;
                    float w = ok[q] * std::exp(-((i - x) * (i - x) + (j - y) * (j - y)) / (2 * s2));
                    sx += w * f.x[q]; sy += w * f.y[q]; sw += w;
                }
            if (ok[k] > 0) break;
        }
        o.x[k] = sw > 0 ? sx / sw : 0;
        o.y[k] = sw > 0 ? sy / sw : 0;
        o.ok[k] = ok[k];
    }
    f = o;
}

struct Frame {
    std::unique_ptr<Dng> raw;
    int position = 0;
    double hintX = 0, hintY = 0;      // Expected content shift from the reference, in half pixels.
    bool sharpest = false, used = false;
    Mat H{1, 0, 0, 0, 1, 0, 0, 0, 1};
    Flow flow;
    std::vector<float> gain[3];       // Multiplies this frame to match the reference, per cell.
    double exposureScale = 1;

    inline void toFrame(float hx, float hy, float& u, float& v) const {
        float fx, fy;
        flow.at(hx, hy, fx, fy);
        double a, b;
        apply(H, hx + fx, hy + fy, a, b);
        u = (float)a; v = (float)b;
    }
};

Img warp(const Img& src, const Frame& f, int w, int h) {
    Img o(w, h);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        float u, v;
        f.toFrame((float)x, (float)y, u, v);
        o.at(x, y) = src.bilinear(u, v);
    }
    return o;
}

inline float toSrgb(float v) {
    v = std::clamp(v, 0.f, 1.f);
    return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
}

} // namespace

struct Merger::Impl {
    MergeStats stats;
    std::vector<Frame> frames;
    int ref = -1;
    int w = 0, h = 0, hw = 0, hh = 0, cw = 0, ch = 0;
    std::map<int, std::vector<uint8_t>> trust;   // Per position, in reference half pixels.
    std::array<std::vector<float>, 3> flat;      // Evens out the reference's lighting, per cell.
    double color[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::vector<float> curve;

    bool inside(const Frame& f, float x, float y, float margin) const {
        float u, v;
        f.toFrame(x, y, u, v);
        return u >= margin && v >= margin && u < hw - 1 - margin && v < hh - 1 - margin;
    }

    bool align(Frame& f, const Pyramid& R, const std::vector<Feature>& features) const {
        Img luma = halfLuma(*f.raw);
        Img con = contrast(luma);
        Img quarter = box(down(con), 1);
        auto pts = corners(quarter);

        // Quarter pixels: half = 2 * quarter + 0.5.
        const double hx = f.hintX / 2, hy = f.hintY / 2;
        Mat Q{};
        int found = 0;
        const int need = 20;
        auto attempt = [&](double turn, double radius) {
            Mat H;
            int n = ransac(match(features, describe(quarter, pts, turn), hx, hy, radius), quarter.w, quarter.h, H);
            if (n > found) { found = n; Q = H; }
        };
        attempt(0, quarter.w * 0.2);
        if (found < need) attempt(0, 0);
        // The phone may have been turned between shots.
        for (int k = 1; k <= 6 && found < need; k++) {
            attempt(k * M_PI / 6, 0);
            if (found < need && k < 6) attempt(-k * M_PI / 6, 0);
        }
        if (found < need) return false;
        // H = S * Q * S^-1, where S turns quarter pixels into half pixels.
        auto mul = [](const Mat& a, const Mat& b) {
            Mat o{};
            for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) for (int k = 0; k < 3; k++) o[i * 3 + j] += a[i * 3 + k] * b[k * 3 + j];
            return o;
        };
        f.H = mul(mul({2, 0, 0.5, 0, 2, 0.5, 0, 0, 1}, Q), {0.5, 0, -0.25, 0, 0.5, -0.25, 0, 0, 1});

        Flow& w = f.flow;
        w.w = hw / NODE + 1; w.h = hh / NODE + 1;
        const int n = w.w * w.h;
        w.x.assign(n, 0); w.y.assign(n, 0); w.ok.assign(n, 0);
        auto nodeInside = [&](int x, int y, float m) { return inside(f, (float)x * NODE, (float)y * NODE, m); };

        Pyramid P = pyramid(warp(con, f, hw, hh));
        for (int y = 0; y < w.h; y++) for (int x = 0; x < w.w; x++) {
            int k = y * w.w + x, cx = x * NODE / 4, cy = y * NODE / 4;
            if (!nodeInside(x, y, 24)) continue;
            float best = 0.3f; int bx = 0, by = 0; bool any = false;
            for (int j = -5; j <= 5; j++) for (int i = -5; i <= 5; i++) {
                float s = ncc(R.l[2], P.l[2], cx, cy, i, j, 5) - 0.01f * std::hypot((float)i, (float)j);
                if (s > best) { best = s; bx = i; by = j; any = true; }
            }
            if (any) { w.x[k] = bx * 4.f; w.y[k] = by * 4.f; w.ok[k] = 1; }
        }
        clean(w, 8);
        const int radius[2] = {8, 11};
        for (int level = 1; level >= 0; level--) {
            const float s = level ? 2.f : 1.f;
            for (int y = 0; y < w.h; y++) for (int x = 0; x < w.w; x++) {
                int k = y * w.w + x;
                w.ok[k] = 0;
                if (!nodeInside(x, y, 12)) continue;
                float dx = w.x[k] / s, dy = w.y[k] / s;
                float c = refine(R.l[level], P.l[level], x * NODE / s, y * NODE / s, radius[1 - level], dx, dy, 4);
                if (c > 0.35f) { w.x[k] = dx * s; w.y[k] = dy * s; w.ok[k] = c; }
            }
            clean(w, level ? 4 : 2);
        }
        // Once more from the warped position, which removes the error left by relief inside each patch.
        Img again = warp(con, f, hw, hh);
        Flow extra = w;
        int good = 0, seen = 0;
        for (int y = 0; y < w.h; y++) for (int x = 0; x < w.w; x++) {
            int k = y * w.w + x;
            extra.x[k] = extra.y[k] = extra.ok[k] = 0;
            if (!nodeInside(x, y, 10)) continue;
            seen++;
            float dx = 0, dy = 0, c = refine(R.l[0], again, (float)x * NODE, (float)y * NODE, 9, dx, dy, 2);
            if (c > 0.4f) { extra.x[k] = dx; extra.y[k] = dy; extra.ok[k] = c; good++; }
        }
        clean(extra, 1);
        for (int k = 0; k < n; k++) { w.x[k] += extra.x[k]; w.y[k] += extra.y[k]; w.ok[k] = extra.ok[k]; }
        return seen > n * 0.12 && good > seen * 0.35;
    }

    // Average level of each color in every cell, seen from the reference.
    void cellColors(const Frame& f, bool identity, std::vector<float> out[3]) const {
        for (int c = 0; c < 3; c++) out[c].assign(cw * ch, 0);
        const Dng& r = *f.raw;
        for (int cy = 0; cy < ch; cy++) for (int cx = 0; cx < cw; cx++) {
            double sum[3] = {0, 0, 0}, cnt[3] = {0, 0, 0};
            for (int j = 0; j < CELL; j += 3) for (int i = 0; i < CELL; i += 3) {
                float x = cx * CELL + i - CELL / 2.f, y = cy * CELL + j - CELL / 2.f, u = x, v = y;
                if (x < 0 || y < 0 || x >= hw || y >= hh) continue;
                if (!identity) f.toFrame(x, y, u, v);
                int a = (int)std::lround(u), b = (int)std::lround(v);
                if (a < 0 || b < 0 || a >= hw || b >= hh) continue;
                for (int q = 0; q < 4; q++) {
                    int c = r.cfa[q];
                    sum[c] += r.at(2 * a + (q & 1), 2 * b + (q >> 1)); cnt[c]++;
                }
            }
            for (int c = 0; c < 3; c++) if (cnt[c] > 20) out[c][cy * cw + cx] = (float)std::max(sum[c] / cnt[c], 0.5);
        }
    }

    // Smooths a per-cell map, ignoring cells marked 0, and fills those from their neighbours.
    std::vector<float> smooth(const std::vector<float>& a, float sigma) const {
        std::vector<float> o(a.size(), 1);
        for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) {
            for (float s = sigma; s < 64; s *= 2) {
                int r = (int)std::ceil(2.5f * s);
                double sum = 0, wt = 0;
                for (int j = std::max(0, y - r); j <= std::min(ch - 1, y + r); j++)
                    for (int i = std::max(0, x - r); i <= std::min(cw - 1, x + r); i++) if (a[j * cw + i] > 0) {
                        double k = std::exp(-((i - x) * (i - x) + (j - y) * (j - y)) / (2.0 * s * s));
                        sum += k * a[j * cw + i]; wt += k;
                    }
                if (wt > 0.3) { o[y * cw + x] = (float)(sum / wt); break; }
            }
        }
        return o;
    }

    float cell(const std::vector<float>& g, float hx, float hy) const {
        float gx = std::clamp(hx / CELL, 0.f, cw - 1.001f), gy = std::clamp(hy / CELL, 0.f, ch - 1.001f);
        int i = (int)gx, j = (int)gy;
        float u = gx - i, v = gy - j;
        const float* p = &g[(size_t)j * cw + i];
        return (p[0] * (1 - u) + p[1] * u) * (1 - v) + (p[cw] * (1 - u) + p[cw + 1] * u) * v;
    }

    // The flash lights the middle more than the edges, in the same way in every shot, while the surface moves
    // underneath. That lets the light pattern be separated from the surface's own color.
    void flatten() {
        std::vector<const Frame*> views;
        for (auto& f : frames) if (f.used && f.sharpest) views.push_back(&f);
        const int T = 14, K = (int)views.size();
        auto terms = [&](double x, double y, double* t) {
            x = 2 * x / hw - 1; y = 2 * y / hh - 1;
            int n = 0;
            for (int d = 1; d <= 4; d++) for (int i = 0; i <= d; i++) t[n++] = std::pow(x, d - i) * std::pow(y, i);
        };
        struct Obs { int view, cell; double t[14]; double v[3]; };
        std::vector<Obs> obs;
        for (int k = 0; k < K; k++) {
            std::vector<float> c[3];
            cellColors(*views[k], views[k] == &frames[ref], c);
            for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) {
                int q = y * cw + x;
                if (c[0][q] <= 0 || c[1][q] <= 0 || c[2][q] <= 0) continue;
                Obs o;
                o.view = k; o.cell = q;
                float u = std::min(x * CELL, hw - 1), v = std::min(y * CELL, hh - 1);
                if (views[k] != &frames[ref]) views[k]->toFrame(u, v, u, v);
                terms(u, v, o.t);
                for (int i = 0; i < 3; i++) o.v[i] = std::log(c[i][q]);
                obs.push_back(o);
            }
        }
        for (int c = 0; c < 3; c++) {
            const int N = T + K;
            std::vector<double> albedo(cw * ch, 0), x(N, 0);
            for (int it = 0; it < 40; it++) {
                std::vector<double> a(N * N, 0), b(N, 0);
                for (auto& o : obs) {
                    double y = o.v[c] - albedo[o.cell];
                    for (int i = 0; i < T; i++) {
                        for (int j = 0; j < T; j++) a[i * N + j] += o.t[i] * o.t[j];
                        a[i * N + T + o.view] += o.t[i];
                        a[(T + o.view) * N + i] += o.t[i];
                        b[i] += o.t[i] * y;
                    }
                    a[(T + o.view) * N + T + o.view] += 1;
                    b[T + o.view] += y;
                }
                for (int i = 0; i < N; i++) a[i * N + i] += i < T ? 1e-3 * obs.size() : 1e-6;
                if (!solve(a, b, N)) break;
                x = b;
                // The small pull towards zero settles what the shots cannot: with one view, assume an even surface.
                std::vector<double> s(cw * ch, 0), n(cw * ch, 0.3);
                for (auto& o : obs) {
                    double y = o.v[c] - x[T + o.view];
                    for (int i = 0; i < T; i++) y -= x[i] * o.t[i];
                    s[o.cell] += y; n[o.cell]++;
                }
                for (int i = 0; i < cw * ch; i++) albedo[i] = s[i] / n[i];
            }
            flat[c].assign(cw * ch, 1);
            for (int cy = 0; cy < ch; cy++) for (int cx = 0; cx < cw; cx++) {
                double t[14], y = 0;
                terms(cx * CELL, cy * CELL, t);
                for (int i = 0; i < T; i++) y += x[i] * t[i];
                flat[c][cy * cw + cx] = (float)std::exp(std::clamp(-y, -2.0, 2.0));
            }
        }
    }

    // Compares every position with the typical (median) view, so glare and misaligned spots lose their vote.
    void judge(std::map<int, std::vector<int16_t>>& views, const Img& refContrast) {
        std::vector<std::pair<int, std::vector<int16_t>*>> v;
        for (auto& [p, d] : views) v.push_back({p, &d});
        const size_t n = (size_t)hw * hh;
        std::vector<int16_t> mid(n);
        for (auto& [p, d] : v) trust[p].assign(n, 0);
        constexpr int16_t NONE = INT16_MIN;
        parallel(hh, 64, [&](int y) {
            std::vector<int16_t> s;
            for (int x = 0; x < hw; x++) {
                size_t i = (size_t)y * hw + x;
                s.clear();
                for (auto& [p, d] : v) if ((*d)[i] != NONE) s.push_back((*d)[i]);
                if (s.size() < 3) { mid[i] = (int16_t)(refContrast.d[i] * 4096); continue; }
                std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
                mid[i] = s[s.size() / 2];
            }
        });
        Img m(hw, hh), sq(hw, hh);
        for (size_t i = 0; i < n; i++) { m.d[i] = mid[i] / 4096.f; }
        Img lowM = box(m, 2);
        for (size_t i = 0; i < n; i++) { float e = m.d[i] - lowM.d[i]; sq.d[i] = e * e; }
        Img energyM = box(sq, 12);
        parallel((int)v.size(), 4, [&](int k) {
            auto& d = *v[k].second;
            auto& t = trust[v[k].first];
            Img a(hw, hh);
            for (size_t i = 0; i < n; i++) a.d[i] = d[i] == NONE ? m.d[i] : d[i] / 4096.f;
            Img low = box(a, 2), e(hw, hh), diff(hw, hh);
            for (size_t i = 0; i < n; i++) {
                float q = a.d[i] - low.d[i];
                e.d[i] = q * q;
                diff.d[i] = a.d[i] - m.d[i];
            }
            e = box(e, 12);
            diff = box(diff, 1);
            for (size_t i = 0; i < n; i++) {
                if (d[i] == NONE) continue;
                float tol = 0.02f + 1.5f * std::sqrt(energyM.d[i]);
                float r = diff.d[i] / tol;
                // Out of focus parts would only blur the result.
                float focus = std::clamp(e.d[i] / (energyM.d[i] + 1e-7f), 0.f, 1.f);
                t[i] = (uint8_t)std::lround(255 * std::exp(-r * r) * focus);
            }
        });
    }

    void prepareColor() {
        const Dng& r = *frames[ref].raw;
        const double xyzToRgb[9] = {3.1338561, -1.6168667, -0.4906146, -0.9787684, 1.9161415, 0.0334540, 0.0719453, -0.2289914, 1.4052427};
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) {
            double s = i == j;
            if (r.hasForward) { s = 0; for (int k = 0; k < 3; k++) s += xyzToRgb[i * 3 + k] * r.forward[k * 3 + j]; }
            color[i * 3 + j] = s / r.neutral[j];
        }
        // Brightness: put the lightest parts just below white.
        std::vector<float> g;
        for (int y = 8; y < hh - 8; y += 7) for (int x = 8; x < hw - 8; x += 7) {
            float c[3] = {0, 0, 0}, n[3] = {0, 0, 0};
            for (int q = 0; q < 4; q++) { c[r.cfa[q]] += r.at(2 * x + (q & 1), 2 * y + (q >> 1)); n[r.cfa[q]]++; }
            float best = 0;
            for (int k = 0; k < 3; k++) c[k] *= cell(flat[k], (float)x, (float)y) / n[k];
            for (int k = 0; k < 3; k++) best = std::max(best, (float)(color[k * 3] * c[0] + color[k * 3 + 1] * c[1] + color[k * 3 + 2] * c[2]));
            g.push_back(best);
        }
        size_t k = g.size() * 99 / 100;
        std::nth_element(g.begin(), g.begin() + k, g.end());
        double s = 0.8 / std::max(g[k], 1.f);
        for (double& v : color) v *= s;
        curve.resize(4097);
        for (int i = 0; i <= 4096; i++) curve[i] = toSrgb(i / 4096.f);
    }

    // Fills one block of linear camera colors by collecting nearby RAW pixels from every shot.
    void block(int x0, int y0, int bw, int bh, float* rgb, int stride) const {
        const float inv = (float)(1 / stats.scale);
        static thread_local std::vector<float> num, den;
        num.assign((size_t)bw * bh * 3, 0);
        den.assign((size_t)bw * bh * 3, 0);
        // With few shots each one has to cover more area to avoid holes.
        const float sigma = stats.framesUsed >= 24 ? 0.38f : stats.framesUsed >= 12 ? 0.5f : 0.7f;
        const float k = -1 / (2 * sigma * sigma);
        constexpr int STEP = 8;
        const int lw = (bw + STEP - 1) / STEP + 1, lh = (bh + STEP - 1) / STEP + 1;
        std::vector<float> mu(lw * lh), mv(lw * lh), g[3];
        for (auto& q : g) q.resize(lw * lh);

        for (size_t fi = 0; fi < frames.size(); fi++) {
            const Frame& f = frames[fi];
            if (!f.used) continue;
            const Dng& r = *f.raw;
            const bool isRef = (int)fi == ref;
            float minU = 1e9, maxU = -1e9, minV = 1e9, maxV = -1e9;
            for (int j = 0; j < lh; j++) for (int i = 0; i < lw; i++) {
                // Output pixel to reference full pixel to half pixel.
                float hx = (((x0 + i * STEP + 0.5f) * inv - 0.5f) - 0.5f) / 2, hy = (((y0 + j * STEP + 0.5f) * inv - 0.5f) - 0.5f) / 2;
                float u = hx, v = hy;
                if (!isRef) f.toFrame(hx, hy, u, v);
                int q = j * lw + i;
                mu[q] = 2 * u + 0.5f; mv[q] = 2 * v + 0.5f;
                minU = std::min(minU, mu[q]); maxU = std::max(maxU, mu[q]);
                minV = std::min(minV, mv[q]); maxV = std::max(maxV, mv[q]);
                for (int c = 0; c < 3; c++) g[c][q] = isRef ? 1 : cell(f.gain[c], hx, hy);
            }
            if (maxU < 2 || maxV < 2 || minU > w - 3 || minV > h - 3) continue;
            const auto& t = trust.at(f.position);
            const float clip = r.white * 0.98f;
            for (int y = 0; y < bh; y++) {
                const int lj = y / STEP;
                const float fv = (y % STEP) / (float)STEP;
                const int ty = std::clamp((int)((y0 + y) * inv / 2), 0, hh - 1);
                for (int x = 0; x < bw; x++) {
                    const int q = lj * lw + x / STEP;
                    const float fu = (x % STEP) / (float)STEP;
                    const float a = (1 - fu) * (1 - fv), b = fu * (1 - fv), c = (1 - fu) * fv, d = fu * fv;
                    auto mix = [&](const std::vector<float>& m) { return a * m[q] + b * m[q + 1] + c * m[q + lw] + d * m[q + lw + 1]; };
                    const float u = mix(mu), v = mix(mv);
                    const int px = (int)std::floor(u + 0.5f), py = (int)std::floor(v + 0.5f);
                    if (px < 1 || py < 1 || px >= w - 1 || py >= h - 1) continue;
                    const int tx = std::clamp((int)((x0 + x) * inv / 2), 0, hw - 1);
                    float weight = t[(size_t)ty * hw + tx] / 255.f;
                    // Fade shots out towards their edges so no seams show.
                    const float edge = std::min({px, py, w - 1 - px, h - 1 - py}) / 100.f;
                    if (!isRef && edge < 1) weight *= edge;
                    weight += isRef ? 1e-2f : 0.f;
                    if (weight < 0.004f) continue;
                    const float gains[3] = {mix(g[0]), mix(g[1]), mix(g[2])};
                    float wx[3], wy[3];
                    for (int i = -1; i <= 1; i++) {
                        float ex = px + i - u, ey = py + i - v;
                        wx[i + 1] = std::exp(k * ex * ex);
                        wy[i + 1] = std::exp(k * ey * ey);
                    }
                    float* N = &num[((size_t)y * bw + x) * 3];
                    float* D = &den[((size_t)y * bw + x) * 3];
                    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
                        const int X = px + i, Y = py + j, s = (Y & 1) * 2 + (X & 1), ch3 = r.cfa[s];
                        const float raw = r.raw(X, Y);
                        const float ww = weight * wx[i + 1] * wy[j + 1] * (raw >= clip ? 1e-3f : 1.f);
                        N[ch3] += ww * (raw - r.black[s]) * gains[ch3];
                        D[ch3] += ww;
                    }
                }
            }
        }
        for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++) for (int c = 0; c < 3; c++) {
            size_t i = ((size_t)y * bw + x) * 3 + c;
            rgb[((size_t)y * stride + x) * 3 + c] = den[i] > 0 ? num[i] / den[i] : 0;
        }
    }

    // Full color at one pixel of the reference shot (Malvar's method), a fair stand-in for a normal photo.
    void demosaic(int x, int y, float* o) const {
        const Dng& r = *frames[ref].raw;
        auto p = [&](int i, int j) {
            int X = x + i, Y = y + j;
            if (X < 0) X = -X; if (Y < 0) Y = -Y;
            if (X >= w) X = 2 * w - 2 - X; if (Y >= h) Y = 2 * h - 2 - Y;
            return r.at(X, Y);
        };
        const int c = r.cfa[(y & 1) * 2 + (x & 1)];
        const float m = p(0, 0), h2 = p(-2, 0) + p(2, 0), v2 = p(0, -2) + p(0, 2);
        const float h1 = p(-1, 0) + p(1, 0), v1 = p(0, -1) + p(0, 1), dg = p(-1, -1) + p(1, -1) + p(-1, 1) + p(1, 1);
        if (c == 1) {
            const float across = (5 * m + 4 * h1 - h2 - dg + 0.5f * v2) / 8, along = (5 * m + 4 * v1 - v2 - dg + 0.5f * h2) / 8;
            const int side = r.cfa[(y & 1) * 2 + ((x + 1) & 1)];
            o[1] = m; o[side] = across; o[2 - side] = along;
        } else {
            o[c] = m;
            o[1] = (4 * m + 2 * (h1 + v1) - h2 - v2) / 8;
            o[2 - c] = (6 * m + 2 * dg - 1.5f * (h2 + v2)) / 8;
        }
    }

    void singleRows(int y0, int rows, int width, float* rgb) const {
        const float inv = (float)(1 / stats.scale);
        auto cubic = [](float t, float* k) {
            k[0] = ((-0.5f * t + 1) * t - 0.5f) * t; k[1] = (1.5f * t - 2.5f) * t * t + 1;
            k[2] = ((-1.5f * t + 2) * t + 0.5f) * t; k[3] = (0.5f * t - 0.5f) * t * t;
        };
        const int top = (int)std::floor((y0 + 0.5f) * inv - 0.5f) - 1;
        const int bottom = (int)std::floor((y0 + rows - 0.5f) * inv - 0.5f) + 2;
        std::vector<float> src((size_t)(bottom - top + 1) * w * 3);
        for (int y = top; y <= bottom; y++) for (int x = 0; x < w; x++)
            demosaic(x, std::clamp(y, 0, h - 1), &src[((size_t)(y - top) * w + x) * 3]);
        for (int y = 0; y < rows; y++) {
            const float sy = (y0 + y + 0.5f) * inv - 0.5f;
            const int iy = (int)std::floor(sy);
            float ky[4], kx[4];
            cubic(sy - iy, ky);
            for (int x = 0; x < width; x++) {
                const float sx = (x + 0.5f) * inv - 0.5f;
                const int ix = (int)std::floor(sx);
                cubic(sx - ix, kx);
                float s[3] = {0, 0, 0};
                for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) {
                    const float* q = &src[((size_t)(iy - 1 + j - top) * w + std::clamp(ix - 1 + i, 0, w - 1)) * 3];
                    const float k = ky[j] * kx[i];
                    for (int c = 0; c < 3; c++) s[c] += k * q[c];
                }
                for (int c = 0; c < 3; c++) rgb[((size_t)y * width + x) * 3 + c] = s[c];
            }
        }
    }
};

Merger::Merger() : p(new Impl) {}
Merger::~Merger() = default;
const MergeStats& Merger::stats() const { return p->stats; }

std::string Merger::prepare(const std::vector<Shot>& shots, double focalPx) {
    Impl& m = *p;
    std::string error;
    if (shots.empty()) return "This scan has no shots";

    // Reference: the position with the most other shots close by.
    std::map<int, const Shot*> first;
    for (auto& s : shots) first.insert({s.position, &s});
    int refPosition = 0;
    double best = -1;
    for (auto& [a, s] : first) {
        double score = 0;
        for (auto& [b, t] : first) {
            double dx = s->right - t->right, dy = s->up - t->up;
            score += std::exp(-(dx * dx + dy * dy) / 32);
        }
        if (score > best) { best = score; refPosition = a; }
    }
    const Shot& R = *first[refPosition];

    int last = -1;
    for (auto& s : shots) {
        Frame f;
        f.raw.reset(new Dng);
        if (!f.raw->open(s.file, error)) return error;
        f.position = s.position;
        f.sharpest = first[s.position] == &s;
        // Screen right is sensor +y, screen up is sensor +x, as in Tracker.
        const double px = focalPx / 2 / std::max(5.0, R.distance);
        f.hintX = (s.up - R.up) * px;
        f.hintY = (s.right - R.right) * px;
        if (&s == &R) last = (int)m.frames.size();
        m.frames.push_back(std::move(f));
    }
    m.ref = last;
    Frame& ref = m.frames[m.ref];
    m.w = ref.raw->w & ~1; m.h = ref.raw->h & ~1;
    m.hw = m.w / 2; m.hh = m.h / 2;
    m.cw = (m.hw + CELL - 1) / CELL + 1; m.ch = (m.hh + CELL - 1) / CELL + 1;
    for (auto& f : m.frames) if (f.raw->w != ref.raw->w || f.raw->h != ref.raw->h) return "The shots have different sizes";
    ref.used = true;
    m.stats.positions = (int)first.size();
    progress = 10;

    Img refContrast = contrast(halfLuma(*ref.raw));
    Pyramid pyr = pyramid(refContrast);
    Img quarter = box(pyr.l[1], 1);
    auto features = describe(quarter, corners(quarter), 0);

    std::vector<int> todo;
    for (int i = 0; i < (int)m.frames.size(); i++) if (i != m.ref) todo.push_back(i);
    std::atomic<int> done{0};
    std::vector<float> refCells[3];
    m.cellColors(ref, true, refCells);
    std::map<int, std::vector<int16_t>> views;
    for (auto& [q, s] : first) views[q];
    parallel((int)todo.size(), 6, [&](int i) {
        if (cancelled) return;
        Frame& f = m.frames[todo[i]];
        f.used = m.align(f, pyr, features);
        if (f.used) {
            std::vector<float> c[3];
            m.cellColors(f, false, c);
            for (int k = 0; k < 3; k++) {
                for (size_t q = 0; q < c[k].size(); q++) c[k][q] = c[k][q] > 0 && refCells[k][q] > 0 ? refCells[k][q] / c[k][q] : 0;
                f.gain[k] = m.smooth(c[k], 1.2f);
            }
            if (f.sharpest) {
                Img con = contrast(halfLuma(*f.raw));
                auto& v = views[f.position];
                v.assign((size_t)m.hw * m.hh, INT16_MIN);
                for (int y = 0; y < m.hh; y++) for (int x = 0; x < m.hw; x++) {
                    float a, b;
                    f.toFrame((float)x, (float)y, a, b);
                    if (a >= 1 && b >= 1 && a < m.hw - 2 && b < m.hh - 2)
                        v[(size_t)y * m.hw + x] = (int16_t)std::lround(std::clamp(con.bilinear(a, b), -1.f, 3.f) * 4096);
                }
            }
        }
        progress = 10 + 440 * ++done / (int)todo.size();
    });
    if (cancelled) return "Stopped";
    auto& rv = views[refPosition];
    rv.resize((size_t)m.hw * m.hh);
    for (size_t i = 0; i < rv.size(); i++) rv[i] = (int16_t)std::lround(refContrast.d[i] * 4096);
    for (auto it = views.begin(); it != views.end();) it = it->second.empty() ? views.erase(it) : std::next(it);
    // Burst mates borrow the trust map of their position, so they need it to exist.
    for (auto& f : m.frames) if (!views.count(f.position)) f.used = false;
    m.judge(views, refContrast);
    m.flatten();
    m.prepareColor();
    for (auto& f : m.frames) if (f.used) m.stats.framesUsed++;
    m.stats.positionsUsed = (int)views.size();
    m.stats.scale = m.stats.positionsUsed >= 6 ? 2 : m.stats.positionsUsed >= 2 ? 1.5 : 1;
    m.stats.height = (int)(m.w * m.stats.scale);
    m.stats.width = (int)(m.h * m.stats.scale);
    progress = 500;
    return "";
}

void Merger::render(bool merged, uint8_t* rgba, size_t strideBytes) {
    const Impl& m = *p;
    // Work in sensor orientation, then turn the result upright while writing it out.
    const int W = m.stats.height, H = m.stats.width, BAND = 128, PAD = 5;
    const int bands = (H + BAND - 1) / BAND;
    std::atomic<int> done{0};
    // Sharpening undoes lens blur but also raises noise. Merging lowers noise, so it can take more.
    const float sigma = 0.6f * (float)m.stats.scale;
    const float amount = merged ? 1 + std::min(2.5f, 0.35f * std::sqrt((float)m.stats.framesUsed)) : 1;
    float g[PAD + 1], gs = 0;
    for (int i = 0; i <= PAD; i++) { g[i] = std::exp(-i * i / (2 * sigma * sigma)); gs += i ? 2 * g[i] : g[i]; }
    for (float& v : g) v /= gs;
    parallel(bands, 16, [&](int b) {
        if (cancelled) return;
        const int y0 = b * BAND, y1 = std::min(H, y0 + BAND), t = std::max(0, y0 - PAD), rows = std::min(H, y1 + PAD) - t;
        std::vector<float> rgb((size_t)W * rows * 3), luma((size_t)W * rows), tmp((size_t)W * rows);
        if (merged) for (int x = 0; x < W; x += 128) m.block(x, t, std::min(128, W - x), rows, &rgb[(size_t)x * 3], W);
        else m.singleRows(t, rows, W, rgb.data());
        const float inv = (float)(1 / m.stats.scale);
        for (int y = 0; y < rows; y++) for (int x = 0; x < W; x++) {
            float* q = &rgb[((size_t)y * W + x) * 3];
            const float hx = x * inv / 2, hy = (t + y) * inv / 2;
            float c[3];
            for (int k = 0; k < 3; k++) c[k] = q[k] * m.cell(m.flat[k], hx, hy);
            for (int k = 0; k < 3; k++) {
                float v = (float)(m.color[k * 3] * c[0] + m.color[k * 3 + 1] * c[1] + m.color[k * 3 + 2] * c[2]);
                q[k] = m.curve[(int)(std::clamp(v, 0.f, 1.f) * 4096)];
            }
            luma[(size_t)y * W + x] = 0.25f * q[0] + 0.6f * q[1] + 0.15f * q[2];
        }
        for (int y = 0; y < rows; y++) for (int x = 0; x < W; x++) {
            float s = 0;
            for (int i = -PAD; i <= PAD; i++) s += g[std::abs(i)] * luma[(size_t)y * W + std::clamp(x + i, 0, W - 1)];
            tmp[(size_t)y * W + x] = s;
        }
        for (int y = y0 - t; y < y1 - t; y++) for (int x = 0; x < W; x++) {
            float s = 0;
            for (int i = -PAD; i <= PAD; i++) s += g[std::abs(i)] * tmp[(size_t)std::clamp(y + i, 0, rows - 1) * W + x];
            const float add = amount * (luma[(size_t)y * W + x] - s);
            const float* q = &rgb[((size_t)y * W + x) * 3];
            uint8_t* o = rgba + (size_t)x * strideBytes + (size_t)(H - 1 - (y + t)) * 4;
            for (int k = 0; k < 3; k++) o[k] = (uint8_t)std::lround(std::clamp(q[k] + add, 0.f, 1.f) * 255);
            o[3] = 255;
        }
        const int n = ++done;
        progress = merged ? 500 + 350 * n / bands : 900 + 50 * n / bands;
    });
}
