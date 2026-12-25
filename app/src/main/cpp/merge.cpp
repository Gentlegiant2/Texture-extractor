#include "merge.h"

#include "dng.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <random>
#include <thread>
#include <mutex>
#include <numeric>
#include <fstream>

// Coordinates: "full" is RAW pixels. "half" is the 2x2-binned image, where full = 2 * half + 0.5.
// The canvas is the whole scanned area, in half pixels of the reference shot, shifted so it starts at 0.
namespace {

constexpr int NODE = 16;      // Spacing of the local alignment grid, in half pixels.
#ifdef MERGE_LOG
const bool LOG = getenv("SHINE") != nullptr;
#else
constexpr bool LOG = false;
#endif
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

// ---- Homography ----

using Mat = std::array<double, 9>;

inline bool apply(const Mat& m, double x, double y, double& u, double& v) {
    double w = m[6] * x + m[7] * y + m[8];
    if (w < 1e-6) { u = v = -1e6; return false; }
    u = (m[0] * x + m[1] * y + m[2]) / w;
    v = (m[3] * x + m[4] * y + m[5]) / w;
    return true;
}

Mat mul(const Mat& a, const Mat& b) {
    Mat o{};
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) for (int k = 0; k < 3; k++) o[i * 3 + j] += a[i * 3 + k] * b[k * 3 + j];
    return o;
}

Mat inverse(const Mat& m) {
    Mat o = {m[4] * m[8] - m[5] * m[7], m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4],
             m[5] * m[6] - m[3] * m[8], m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5],
             m[3] * m[7] - m[4] * m[6], m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3]};
    const double d = o[8];   // Any scale works, so keep the last entry at 1.
    if (std::fabs(d) > 1e-12) for (double& v : o) v /= d;
    return o;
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

// Returns the matches that agree on one homography.
std::vector<Match> ransac(const std::vector<Match>& m, int w, int h) {
    if (m.size() < 12) return {};
    Mat best{};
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
    std::vector<Match> out;
    if (most >= 8) for (int i : inliers(best, tol)) out.push_back(m[i]);
    return out;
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

// Lens distortion in half pixels. "Straight" is what a perfect lens would have drawn.
struct Bend {
    double f = 1414, cx = 0, cy = 0, k[5] = {0, 0, 0, 0, 0}, most = 4;
    bool on = false;

    void toRaw(double& u, double& v) const {
        if (!on) return;
        const double x = (u - cx) / f, y = (v - cy) / f, r = std::min(x * x + y * y, most);
        const double s = 1 + r * (k[0] + r * (k[1] + r * k[2]));
        u = cx + f * (x * s + 2 * k[3] * x * y + k[4] * (r + 2 * x * x));
        v = cy + f * (y * s + 2 * k[4] * x * y + k[3] * (r + 2 * y * y));
    }
    void toStraight(double& u, double& v) const {
        if (!on) return;
        const double u0 = u, v0 = v;
        for (int i = 0; i < 12; i++) {
            double a = u, b = v;
            toRaw(a, b);
            u += u0 - a; v += v0 - b;
        }
    }
};

struct Frame {
    std::unique_ptr<Dng> raw;
    int position = 0;
    double hintX = 0, hintY = 0;      // Expected content shift from the reference, in half pixels.
    bool sharpest = false, used = false;
    Mat H{1, 0, 0, 0, 1, 0, 0, 0, 1}; // Canvas to straight frame, in half pixels.
    int ox = 0, oy = 0, bw = 0, bh = 0;  // The part of the canvas this frame covers. ox and oy are multiples of NODE.
    Flow flow;                        // Local corrections, relative to (ox, oy).
    const Bend* bend = nullptr;
    std::vector<float> gain[3];       // Evens out this frame's lighting, per canvas cell.
    std::shared_ptr<const Img> flash; // New method: how much of each spot's light came from the flash, at quarter size.

    inline void toFrame(float hx, float hy, float& u, float& v) const {
        float fx, fy;
        flow.at(hx - ox, hy - oy, fx, fy);
        double a, b;
        if (apply(H, hx + fx, hy + fy, a, b)) bend->toRaw(a, b);
        u = (float)a; v = (float)b;
    }
    bool covers(float x0, float y0, float x1, float y1) const {
        return used && x1 >= ox && y1 >= oy && x0 < ox + bw && y0 < oy + bh;
    }
};

// The frame as seen from the canvas, for the part it covers.
Img warp(const Img& src, const Frame& f) {
    Img o(f.bw, f.bh);
    parallel(f.bh, 16, [&](int y) {
        for (int x = 0; x < f.bw; x++) {
            float u, v;
            f.toFrame((float)(x + f.ox), (float)(y + f.oy), u, v);
            o.at(x, y) = src.bilinear(u, v);
        }
    });
    return o;
}

inline float toSrgb(float v) {
    v = std::clamp(v, 0.f, 1.f);
    return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
}

struct View { int x0 = 0, y0 = 0, w = 0, h = 0; std::vector<int16_t> d; std::vector<uint8_t> trust; Img detail; };
constexpr int16_t NONE = INT16_MIN;

} // namespace

struct Merger::Impl {
    MergeStats stats;
    std::vector<Frame> frames;
    int ref = -1;
    int w = 0, h = 0, hw = 0, hh = 0;   // One RAW frame, full and half size.
    int CW = 0, CH = 0, cw = 0, ch = 0; // Canvas in half pixels and in cells.
    std::map<int, View> views;          // Per position.
    Img mosaic;                         // Contrast image of everything placed so far.
    std::vector<uint8_t> filled;
    std::vector<float> depth;           // How many frames cover each cell.
    std::vector<uint8_t> seen;          // How many frames cover each cell, unsmoothed.
    std::array<std::vector<float>, 3> surface;  // Even-lit color of each cell.
    std::array<std::vector<float>, 3> chroma;   // The same, smoothed and without holes, to repair blown-out spots.
    Img haze;                           // Glare left in the merged color, on the working grid, in RAW units of green.
    double neutral[3] = {1, 1, 1};      // What white light looks like to the camera, next to green.
    Img evenLight;                      // Per canvas half pixel: removes leftover shading from the merged color.
    Img rough;                          // Roughness, one value for every 2 x 2 canvas half pixels.
    std::vector<float> white;           // Brightness of each cell's own color, where 1 is a white surface.
    double flashX = 0, flashY = 0;      // Flash next to the lens, in scan distances.
    double shiny = 0;                   // Share of the scan that glares enough to disturb the relief.
    std::vector<int> lightHeads;        // Sharpest frame of each position, with its average colors per cell.
    std::vector<std::vector<float>> lightCells;
    Img relief;                         // Height in canvas half pixels, positive towards the camera.
    Bend bend;
    // How far the light can be trusted to show the surface: 1 when the flash does most of the lighting, 0 when the room
    // light drowns it. Shine and fine relief are calmed down with it, or they would be noise.
    float flashTrust = 1;
    float agree = 0;                    // How alike the relief from two halves of the photos is (correlation).
    double focalHalf = 1414;
    double refDistanceMm = 150;
    bool newMethod = true;
    bool flash = true;                  // False: the photos were lit by the room alone.
    double color[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::vector<float> curve;

    bool inside(const Frame& f, float x, float y, float margin) const {
        float u, v;
        f.toFrame(x, y, u, v);
        return u >= margin && v >= margin && u < hw - 1 - margin && v < hh - 1 - margin;
    }

    // ---- Rough placement: match every shot with its neighbours, then settle all of them together ----

    struct Spot { Img quarter; std::vector<std::pair<float, float>> pts; std::vector<Feature> features; };
    struct Link { int a, b; std::vector<Match> m; };   // Matches run from a to b, in quarter pixels.

    Spot describeFrame(const Frame& f) const {
        Spot s;
        s.quarter = box(down(contrast(halfLuma(*f.raw))), 1);
        s.pts = corners(s.quarter);
        s.features = describe(s.quarter, s.pts, 0);
        return s;
    }

    static constexpr size_t NEED = 20;

    // Matches are found in the RAW pictures. This moves them to where a perfect lens would have put them.
    static std::vector<Match> straighten(std::vector<Match> m, const Bend& b) {
        auto one = [&](double& x, double& y) {
            double u = 2 * x + 0.5, v = 2 * y + 0.5;
            b.toStraight(u, v);
            x = (u - 0.5) / 2; y = (v - 0.5) / 2;
        };
        for (auto& q : m) { one(q.x, q.y); one(q.u, q.v); }
        return m;
    }

    // The straight outline of a frame, in half pixels: corners and edge middles.
    std::vector<std::pair<double, double>> outline() const {
        std::vector<std::pair<double, double>> o;
        for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) {
            double u = i * hw / 2.0, v = j * hh / 2.0;
            bend.toStraight(u, v);
            o.push_back({u, v});
        }
        return o;
    }

    std::vector<Match> link(const Frame& a, const Spot& sa, const Frame& b, const Spot& sb, bool thorough) const {
        const int qw = sa.quarter.w, qh = sa.quarter.h;
        const double hx = (b.hintX - a.hintX) / 2, hy = (b.hintY - a.hintY) / 2;
        auto best = ransac(match(sa.features, sb.features, hx, hy, qw * 0.2), qw, qh);
        if (best.size() >= NEED || !thorough) return best;
        auto attempt = [&](double turn) {
            auto m = ransac(match(sa.features, turn == 0 ? sb.features : describe(sb.quarter, sb.pts, turn), 0, 0, 0), qw, qh);
            if (m.size() > best.size()) best = std::move(m);
        };
        attempt(0);
        // The phone may have been turned between shots.
        for (int k = 1; k <= 6 && best.size() < NEED; k++) {
            attempt(k * M_PI / 6);
            if (best.size() < NEED && k < 6) attempt(-k * M_PI / 6);
        }
        return best;
    }

    // Sets H for every frame it can place and sizes the canvas. "heads" are the sharpest frames of each position.
    std::vector<int> place(const std::vector<int>& heads, const std::vector<Spot>& spots, const std::atomic<bool>& stop) {
        const int K = (int)heads.size();
        int root = 0;
        for (int i = 0; i < K; i++) if (heads[i] == ref) root = i;
        std::vector<std::pair<int, int>> pairs;
        for (int i = 0; i < K; i++) {
            std::vector<std::pair<double, int>> near;
            for (int j = 0; j < K; j++) if (j != i)
                near.push_back({std::hypot(frames[heads[i]].hintX - frames[heads[j]].hintX, frames[heads[i]].hintY - frames[heads[j]].hintY), j});
            std::sort(near.begin(), near.end());
            for (int n = 0; n < std::min(8, (int)near.size()); n++) pairs.push_back(std::minmax(i, near[n].second));
            if (i) pairs.push_back({i - 1, i});
        }
        std::sort(pairs.begin(), pairs.end());
        pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
        std::vector<Link> links(pairs.size());
        parallel((int)pairs.size(), 16, [&](int i) {
            if (stop) return;
            auto [a, b] = pairs[i];
            links[i] = {a, b, link(frames[heads[a]], spots[a], frames[heads[b]], spots[b], false)};
        });

        const int qw = spots[root].quarter.w, qh = spots[root].quarter.h;
        // Use the reported distortion only if flat views really fit each other better with it.
        auto misfit = [&](bool on) {
            Bend b = bend;
            b.on = on;
            std::vector<double> e;
            for (auto& l : links) if (l.m.size() >= 2 * NEED) {
                const auto m = straighten(l.m, b);
                std::vector<int> all(m.size());
                for (size_t i = 0; i < m.size(); i++) all[i] = (int)i;
                Mat h;
                if (!fit(m, all, qw, h)) continue;
                for (auto& q : m) { double u, v; if (apply(h, q.x, q.y, u, v)) e.push_back(std::hypot(u - q.u, v - q.v)); }
            }
            if (e.size() < 100) return -1.0;
            std::nth_element(e.begin(), e.begin() + e.size() / 2, e.end());
            return e[e.size() / 2];
        };
        if (bend.on) {
            const double with = misfit(true), without = misfit(false);
            bend.on = with >= 0 && with < without;
        }
        stats.lensCorrected = bend.on;
        for (auto& l : links) l.m = straighten(std::move(l.m), bend);
        std::vector<Mat> G(K);          // Frame to reference, in quarter pixels.
        std::vector<char> placed(K, 0), tried(K, 0);
        G[root] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        placed[root] = 1;
        // Where the already placed neighbours say this frame's points belong.
        auto targets = [&](int k) {
            std::vector<Match> t;
            for (auto& l : links) {
                if (l.m.size() < NEED || (l.a != k && l.b != k)) continue;
                const int o = l.a == k ? l.b : l.a;
                if (!placed[o]) continue;
                for (auto& m : l.m) {
                    double x, y, sx = l.a == k ? m.x : m.u, sy = l.a == k ? m.y : m.v;
                    if (apply(G[o], l.a == k ? m.u : m.x, l.a == k ? m.v : m.y, x, y)) t.push_back({sx, sy, x, y});
                }
            }
            return t;
        };
        auto settle = [&](int k) {
            auto t = targets(k);
            Mat g;
            if (t.size() < NEED) return false;
            std::vector<int> all(t.size());
            for (size_t i = 0; i < t.size(); i++) all[i] = (int)i;
            if (!fit(t, all, qw, g) || !plausible(g, qw, qh)) return false;
            // Refit without the points that disagree.
            std::vector<int> good;
            for (int i : all) {
                double u, v;
                if (apply(g, t[i].x, t[i].y, u, v) && std::hypot(u - t[i].u, v - t[i].v) < 5) good.push_back(i);
            }
            if (good.size() < NEED || !fit(t, good, qw, g) || !plausible(g, qw, qh)) return false;
            G[k] = g;
            return true;
        };
        std::vector<int> order = {root};
        for (;;) {
            int next = -1;
            size_t most = NEED - 1;
            for (int k = 0; k < K; k++) if (!placed[k] && !(tried[k] & 1)) {
                size_t n = targets(k).size();
                if (n > most) { most = n; next = k; }
            }
            if (next >= 0) {
                if (settle(next)) { placed[next] = 1; order.push_back(next); std::fill(tried.begin(), tried.end(), 0); }
                else tried[next] |= 1;
                continue;
            }
            // Nothing connects any more. Search harder for one stray shot against its nearest placed neighbours.
            for (int k = 0; k < K; k++) if (!placed[k] && !(tried[k] & 2)) { next = k; break; }
            if (next < 0 || stop) break;
            tried[next] |= 2;
            std::vector<std::pair<double, int>> near;
            for (int o : order) near.push_back({std::hypot(frames[heads[o]].hintX - frames[heads[next]].hintX, frames[heads[o]].hintY - frames[heads[next]].hintY), o});
            std::sort(near.begin(), near.end());
            const int n = std::min(3, (int)near.size());
            std::vector<Link> extra(n);
            parallel(n, 3, [&](int i) {
                const int o = near[i].second;
                extra[i] = {o, next, link(frames[heads[o]], spots[o], frames[heads[next]], spots[next], true)};
            });
            bool any = false;
            for (auto& l : extra) if (l.m.size() >= NEED) { l.m = straighten(std::move(l.m), bend); links.push_back(std::move(l)); any = true; }
            if (any) tried[next] &= ~1;
        }
        // Spread the leftover error evenly instead of letting it pile up along the chain.
        for (int it = 0; it < 12; it++) for (int k : order) if (k != root) settle(k);

        // Canvas: everything the placed shots saw, dropping the farthest ones if it gets too large.
        double x0, y0, x1, y1;
        for (;;) {
            x0 = y0 = 1e9; x1 = y1 = -1e9;
            for (int k : order) for (auto [u, v] : outline()) {
                double x, y;
                apply(G[k], (u - 0.5) / 2, (v - 0.5) / 2, x, y);
                x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y);
            }
            if ((x1 - x0) * (y1 - y0) <= 6.0 * qw * qh || order.size() < 2) break;
            int worst = 1; double far = -1;
            for (int i = 1; i < (int)order.size(); i++) {
                double x, y;
                apply(G[order[i]], qw / 2.0, qh / 2.0, x, y);
                const double d = std::hypot((x - qw / 2.0) / qw, (y - qh / 2.0) / qh);
                if (d > far) { far = d; worst = i; }
            }
            order.erase(order.begin() + worst);
        }
        // Whole numbers of half pixels, so the reference lines up exactly.
        const int left = (int)std::floor(2 * x0), up = (int)std::floor(2 * y0);
        CW = ((int)std::ceil(2 * x1) - left) & ~1; CH = ((int)std::ceil(2 * y1) - up) & ~1;
        cw = (CW + CELL - 1) / CELL + 1; ch = (CH + CELL - 1) / CELL + 1;
        const Mat S = {2, 0, 0.5, 0, 2, 0.5, 0, 0, 1}, Si = {0.5, 0, -0.25, 0, 0.5, -0.25, 0, 0, 1};
        for (int k : order)
            frames[heads[k]].H = mul(k == root ? Mat{1, 0, 0, 0, 1, 0, 0, 0, 1} : mul(mul(S, inverse(G[k])), Si),
                                     {1, 0, (double)left, 0, 1, (double)up, 0, 0, 1});
        return order;
    }

    // Works out which part of the canvas a frame covers and gives it an empty correction grid.
    void window(Frame& f) const {
        const Mat G = inverse(f.H);
        double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
        for (auto [u, v] : outline()) {
            double x, y;
            apply(G, u, v, x, y);
            x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y);
        }
        const int m = 24;
        f.ox = std::clamp((int)x0 - m, 0, CW - 2) / NODE * NODE;
        f.oy = std::clamp((int)y0 - m, 0, CH - 2) / NODE * NODE;
        f.bw = std::clamp((int)x1 + m, f.ox + 2, CW) - f.ox;
        f.bh = std::clamp((int)y1 + m, f.oy + 2, CH) - f.oy;
        f.flow.w = f.bw / NODE + 2; f.flow.h = f.bh / NODE + 2;
        const size_t n = (size_t)f.flow.w * f.flow.h;
        f.flow.x.assign(n, 0); f.flow.y.assign(n, 0); f.flow.ok.assign(n, 0);
    }

    // ---- Precise placement against the mosaic ----

    bool align(Frame& f, const Img& con) const {
        Flow& w = f.flow;
        const int n = w.w * w.h;
        Img under(f.bw, f.bh);
        for (int y = 0; y < f.bh; y++)
            std::copy_n(&mosaic.d[(size_t)(y + f.oy) * CW + f.ox], f.bw, &under.d[(size_t)y * f.bw]);
        const Pyramid R = pyramid(std::move(under));
        auto known = [&](int x, int y) { return x >= 0 && y >= 0 && x < CW && y < CH && filled[(size_t)y * CW + x]; };
        // Both the frame and the mosaic must have picture around this grid point.
        auto usable = [&](int x, int y, int m) {
            const int X = x * NODE + f.ox, Y = y * NODE + f.oy;
            return inside(f, (float)X, (float)Y, (float)m) && known(X - m, Y - m) && known(X + m, Y - m) &&
                   known(X - m, Y + m) && known(X + m, Y + m);
        };
        Pyramid P = pyramid(warp(con, f));
        parallel(w.h, 16, [&](int y) {
            for (int x = 0; x < w.w; x++) {
                const int k = y * w.w + x, cx = x * NODE / 4, cy = y * NODE / 4;
                if (!usable(x, y, 24)) continue;
                float best = 0.3f; int bx = 0, by = 0; bool any = false;
                for (int j = -5; j <= 5; j++) for (int i = -5; i <= 5; i++) {
                    float s = ncc(R.l[2], P.l[2], cx, cy, i, j, 5) - 0.01f * std::hypot((float)i, (float)j);
                    if (s > best) { best = s; bx = i; by = j; any = true; }
                }
                if (any) { w.x[k] = bx * 4.f; w.y[k] = by * 4.f; w.ok[k] = 1; }
            }
        });
        clean(w, 8);
        const int radius[2] = {8, 11};
        for (int level = 1; level >= 0; level--) {
            const float s = level ? 2.f : 1.f;
            const Flow start = w;       // Bounds are judged from fixed positions, so threads do not affect each other.
            std::vector<char> ok(n);
            for (int y = 0; y < w.h; y++) for (int x = 0; x < w.w; x++) ok[y * w.w + x] = usable(x, y, 12);
            parallel(w.h, 16, [&](int y) {
                for (int x = 0; x < w.w; x++) {
                    const int k = y * w.w + x;
                    w.ok[k] = 0;
                    if (!ok[k]) continue;
                    float dx = start.x[k] / s, dy = start.y[k] / s;
                    float c = refine(R.l[level], P.l[level], x * NODE / s, y * NODE / s, radius[1 - level], dx, dy, 4);
                    if (c > 0.35f) { w.x[k] = dx * s; w.y[k] = dy * s; w.ok[k] = c; }
                }
            });
            clean(w, level ? 4 : 2);
        }
        // Once more from the warped position, which removes the error left by relief inside each patch.
        const Img again = warp(con, f);
        Flow extra = w;
        std::atomic<int> good{0}, seen{0};
        parallel(w.h, 16, [&](int y) {
            for (int x = 0; x < w.w; x++) {
                const int k = y * w.w + x;
                extra.x[k] = extra.y[k] = extra.ok[k] = 0;
                if (!usable(x, y, 10)) continue;
                seen++;
                float dx = 0, dy = 0, c = refine(R.l[0], again, (float)x * NODE, (float)y * NODE, 9, dx, dy, 2);
                if (c > 0.4f) { extra.x[k] = dx; extra.y[k] = dy; extra.ok[k] = c; good++; }
            }
        });
        clean(extra, 1);
        for (int k = 0; k < n; k++) { w.x[k] += extra.x[k]; w.y[k] += extra.y[k]; w.ok[k] = extra.ok[k]; }
        return seen > n * 0.06 && good > seen * 0.35;
    }

    // Adds a placed frame to the mosaic where nothing is there yet, and keeps its picture for judging.
    void lay(const Frame& f, const Img& con) {
        const Img a = warp(con, f);
        View& v = views[f.position];
        v.x0 = f.ox; v.y0 = f.oy; v.w = f.bw; v.h = f.bh;
        v.d.assign((size_t)v.w * v.h, NONE);
        parallel(v.h, 16, [&](int y) {
            for (int x = 0; x < v.w; x++) {
                if (!inside(f, (float)(x + v.x0), (float)(y + v.y0), 2)) continue;
                const float p = a.at(x, y);
                v.d[(size_t)y * v.w + x] = (int16_t)std::lround(p * 4096);
                const size_t q = (size_t)(y + v.y0) * CW + x + v.x0;
                if (!filled[q]) { filled[q] = 1; mosaic.d[q] = p; }
            }
        });
    }

    // ---- Lighting ----

    // Blown-out pixels have lost their color: green fills up first, and white balance then turns the spot purple. So all
    // colors of such a spot are always dropped together. a and b count half pixels.
    static bool blown(const Dng& r, int a, int b) {
        const float clip = r.white * 0.98f;
        return r.raw(2 * a, 2 * b) >= clip || r.raw(2 * a + 1, 2 * b) >= clip || r.raw(2 * a, 2 * b + 1) >= clip || r.raw(2 * a + 1, 2 * b + 1) >= clip;
    }

    // For a spot that no frame saw without blowing out: the surface's own color there, as bright as the brightest channel
    // says. share is how much of c came from blown-out pixels. hx and hy are canvas half pixels.
    void recover(float hx, float hy, float share, float* c) const {
        float s[3], level = 0;
        for (int k = 0; k < 3; k++) {
            s[k] = std::max(cell(chroma[k], hx, hy), 1e-3f);
            level = std::max(level, c[k] / s[k]);
        }
        level = std::min(level, 2.5f);
        for (int k = 0; k < 3; k++) c[k] += share * (s[k] * level - c[k]);
    }

    // Average level of each color in every canvas cell.
    void cellColors(const Frame& f, std::vector<float> out[3]) const {
        for (int c = 0; c < 3; c++) out[c].assign((size_t)cw * ch, 0);
        const Dng& r = *f.raw;
        for (int cy = f.oy / CELL; cy < ch && cy * CELL <= f.oy + f.bh + CELL; cy++)
            for (int cx = f.ox / CELL; cx < cw && cx * CELL <= f.ox + f.bw + CELL; cx++) {
                double sum[3] = {0, 0, 0}, cnt[3] = {0, 0, 0};
                int all = 0, kept = 0;
                for (int j = 0; j < CELL; j++) for (int i = 0; i < CELL; i++) {
                    float x = cx * CELL + i - CELL / 2.f, y = cy * CELL + j - CELL / 2.f, u, v;
                    if (x < 0 || y < 0 || x >= CW || y >= CH) continue;
                    f.toFrame(x, y, u, v);
                    int a = (int)std::lround(u), b = (int)std::lround(v);
                    if (a < 0 || b < 0 || a >= hw || b >= hh) continue;
                    all++;
                    if (blown(r, a, b)) continue;
                    kept++;
                    for (int q = 0; q < 4; q++) {
                        int c = r.cfa[q];
                        sum[c] += r.at(2 * a + (q & 1), 2 * b + (q >> 1)); cnt[c]++;
                    }
                }
                // Mostly blown out: the frame sees the cell, but says nothing about its color.
                const bool glared = all > 200 && kept * 5 < all * 2;
                for (int c = 0; c < 3; c++) {
                    if (glared) out[c][(size_t)cy * cw + cx] = -1;
                    else if (cnt[c] > 200) out[c][(size_t)cy * cw + cx] = (float)std::max(sum[c] / cnt[c], 0.5);
                }
            }
    }

    // Smooths a per-cell map, ignoring cells marked 0, and fills those from their neighbours.
    std::vector<float> smooth(const std::vector<float>& a, float sigma) const {
        std::vector<float> o(a.size(), 1);
        for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) {
            for (float s = sigma; s < 10; s *= 2) {
                int r = (int)std::ceil(2.5f * s);
                double sum = 0, wt = 0;
                for (int j = std::max(0, y - r); j <= std::min(ch - 1, y + r); j++)
                    for (int i = std::max(0, x - r); i <= std::min(cw - 1, x + r); i++) if (a[(size_t)j * cw + i] > 0) {
                        double k = std::exp(-((i - x) * (i - x) + (j - y) * (j - y)) / (2.0 * s * s));
                        sum += k * a[(size_t)j * cw + i]; wt += k;
                    }
                if (wt > 0.3) { o[(size_t)y * cw + x] = (float)(sum / wt); break; }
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
    void light() {
        std::vector<int> used;
        for (int i = 0; i < (int)frames.size(); i++) if (frames[i].used) used.push_back(i);
        std::vector<std::array<std::vector<float>, 3>> cells(frames.size());
        parallel((int)used.size(), 16, [&](int i) { cellColors(frames[used[i]], cells[used[i]].data()); });
        depth.assign((size_t)cw * ch, 0);
        for (int i : used) for (size_t q = 0; q < depth.size(); q++) if (cells[i][1][q] != 0) depth[q]++;

        std::vector<int> heads;
        int home = 0;
        for (int i : used) if (frames[i].sharpest) { if (i == ref) home = (int)heads.size(); heads.push_back(i); }
        const int T = 14, K = (int)heads.size(), N = T + K;
        auto terms = [&](double x, double y, double* t) {
            x = 2 * x / hw - 1; y = 2 * y / hh - 1;
            int n = 0;
            for (int d = 1; d <= 4; d++) for (int i = 0; i <= d; i++) t[n++] = std::pow(x, d - i) * std::pow(y, i);
        };
        struct Obs { int view, cell; float weight; double t[14]; double v[3]; };
        std::vector<Obs> obs;
        for (int k = 0; k < K; k++) {
            const Frame& f = frames[heads[k]];
            const auto& c = cells[heads[k]];
            for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) {
                size_t q = (size_t)y * cw + x;
                if (c[0][q] <= 0 || c[1][q] <= 0 || c[2][q] <= 0) continue;
                Obs o;
                float u, v;
                f.toFrame(std::min(x * CELL, CW - 1), std::min(y * CELL, CH - 1), u, v);
                u = std::clamp(u, 0.f, hw - 1.f); v = std::clamp(v, 0.f, hh - 1.f);
                o.view = k; o.cell = (int)q;
                o.weight = 0.02f + std::min({u, v, hw - 1 - u, hh - 1 - v}) / hh;
                terms(u, v, o.t);
                for (int i = 0; i < 3; i++) o.v[i] = std::log(c[i][q]);
                obs.push_back(o);
            }
        }
        lightHeads = heads;
        for (int i : heads) lightCells.push_back(cells[i][1]);
        std::vector<double> normal((size_t)N * N, 0);
        for (auto& o : obs) {
            const int g = T + o.view;
            for (int i = 0; i < T; i++) {
                for (int j = 0; j < T; j++) normal[i * N + j] += o.t[i] * o.t[j];
                normal[i * N + g] += o.t[i];
                normal[g * N + i] += o.t[i];
            }
            normal[g * N + g] += 1;
        }
        for (int i = 0; i < N; i++) normal[i * N + i] += i < T ? 1e-3 * obs.size() : 1e-6;
        std::array<std::vector<float>, 3> target;
        std::vector<float> trusted(obs.size());
        for (size_t i = 0; i < obs.size(); i++) trusted[i] = obs[i].weight;
        for (int c : {1, 0, 2}) {      // Green first: it decides which views glare.
            std::vector<double> albedo((size_t)cw * ch, 0), x(N, 0);
            auto even = [&](const Obs& o) {
                double y = o.v[c] - x[T + o.view];
                for (int i = 0; i < T; i++) y -= x[i] * o.t[i];
                return y;
            };
            for (int it = 0; it < 60; it++) {
                std::vector<double> a = normal, b(N, 0);
                for (auto& o : obs) {
                    double y = o.v[c] - albedo[o.cell];
                    for (int i = 0; i < T; i++) b[i] += o.t[i] * y;
                    b[T + o.view] += y;
                }
                if (!solve(a, b, N)) break;
                x = b;
                // The small pull towards zero settles what the shots cannot: with one view, assume an even surface.
                std::vector<double> s(albedo.size(), 0), n(albedo.size(), 0.3);
                for (auto& o : obs) { s[o.cell] += even(o); n[o.cell]++; }
                for (size_t i = 0; i < s.size(); i++) albedo[i] = s[i] / n[i];
            }
            std::vector<double> s(albedo.size(), 0), n(albedo.size(), 0);
            // Glare only ever adds light, so a view that shows a spot brighter than the others do is not believed. The
            // flash's glare sits near the middle of the picture, where a view would otherwise count the most.
            if (c == 1) for (int round = 0; round < 4; round++) {
                std::fill(s.begin(), s.end(), 0); std::fill(n.begin(), n.end(), 0);
                for (size_t k = 0; k < obs.size(); k++) { s[obs[k].cell] += trusted[k] * even(obs[k]); n[obs[k].cell] += trusted[k]; }
                for (size_t k = 0; k < obs.size(); k++) {
                    const double over = std::max(0.0, even(obs[k]) - s[obs[k].cell] / n[obs[k].cell]) / 0.07;
                    trusted[k] = (float)(obs[k].weight / (1 + over * over * over * over));
                }
                std::fill(s.begin(), s.end(), 0); std::fill(n.begin(), n.end(), 0);
            }
            for (size_t k = 0; k < obs.size(); k++) { s[obs[k].cell] += trusted[k] * even(obs[k]); n[obs[k].cell] += trusted[k]; }
            target[c].assign(albedo.size(), 0);
            for (size_t i = 0; i < s.size(); i++) if (n[i] > 0) target[c][i] = (float)std::exp(s[i] / n[i] + x[T + home]);
        }
        parallel((int)used.size(), 16, [&](int i) {
            for (int c = 0; c < 3; c++) {
                auto& v = cells[used[i]][c];
                for (size_t q = 0; q < v.size(); q++) v[q] = v[q] > 0 && target[c][q] > 0 ? target[c][q] / v[q] : 0;
                frames[used[i]].gain[c] = smooth(v, 1.2f);
            }
        });
        seen.resize(depth.size());
        for (size_t i = 0; i < depth.size(); i++) seen[i] = (uint8_t)std::min(255.f, depth[i]);
        surface = target;
        for (int c = 0; c < 3; c++) chroma[c] = smooth(target[c], 1.2f);
        for (float& d : depth) d = std::max(d, 1.f);
        depth = smooth(depth, 2);
    }

    // Compares every position with the typical (median) view, so glare and misaligned spots lose their vote.
    void judge() {
        std::vector<View*> v;
        for (auto& [p, x] : views) v.push_back(&x);
        const size_t n = (size_t)CW * CH;
        Img& m = mosaic;
        parallel(CH, 64, [&](int y) {
            std::vector<int16_t> s;
            for (int x = 0; x < CW; x++) {
                s.clear();
                for (View* q : v) {
                    const int a = x - q->x0, b = y - q->y0;
                    if (a < 0 || b < 0 || a >= q->w || b >= q->h) continue;
                    const int16_t p = q->d[(size_t)b * q->w + a];
                    if (p != NONE) s.push_back(p);
                }
                if (s.size() < 3) continue;
                std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
                m.at(x, y) = s[s.size() / 2] / 4096.f;
            }
        });
        Img energy = box(m, 2);
        for (size_t i = 0; i < n; i++) { float e = m.d[i] - energy.d[i]; energy.d[i] = e * e; }
        energy = box(energy, 12);
        // Detail of the sharpest view at each spot, on a coarse grid. Glare is detail too, so there is a limit.
        const int GW = CW / 8 + 1, GH = CH / 8 + 1;
        Img keen(GW, GH);
        std::mutex lock;
        parallel((int)v.size(), 4, [&](int k) {
            View& q = *v[k];
            const size_t c = (size_t)q.w * q.h;
            Img a(q.w, q.h), diff(q.w, q.h);
            for (int y = 0; y < q.h; y++) for (int x = 0; x < q.w; x++) {
                const size_t i = (size_t)y * q.w + x;
                const float mid = m.at(x + q.x0, y + q.y0);
                a.d[i] = q.d[i] == NONE ? mid : q.d[i] / 4096.f;
                diff.d[i] = a.d[i] - mid;
            }
            Img e = box(a, 2);
            for (size_t i = 0; i < c; i++) { float t = a.d[i] - e.d[i]; e.d[i] = t * t; }
            e = box(e, 12);
            diff = box(diff, 1);
            {
                std::lock_guard<std::mutex> hold(lock);
                for (int y = 0; y < q.h; y += 4) for (int x = 0; x < q.w; x += 4) {
                    const size_t i = (size_t)y * q.w + x;
                    if (q.d[i] == NONE) continue;
                    float& t = keen.at((x + q.x0) / 8, (y + q.y0) / 8);
                    t = std::max(t, std::min(e.d[i], 1.6f * energy.at(x + q.x0, y + q.y0)));
                }
            }
            q.trust.assign(c, 0);
            for (int y = 0; y < q.h; y++) for (int x = 0; x < q.w; x++) {
                const size_t i = (size_t)y * q.w + x;
                if (q.d[i] == NONE) continue;
                const float em = energy.at(x + q.x0, y + q.y0);
                const float r = diff.d[i] / (0.02f + 1.5f * std::sqrt(em));
                // Out of focus parts would only blur the result.
                const float focus = std::clamp(e.d[i] / (em + 1e-7f), 0.f, 1.f);
                q.trust[i] = (uint8_t)std::lround(255 * std::exp(-r * r) * focus);
            }
            std::vector<int16_t>().swap(q.d);
            q.detail = Img((q.w + 7) / 8, (q.h + 7) / 8);
            for (int y = 0; y < q.detail.h; y++) for (int x = 0; x < q.detail.w; x++) q.detail.at(x, y) = e.at(std::min(8 * x + 4, q.w - 1), std::min(8 * y + 4, q.h - 1));
        });
        // Every spot leans on its sharpest view. Equally sharp ones still share the work, which keeps the noise low.
        keen = box(keen, 1);
        for (View* q : v) {
            for (int y = 0; y < q->detail.h; y++) for (int x = 0; x < q->detail.w; x++) {
                const float r = std::min(1.f, q->detail.at(x, y) / (0.9f * keen.at(std::min(GW - 1, (8 * x + 4 + q->x0) / 8), std::min(GH - 1, (8 * y + 4 + q->y0) / 8)) + 1e-9f));
                q->detail.at(x, y) = r * r;
            }
            for (int y = 0; y < q->h; y++) for (int x = 0; x < q->w; x++) {
                uint8_t& t = q->trust[(size_t)y * q->w + x];
                t = (uint8_t)std::lround(t * q->detail.bilinear(x / 8.f - 0.5f, y / 8.f - 0.5f));
            }
            q->detail = Img();
        }
    }

    // ---- Relief ----

    // Camera position over the surface for each used frame. One unit is the reference shot's distance.
    struct Pose { double x = 0, y = 0, z = 1, right[2] = {1, 0}, down[2] = {0, 1}; };   // The last two: the picture's axes on the surface.

    // The canvas is the reference camera's picture. If that camera was tilted, distances on the canvas are slightly
    // skewed, and the other views reveal by how much.
    Mat plane(double a, double b) const {
        const double ox = frames[ref].H[2], oy = frames[ref].H[5], f = focalHalf, cx = hw / 2.0, cy = hh / 2.0;
        auto unit = [](std::array<double, 3> v) {
            const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            return std::array<double, 3>{v[0] / l, v[1] / l, v[2] / l};
        };
        const auto e1 = unit({1, 0, a});
        std::array<double, 3> t = {0, 1, b};
        const double d = t[0] * e1[0] + t[1] * e1[1] + t[2] * e1[2];
        const auto e2 = unit({t[0] - d * e1[0], t[1] - d * e1[1], t[2] - d * e1[2]});
        const Mat basis = {e1[0], e2[0], 0, e1[1], e2[1], 0, e1[2], e2[2], 1};
        return mul({f, 0, cx - ox, 0, f, cy - oy, 0, 0, 1}, basis);
    }

    std::vector<Pose> poses(const std::vector<int>& used, Mat& toCanvas) const {
        const Mat Ki = {1 / focalHalf, 0, -hw / 2.0 / focalHalf, 0, 1 / focalHalf, -hh / 2.0 / focalHalf, 0, 0, 1};
        auto cost = [&](double a, double b) {
            const Mat A = plane(a, b);
            double s = 0;
            for (int i : used) {
                const Mat m = mul(mul(Ki, frames[i].H), A);
                const double p = m[0] * m[0] + m[3] * m[3] + m[6] * m[6], q = m[1] * m[1] + m[4] * m[4] + m[7] * m[7];
                const double c = m[0] * m[1] + m[3] * m[4] + m[6] * m[7];
                s += ((p - q) * (p - q) + 4 * c * c) / ((p + q) * (p + q));
            }
            return s / used.size() + 2e-4 * (a * a + b * b);
        };
        double a = 0, b = 0, best = cost(0, 0);
        for (double step = 0.1; step > 1e-4; step /= 2) for (bool better = true; better;) {
            better = false;
            for (int k = 0; k < 4; k++) {
                const double u = a + (k == 0 ? step : k == 1 ? -step : 0), v = b + (k == 2 ? step : k == 3 ? -step : 0);
                if (std::fabs(u) > 0.7 || std::fabs(v) > 0.7) continue;
                const double c = cost(u, v);
                if (c < best) { best = c; a = u; b = v; better = true; }
            }
        }
        toCanvas = plane(a, b);
        std::vector<Pose> out(frames.size());
        for (int i : used) {
            const Mat m = mul(mul(Ki, frames[i].H), toCanvas);
            const double p = std::sqrt(m[0] * m[0] + m[3] * m[3] + m[6] * m[6]), q = std::sqrt(m[1] * m[1] + m[4] * m[4] + m[7] * m[7]);
            const double l = 2 / (p + q);
            const double r1[3] = {m[0] * l, m[3] * l, m[6] * l}, r2[3] = {m[1] * l, m[4] * l, m[7] * l}, t[3] = {m[2] * l, m[5] * l, m[8] * l};
            const double r3[3] = {r1[1] * r2[2] - r1[2] * r2[1], r1[2] * r2[0] - r1[0] * r2[2], r1[0] * r2[1] - r1[1] * r2[0]};
            Pose& o = out[i];
            o.x = -(r1[0] * t[0] + r1[1] * t[1] + r1[2] * t[2]);
            o.y = -(r2[0] * t[0] + r2[1] * t[1] + r2[2] * t[2]);
            o.right[0] = r1[0]; o.right[1] = r2[0]; o.down[0] = r1[1]; o.down[1] = r2[1];
            o.z = std::max(0.2, r3[0] * t[0] + r3[1] * t[1] + r3[2] * t[2]);
        }
        return out;
    }

    // Broad shapes: raised spots slide differently between views, which the local alignment already measured.
    // Returns heights in half pixels on the alignment grid, with how far each can be trusted (0 to 1).
    void parallax(const std::vector<int>& used, const std::vector<Pose>& pose, const Mat& toPlane, Img& height, Img& sure) const {
        const int gw = CW / NODE + 2, gh = CH / NODE + 2;
        height = Img(gw, gh);
        sure = Img(gw, gh);
        for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++) {
            double X, Y;
            apply(toPlane, x * NODE, y * NODE, X, Y);
            struct S { double w, dx, dy, fx, fy; };
            std::vector<S> s;
            for (int i : used) {
                const Frame& f = frames[i];
                const int a = x - f.ox / NODE, b = y - f.oy / NODE;
                if (a < 0 || b < 0 || a >= f.flow.w || b >= f.flow.h || !inside(f, (float)x * NODE, (float)y * NODE, 4)) continue;
                const size_t k = (size_t)b * f.flow.w + a;
                // The reference defines zero shift, so it is certain even without a measurement.
                const double w = i == ref ? 1 : f.flow.ok[k];
                if (w <= 0) continue;
                const Pose& p = pose[i];
                s.push_back({w, (X - p.x) / p.z, (Y - p.y) / p.z, f.flow.x[k], f.flow.y[k]});
            }
            double h = 0, strength = 0;
            std::vector<double> keep(s.size(), 1);
            for (int pass = 0; pass < 3 && s.size() >= 3; pass++) {
                double sw = 0, mdx = 0, mdy = 0, mfx = 0, mfy = 0;
                for (size_t i = 0; i < s.size(); i++) {
                    const double w = s[i].w * keep[i];
                    sw += w; mdx += w * s[i].dx; mdy += w * s[i].dy; mfx += w * s[i].fx; mfy += w * s[i].fy;
                }
                mdx /= sw; mdy /= sw; mfx /= sw; mfy /= sw;
                double num = 0, den = 0;
                for (size_t i = 0; i < s.size(); i++) {
                    const double w = s[i].w * keep[i], dx = s[i].dx - mdx, dy = s[i].dy - mdy;
                    num += w * (dx * (s[i].fx - mfx) + dy * (s[i].fy - mfy));
                    den += w * (dx * dx + dy * dy);
                }
                h = num / (den + 1e-3);
                strength = den;
                for (size_t i = 0; i < s.size(); i++) {
                    const double e = std::hypot(s[i].fx - mfx - h * (s[i].dx - mdx), s[i].fy - mfy - h * (s[i].dy - mdy));
                    keep[i] = 1 / (1 + e * e / 0.16);
                }
            }
            height.at(x, y) = (float)h;
            sure.at(x, y) = (float)(strength / (strength + 0.03));
        }
        // Remove single bad points, then the overall tilt, which belongs to the camera and not to the surface.
        Img h = height;
        for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++) {
            std::vector<float> v;
            for (int j = std::max(0, y - 1); j <= std::min(gh - 1, y + 1); j++)
                for (int i = std::max(0, x - 1); i <= std::min(gw - 1, x + 1); i++) if (sure.at(i, j) > 0.1f) v.push_back(height.at(i, j));
            if (v.size() < 3) { sure.at(x, y) = 0; continue; }
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            const float m = v[v.size() / 2];
            if (std::fabs(height.at(x, y) - m) > 2) h.at(x, y) = m;
        }
        std::vector<double> c(3, 0);
        for (int pass = 0; pass < 5; pass++) {
            std::vector<double> a(9, 0), b(3, 0);
            for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++) {
                const double e = h.at(x, y) - c[0] - c[1] * x - c[2] * y;
                const double w = sure.at(x, y) / (1 + (pass ? e * e / 9 : 0)), t[3] = {1, (double)x, (double)y};
                for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) a[i * 3 + j] += w * t[i] * t[j]; b[i] += w * t[i] * h.at(x, y); }
            }
            for (int i = 0; i < 3; i++) a[i * 4] += 1e-6;
            if (!solve(a, b, 3)) break;
            c = b;
        }
        for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++) h.at(x, y) -= (float)(c[0] + c[1] * x + c[2] * y);
        height = h;
    }

    // Fine detail: a spot that faces the flash looks brighter. The flash moves with the phone, so how the brightness
    // of each spot changes from shot to shot gives its slope.
    void shading(const std::vector<int>& used, const std::vector<Pose>& pose, const Mat& toPlane, Img& gx, Img& gy) {
        gx = Img(CW, CH);
        gy = Img(CW, CH);
        evenLight = Img(CW, CH, 1);
        // On a second pass the glare is known. Take it out, or it would pass for slopes facing the flash. The lighting
        // correction already evened out each cell's average, glare included, so only the difference to that matters.
        const bool known = !white.empty() && relief.w == CW;
        const Img soft = known ? box(relief, 1) : Img();
        auto extra = [&](int i, int x, int y) {
            double X, Y;
            apply(toPlane, x, y, X, Y);
            const float gx = (soft.clampAt(x + 1, y) - soft.clampAt(x - 1, y)) / 2, gy = (soft.clampAt(x, y + 1) - soft.clampAt(x, y - 1)) / 2;
            return 1 + std::min(4.f, glare(rough.bilinear(x / 2.f - 0.25f, y / 2.f - 0.25f), tilt(pose[i], flashX, flashY, X, Y, gx, gy), WOBBLE) / cell(white, (float)x, (float)y));
        };
        std::vector<std::vector<float>> usual(frames.size());
        if (known) parallel((int)used.size(), 16, [&](int k) {
            const Frame& f = frames[used[k]];
            std::vector<float> a((size_t)cw * ch, 0);
            for (int cy = f.oy / CELL; cy < ch && cy * CELL <= f.oy + f.bh; cy++) for (int cx = f.ox / CELL; cx < cw && cx * CELL <= f.ox + f.bw; cx++) {
                float s = 0; int c = 0;
                for (int j = -CELL / 2 + 2; j < CELL / 2; j += 5) for (int i = -CELL / 2 + 2; i < CELL / 2; i += 5) {
                    const int x = cx * CELL + i, y = cy * CELL + j;
                    if (x < 0 || y < 0 || x >= CW || y >= CH) continue;
                    s += extra(used[k], x, y); c++;
                }
                if (c) a[(size_t)cy * cw + cx] = s / c;
            }
            usual[used[k]] = smooth(a, 1.2f);
        });
        parallel(CH, 64, [&](int y) {
            struct Sum { float w, x, y, xx, yy, xy, v, vx, vy, flash; };
            static thread_local std::vector<Sum> sum;
            sum.assign(CW, Sum{});
            for (int i : used) {
                const Frame& f = frames[i];
                if (y < f.oy || y >= f.oy + f.bh) continue;
                const View& t = views.at(f.position);
                const Dng& r = *f.raw;
                const float clip = r.white * 0.98f;
                for (int x = f.ox; x < f.ox + f.bw; x++) {
                    const size_t q = (size_t)(y - t.y0) * t.w + (x - t.x0);
                    if (y < t.y0 || y >= t.y0 + t.h || x < t.x0 || x >= t.x0 + t.w) continue;
                    // Slopes make brightness differ between shots, so be more forgiving here than when merging.
                    float w = std::sqrt(t.trust[q] / 255.f);
                    if (w < 0.05f) continue;
                    float u, v;
                    f.toFrame((float)x, (float)y, u, v);
                    const float edge = std::min({u, v, hw - 1 - u, hh - 1 - v});
                    if (edge < 2) continue;
                    w *= std::min(1.f, edge / 60);
                    float g[4];
                    for (int k = 0; k < 4; k++) g[k] = cell(f.gain[r.cfa[k]], (float)x, (float)y);
                    const int a = (int)u, b = (int)v;
                    const float fu = u - a, fv = v - b;
                    float value = 0;
                    bool white = false;
                    for (int j = 0; j < 2; j++) for (int k = 0; k < 2; k++) {
                        const float m = (k ? fu : 1 - fu) * (j ? fv : 1 - fv);
                        const int px = 2 * (a + k), py = 2 * (b + j);
                        for (int c = 0; c < 4; c++) {
                            const float raw = r.raw(px + (c & 1), py + (c >> 1));
                            white |= raw >= clip;
                            value += m * g[c] * (raw - r.black[c]);
                        }
                    }
                    if (white) continue;
                    if (known) value *= cell(usual[i], (float)x, (float)y) / extra(i, x, y);
                    double X, Y;
                    apply(toPlane, x, y, X, Y);
                    const float sx = (float)((pose[i].x - X) / pose[i].z), sy = (float)((pose[i].y - Y) / pose[i].z);
                    Sum& s = sum[x];
                    s.w += w; s.x += w * sx; s.y += w * sy; s.xx += w * sx * sx; s.yy += w * sy * sy; s.xy += w * sx * sy;
                    s.v += w * value; s.vx += w * value * sx; s.vy += w * value * sy;
                    if (f.flash) s.flash += w * value * f.flash->bilinear(u / 2 - 0.25f, v / 2 - 0.25f);
                }
            }
            for (int x = 0; x < CW; x++) {
                const Sum& s = sum[x];
                if (s.w < 1.5f || s.v <= 0) continue;
                const float mx = s.x / s.w, my = s.y / s.w, mv = s.v / s.w;
                // The extra term holds the slope near zero where the light barely moved.
                const float hold = 0.012f;
                const float xx = s.xx - s.w * mx * mx + hold, yy = s.yy - s.w * my * my + hold, xy = s.xy - s.w * mx * my;
                const float vx = (s.vx - mx * s.v) / mv, vy = (s.vy - my * s.v) / mv;
                const float det = xx * yy - xy * xy;
                float bx = (yy * vx - xy * vy) / det, by = (xx * vy - xy * vx) / det;
                // Brightness if the light came from straight above.
                float flat = std::clamp(1 - bx * mx - by * my, 0.4f, 2.5f);
                evenLight.at(x, y) = std::clamp(flat, 0.7f, 1.4f);
                // Room light stays the same from shot to shot and only waters down the differences. New method: compare
                // them with the flash's part of the brightness alone. The color keeps the correction from above.
                if (s.flash > 0) {
                    const float undo = std::min(s.v / s.flash, 4.f);
                    bx *= undo;
                    by *= undo;
                    flat = std::clamp(1 - bx * mx - by * my, 0.4f, 2.5f);
                }
                gx.at(x, y) = std::clamp(-bx / flat, -2.f, 2.f);
                gy.at(x, y) = std::clamp(-by / flat, -2.f, 2.f);
            }
        });
    }

    // Real relief comes out the same whichever photos are used; noise, glare and light errors do not. So the slopes are
    // measured again from each half of the positions and compared, for shapes of about 4 to 64 half pixels. Returns the
    // correlation: about 0.5 and more where there is relief to see, under 0.3 on flat surfaces.
    float agreement(const std::vector<int>& used, const std::vector<Pose>& pose, const Mat& toPlane) {
        std::vector<int> positions;
        for (int i : used) positions.push_back(frames[i].position);
        std::sort(positions.begin(), positions.end());
        positions.erase(std::unique(positions.begin(), positions.end()), positions.end());
        if (positions.size() < 4) return 0;
        const int W = CW / 4, H = CH / 4;       // Quarter size is plenty for these shapes, and saves memory.
        const Img keep = evenLight;
        Img part[2][2], both(W, H, 1);
        for (int half = 0; half < 2; half++) {
            std::vector<int> some;
            for (int i : used) if ((std::lower_bound(positions.begin(), positions.end(), frames[i].position) - positions.begin()) % 2 == half) some.push_back(i);
            Img gx, gy;
            shading(some, pose, toPlane, gx, gy);
            for (Img& v : part[half]) v = Img(W, H);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                float a = 0, b = 0;
                for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) {
                    const float p = gx.at(4 * x + i, 4 * y + j), q = gy.at(4 * x + i, 4 * y + j);
                    if (p == 0 && q == 0) both.at(x, y) = 0;    // Nothing measured here.
                    a += p; b += q;
                }
                part[half][0].at(x, y) = a / 16; part[half][1].at(x, y) = b / 16;
            }
        }
        evenLight = keep;
        const Img inside = box(both, 4);
        double ab = 0, aa = 0, bb = 0;
        long count = 0;
        for (int c = 0; c < 2; c++) {
            Img band[2];
            for (int half = 0; half < 2; half++) {
                Img& v = part[half][c];
                const Img low = box(box(box(v, 1), 1), 1), wide = box(box(box(v, 16), 16), 16);
                band[half] = Img(W, H);
                for (size_t i = 0; i < v.d.size(); i++) band[half].d[i] = low.d[i] - wide.d[i];
                v = Img();
            }
            for (size_t i = 0; i < inside.d.size(); i++) if (inside.d[i] > 0.97f) {
                const double a = band[0].d[i], b = band[1].d[i];
                ab += a * b; aa += a * a; bb += b * b; count++;
            }
        }
        const float r = count > 2000 ? (float)(ab / std::sqrt(aa * bb + 1e-20)) : 0;
#ifdef MERGE_LOG
        printf("photo halves agree %.2f over %.2f of the picture\n", r, count / (2.0 * W * H));
#endif
        return r;
    }

    // Finds the height map that best agrees with the fine slopes and the broad heights together.
    static Img integrate(const Img& gx, const Img& gy, const Img& broad, const Img& sure) {
        struct Level { Img gx, gy, b, s; };
        std::vector<Level> l(1);
        l[0] = {gx, gy, broad, sure};
        while (std::min(l.back().gx.w, l.back().gx.h) > 24) {
            Level n = {down(l.back().gx), down(l.back().gy), down(l.back().b), down(l.back().s)};
            for (float& v : n.b.d) v /= 2;     // Heights are in pixels of their own level.
            l.push_back(std::move(n));
        }
        Img h;
        for (int k = (int)l.size() - 1; k >= 0; k--) {
            const Level& q = l[k];
            const int w = q.gx.w, hgt = q.gx.h;
            Img n(w, hgt);
            if (k == (int)l.size() - 1) n = q.b;
            else for (int y = 0; y < hgt; y++) for (int x = 0; x < w; x++) n.at(x, y) = 2 * h.bilinear(x / 2.f - 0.25f, y / 2.f - 0.25f);
            h = std::move(n);
            const float pull = (float)(std::pow(4.0, k) / (25.0 * 25.0));
            const int rounds = k == (int)l.size() - 1 ? 200 : 24;
            const int rows = 64, blocks = (hgt + rows - 1) / rows;
            for (int it = 0; it < rounds; it++) for (int odd = 0; odd < 2; odd++) parallel(blocks, 16, [&](int b) {
                for (int y = b * rows; y < std::min(hgt, (b + 1) * rows); y++) for (int x = (y + odd) & 1; x < w; x += 2) {
                    float sum = 0, cnt = 0;
                    if (x > 0) { sum += h.at(x - 1, y) + (q.gx.at(x - 1, y) + q.gx.at(x, y)) / 2; cnt++; }
                    if (x < w - 1) { sum += h.at(x + 1, y) - (q.gx.at(x + 1, y) + q.gx.at(x, y)) / 2; cnt++; }
                    if (y > 0) { sum += h.at(x, y - 1) + (q.gy.at(x, y - 1) + q.gy.at(x, y)) / 2; cnt++; }
                    if (y < hgt - 1) { sum += h.at(x, y + 1) - (q.gy.at(x, y + 1) + q.gy.at(x, y)) / 2; cnt++; }
                    const float p = pull * q.s.at(x, y) + 1e-7f;
                    h.at(x, y) = (sum + p * q.b.at(x, y)) / (cnt + p);
                }
            });
        }
        return h;
    }

    void measureRelief() {
        std::vector<int> used;
        for (int i = 0; i < (int)frames.size(); i++) if (frames[i].used) used.push_back(i);
        Mat toCanvas;
        const auto pose = poses(used, toCanvas);
        const Mat toPlane = inverse(toCanvas);
        Img gx, gy, broad(CW, CH), sure(CW, CH);
        if (views.size() >= 3) {
            Img h, s;
            parallax(used, pose, toPlane, h, s);
            parallel(CH, 16, [&](int y) {
                for (int x = 0; x < CW; x++) {
                    broad.at(x, y) = h.bilinear(x / (float)NODE, y / (float)NODE);
                    sure.at(x, y) = s.bilinear(x / (float)NODE, y / (float)NODE);
                }
            });
            if (flash) shading(used, pose, toPlane, gx, gy);
            else {
                // Without the flash, brightness says nothing about slopes.
                gx = Img(CW, CH);
                gy = Img(CW, CH);
                evenLight = Img(CW, CH, 1);
            }
        } else {
            // Nothing to measure from. Darker usually means deeper, which at least looks believable.
            stats.mapsGuessed = true;
            const Img m = box(mosaic, 1);
            gx = Img(CW, CH);
            gy = Img(CW, CH);
            for (int y = 1; y < CH - 1; y++) for (int x = 1; x < CW - 1; x++) {
                gx.at(x, y) = std::clamp(m.at(x + 1, y) - m.at(x - 1, y), -1.f, 1.f);
                gy.at(x, y) = std::clamp(m.at(x, y + 1) - m.at(x, y - 1), -1.f, 1.f);
            }
            evenLight = Img(CW, CH, 1);
        }
        // With a sweep the relief is put together later, and calmed there.
        auto calm = [&] {
            const float c = swept() ? 1 : newMethod ? flashTrust : std::max(0.2f, flashTrust);
            if (c < 1) for (Img* g : {&gx, &gy}) for (float& v : g->d) v *= c;
        };
        calm();
        relief = integrate(gx, gy, broad, sure);
        if (views.size() >= 3 && flash) {
            measureRoughness(pose, toPlane);
            for (int pass = 0; pass < PASSES && shiny > 0.03; pass++) {
                shading(used, pose, toPlane, gx, gy);
                calm();
                relief = integrate(gx, gy, broad, sure);
                measureRoughness(pose, toPlane);
            }
        } else {
            rough = Img(CW / 2, CH / 2, 0.8f);
            if (!flash) stats.roughness = 0.8;
        }
        agree = views.size() >= 3 && flash && swept() ? agreement(used, pose, toPlane) : 0;
        // Smoothed twice, so the correction itself adds no noise to the picture.
        evenLight = box(box(evenLight, 2), 2);
    }

    // ---- Roughness ----

#ifndef PASSES
    static constexpr int PASSES = 1;
#endif
    static constexpr int LOBES = 8;
    static constexpr float LOBE[LOBES] = {0.15f, 0.21f, 0.28f, 0.36f, 0.45f, 0.55f, 0.68f, 0.85f};

    // Glare of an ordinary non-metal surface next to a diffuse white one, for a surface tilted by "slope2" (squared
    // tangent) away from the direction that mirrors the flash into the lens. GGX, as the 3D viewer and game engines use.
    // "uneven" is how much the slope varies inside the spot (its variance), which spreads the glare out.
    static float glare(float roughness, float slope2, float uneven = 0) {
        const float a2 = std::min(1.f, roughness * roughness * roughness * roughness + 2 * uneven), d = a2 + slope2;
        return 0.01f * a2 * (1 + slope2) * (1 + slope2) / (d * d);
    }

    // The measured slopes are a little off themselves, by about this much (variance), which also spreads the glare.
    static constexpr float WOBBLE = 0.008f;

    // Squared tangent of the angle between the surface and that mirror direction. (X, Y) is on the surface, (gx, gy) its
    // slope there, and (lx, ly) where the flash sits next to the lens, in units of the scan distance.
    static float tilt(const Pose& p, double lx, double ly, double X, double Y, float gx, float gy) {
        const double vx = p.x - X, vy = p.y - Y, vz = p.z, wx = vx + lx * p.right[0] + ly * p.down[0], wy = vy + lx * p.right[1] + ly * p.down[1];
        const double a = 1 / std::sqrt(vx * vx + vy * vy + vz * vz), b = 1 / std::sqrt(wx * wx + wy * wy + vz * vz);
        const double hx = a * vx + b * wx, hy = a * vy + b * wy, hz = (a + b) * vz;
        const double dot = std::max(1e-3, (hz - gx * hx - gy * hy)), n = 1 + gx * gx + gy * gy;
        return (float)std::max(0.0, (hx * hx + hy * hy + hz * hz) * n / (dot * dot) - 1);
    }

    // Brightness (as a logarithm) of a matte spot under the flash: distance and angle, which follow from where the phone
    // was. What is left after this belongs to the flash's beam and the lens, and stays put in the picture.
    static float lit(const Pose& p, double lx, double ly, double X, double Y, float gx, float gy) {
        const double x = p.x - X + lx * p.right[0] + ly * p.down[0], y = p.y - Y + lx * p.right[1] + ly * p.down[1];
        return (float)(std::log(std::clamp(1 - (gx * x + gy * y) / p.z, 0.3, 3.0) * p.z) - 1.5 * std::log(x * x + y * y + p.z * p.z));
    }

    // Shiny spots flare up when the phone is right above them and calm down when it moves away, while matte spots only
    // follow the flash's own falloff. First this separates the two on the coarse cell grid, then it looks again at every
    // pixel. Spots that no shot saw from the right place borrow from similar looking places.
    void measureRoughness(const std::vector<Pose>& pose, const Mat& toPlane) {
        const int n = cw * ch, K = (int)lightHeads.size(), T = 6, N = T + K;
        struct Obs { int view, cell; float weight, y, top, fall; double t[6], X, Y; float s; };
        std::vector<Obs> obs;
        std::vector<std::vector<int>> at(n);
        // Typical slope of each cell, and how uneven it is.
        std::vector<float> sx(n, 0), sy(n, 0), var(n, 0);
        const Img soft = box(relief, 1);
        for (int y = 1; y < ch - 1; y++) for (int x = 1; x < cw - 1; x++) {
            const int a = x * CELL, b = y * CELL, d = CELL / 2;
            if (a + d >= CW || b + d >= CH) continue;
            sx[y * cw + x] = (relief.at(a + d, b) - relief.at(a - d, b)) / CELL;
            sy[y * cw + x] = (relief.at(a, b + d) - relief.at(a, b - d)) / CELL;
            double sum = 0;
            int c = 0;
            for (int j = b - d + 2; j < b + d - 2; j += 3) for (int i = a - d + 2; i < a + d - 2; i += 3) {
                const float gx = (soft.at(i + 1, j) - soft.at(i - 1, j)) / 2 - sx[y * cw + x], gy = (soft.at(i, j + 1) - soft.at(i, j - 1)) / 2 - sy[y * cw + x];
                sum += gx * gx + gy * gy; c++;
            }
            var[y * cw + x] = (float)std::min(0.15, sum / c / 2);
        }
        for (int k = 0; k < K; k++) {
            const Frame& f = frames[lightHeads[k]];
            for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) {
                const int q = y * cw + x;
                if (lightCells[k][q] <= 0) continue;
                Obs o;
                float u, v;
                f.toFrame(std::min(x * CELL, CW - 1), std::min(y * CELL, CH - 1), u, v);
                if (u < 4 || v < 4 || u > hw - 5 || v > hh - 5) continue;
                o.view = k; o.cell = q;
                o.weight = std::min(1.f, 0.1f + 4 * std::min({u, v, hw - 1 - u, hh - 1 - v}) / hh);
                o.y = std::log(lightCells[k][q]);
                o.top = std::log(0.75f * (f.raw->white - f.raw->black[0]));    // Beyond this, parts of the cell are pure white.
                const double a = 2.0 * u / hw - 1, b = (2.0 * v - hh) / hw;
                const double t[6] = {a, b, a * a, a * b, b * b, (a * a + b * b) * (a * a + b * b)};
                std::copy_n(t, 6, o.t);
                apply(toPlane, x * CELL, y * CELL, o.X, o.Y);
                at[q].push_back((int)obs.size());
                obs.push_back(o);
            }
        }
        rough = Img(CW / 2, CH / 2, 0.8f);
        if (obs.size() < 200) return;

        std::vector<double> normal((size_t)N * N, 0);
        for (auto& o : obs) {
            const int g = T + o.view;
            for (int i = 0; i < T; i++) {
                for (int j = 0; j < T; j++) normal[i * N + j] += o.weight * o.t[i] * o.t[j];
                normal[i * N + g] += o.weight * o.t[i];
                normal[g * N + i] += o.weight * o.t[i];
            }
            normal[g * N + g] += o.weight;
        }
        for (int i = 0; i < N; i++) normal[i * N + i] += i < T ? 1e-4 * obs.size() : 1e-6;

        struct State { std::vector<double> x, albedo; std::vector<float> r, sure; double lx = 0, ly = 0, cost = 1e30; float unit = 1; };
        auto base = [&](const State& s, const Obs& o) {
            double v = s.x[T + o.view];
            for (int i = 0; i < T; i++) v += s.x[i] * o.t[i];
            return v;
        };
        auto aim = [&](const State& s) {
            for (auto& o : obs) o.fall = lit(pose[lightHeads[o.view]], s.lx, s.ly, o.X, o.Y, sx[o.cell], sy[o.cell]);
        };
        // Splits brightness into flash falloff, shot exposure and surface color, with the current glare taken out.
        auto settle = [&](State& s, int rounds) {
            for (int it = 0; it < rounds; it++) {
                std::vector<double> a = normal, b(N, 0), sum(n, 0), cnt(n, 0.05);
                for (auto& o : obs) {
                    const double y = o.weight * (o.y - o.fall - o.s - s.albedo[o.cell]);
                    for (int i = 0; i < T; i++) b[i] += o.t[i] * y;
                    b[T + o.view] += y;
                }
                if (!solve(a, b, N)) return;
                s.x = b;
                for (auto& o : obs) { sum[o.cell] += o.weight * (o.y - o.fall - o.s - base(s, o)); cnt[o.cell] += o.weight; }
                for (int i = 0; i < n; i++) s.albedo[i] = sum[i] / cnt[i];
            }
        };
        auto scale = [&](State& s) {
            std::vector<double> v;
            for (int i = 0; i < n; i++) if (!at[i].empty()) v.push_back(s.albedo[i]);
            const size_t k = v.size() * 97 / 100;
            std::nth_element(v.begin(), v.begin() + k, v.end());
            s.unit = (float)(0.7 / std::exp(v[k]));    // The lightest parts are taken as nearly white, as in the color map.
        };
        constexpr float NOISE = 0.015f;
        // Most surfaces are fairly matte, so assume that until the glare says otherwise.
        auto habit = [](float v) { const float d = (v - 0.75f) / 0.25f; return 0.5f * d * d; };
        float habitSpread = 0;
        {
            float p = 0, m = 0, mm = 0;
            for (float v : LOBE) { const float g = std::exp(-habit(v)); p += g; m += g * v; mm += g * v * v; }
            habitSpread = std::sqrt(mm / p - m * m / p / p);
        }
        // How badly each roughness explains each cell.
        auto score = [&](const State& s, double lx, double ly, std::vector<std::array<float, LOBES>>& cost) {
            cost.assign(n, {});
            parallel(ch, 16, [&](int y) {
                for (int q = y * cw; q < (y + 1) * cw; q++) if (at[q].size() >= 2) {
                    const float rho = std::max(0.02f, (float)std::exp(s.albedo[q]) * s.unit);
                    std::array<float, LOBES> sw{}, se{}, see{};
                    for (int i : at[q]) {
                        const Obs& o = obs[i];
                        const Pose& p = pose[lightHeads[o.view]];
                        const float fall = lit(p, lx, ly, o.X, o.Y, sx[q], sy[q]) + (float)base(s, o);
                        const float e0 = o.y - fall, room = o.top - fall - (float)s.albedo[q];
                        const float t = tilt(p, lx, ly, o.X, o.Y, sx[q], sy[q]);
                        for (int k = 0; k < LOBES; k++) {
                            const float e = e0 - std::min(std::log1p(glare(LOBE[k], t, var[q]) / rho), std::max(0.05f, room));
                            sw[k] += o.weight; se[k] += o.weight * e; see[k] += o.weight * e * e;
                        }
                    }
                    for (int k = 0; k < LOBES; k++) cost[q][k] = std::max(0.f, see[k] - se[k] * se[k] / sw[k]) / (2 * NOISE * NOISE);
                }
            });
        };
        // A spot can only be judged if some shot nearly caught its mirror direction. Returns 0 to 1.
        auto caught = [](float slope2) { return std::clamp((0.24f - std::sqrt(slope2)) / 0.12f, 0.f, 1.f); };
        auto choose = [&](State& s, const std::vector<std::array<float, LOBES>>& cost) {
            s.r.assign(n, 0.8f);
            s.sure.assign(n, 0);
            s.cost = 0;
            for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) if (at[y * cw + x].size() >= 2) {
                std::array<float, LOBES> c{};
                float w = 0;
                for (int j = std::max(0, y - 1); j <= std::min(ch - 1, y + 1); j++)
                    for (int i = std::max(0, x - 1); i <= std::min(cw - 1, x + 1); i++) if (at[j * cw + i].size() >= 2) {
                        const float g = (i == x ? 2.f : 1.f) * (j == y ? 2.f : 1.f);
                        for (int k = 0; k < LOBES; k++) c[k] += g * cost[j * cw + i][k];
                        w += g;
                    }
                float low = 1e30f;
                // Neighbours partly repeat each other, so nine cells count as about three.
                float plain = 1e30f;
                for (int k = 0; k < LOBES; k++) { plain = std::min(plain, c[k] / w); c[k] = 3 * c[k] / w + habit(LOBE[k]); low = std::min(low, c[k]); }
                float p = 0, m = 0, mm = 0;
                for (int k = 0; k < LOBES; k++) {
                    const float g = std::exp(-(c[k] - low));
                    p += g; m += g * LOBE[k]; mm += g * LOBE[k] * LOBE[k];
                }
                m /= p; mm = std::sqrt(std::max(0.f, mm / p - m * m));
                s.r[y * cw + x] = m;
                float near = 9;
                for (int i : at[y * cw + x]) near = std::min(near, tilt(pose[lightHeads[obs[i].view]], s.lx, s.ly, obs[i].X, obs[i].Y, sx[y * cw + x], sy[y * cw + x]));
                s.sure[y * cw + x] = std::clamp((habitSpread - mm) / (0.6f * habitSpread), 0.f, 1.f) * caught(near);
                s.r[y * cw + x] = m = 0.75f + (m - 0.75f) * caught(near);
                s.cost += std::min(plain, 20.f);
            }
        };
        auto spread = [&](State& s) {
            for (auto& o : obs) {
                const float rho = std::max(0.02f, (float)std::exp(s.albedo[o.cell]) * s.unit);
                const float room = (float)(o.top - o.fall - base(s, o) - s.albedo[o.cell]);
                const float g = std::log1p(glare(s.r[o.cell], tilt(pose[lightHeads[o.view]], s.lx, s.ly, o.X, o.Y, sx[o.cell], sy[o.cell]), var[o.cell]) / rho);
                o.s = std::min(g, std::max(0.05f, room));
            }
        };

        // The falloff of the flash and an evenly shiny surface look alike at first, so try several starting points.
        State best;
        for (float start : {0.85f, 0.5f, 0.32f}) {
            State s;
            s.x.assign(N, 0);
            s.albedo.assign(n, 0);
            for (auto& o : obs) o.s = 0;
            aim(s);
            settle(s, 20);
            scale(s);
            s.r.assign(n, start);
            std::vector<std::array<float, LOBES>> cost;
            for (int round = 0; round < 10; round++) {
                spread(s);
                settle(s, 8);
                scale(s);
                if (round >= 1 && round <= 6) {
                    // Find where the flash sits, by where the glare shows up.
                    double low = 1e30, step = round <= 2 ? 0.05 : 0.02, bx = s.lx, by = s.ly;
                    const int reach = round <= 2 ? 3 : 1;
                    for (int j = -reach; j <= reach; j++) for (int i = -reach; i <= reach; i++) {
                        const double x = s.lx + i * step, y = s.ly + j * step;
                        if (std::hypot(x, y) > 0.7) continue;
                        score(s, x, y, cost);
                        double c = 40 * (x * x + y * y);
                        for (int q = 0; q < n; q++) if (at[q].size() >= 2) c += std::min(20.f, *std::min_element(cost[q].begin(), cost[q].end()));
                        if (c < low) { low = c; bx = x; by = y; }
                    }
                    s.lx = bx; s.ly = by;
                    aim(s);
                }
                score(s, s.lx, s.ly, cost);
                choose(s, cost);
            }
            // Prefer the plain explanation unless the shiny one is clearly better.
            const double c = s.cost * (start > 0.8f ? 1 : 1.02);
            if (c < best.cost) { best = s; best.cost = c; }
        }

        // Fill in cells that were not measured from similar looking ones.
        std::vector<std::array<float, 3>> look(n);
        double sumR = 0, sumS = 0, covered = 0;
        for (int q = 0; q < n; q++) if (!at[q].empty()) {
            const float g = std::max(surface[1][q], 1.f);
            look[q] = {std::log(g), std::log(std::max(surface[0][q], 1.f) / g), std::log(std::max(surface[2][q], 1.f) / g)};
            sumR += best.sure[q] * best.r[q]; sumS += best.sure[q]; covered++;
        }
        const float typical = (float)((sumR + 0.02 * covered * 0.8) / (sumS + 0.02 * covered));
        std::vector<float> filled_(n, typical);
        parallel(ch, 16, [&](int y) {
            for (int x = 0; x < cw; x++) {
                const int q = y * cw + x;
                if (at[q].empty()) continue;
                double s = 0.3 * typical, w = 0.3;
                for (int j = 0; j < ch; j++) for (int i = 0; i < cw; i++) {
                    const int p = j * cw + i;
                    if (best.sure[p] < 0.2f) continue;
                    const float a = (look[p][0] - look[q][0]) / 0.25f, b = (look[p][1] - look[q][1]) / 0.08f, c = (look[p][2] - look[q][2]) / 0.08f;
                    const float d = ((i - x) * (i - x) + (j - y) * (j - y)) / 200.f, e = a * a + b * b + c * c + d;
                    if (e > 12) continue;
                    const double g = best.sure[p] * std::exp(-0.5f * e);
                    s += g * best.r[p]; w += g;
                }
                const float t = best.sure[q];
                filled_[q] = t * best.r[q] + (1 - t) * (float)(s / w);
            }
        });
        stats.roughness = typical;
        stats.roughnessMeasured = covered > 0 ? sumS / covered : 0;

        // Now every pixel, starting from its cell's value.
        flashX = best.lx; flashY = best.ly;
        shiny = 0;
        for (int q = 0; q < n; q++) if (!at[q].empty() && filled_[q] < 0.65f) shiny += 1 / covered;
        const int W = CW / 2, H = CH / 2;
        std::vector<Img> cost(LOBES);
        for (auto& c : cost) c = Img(W, H);
        std::vector<float> albedo(n, 0);
        for (int q = 0; q < n; q++) if (!at[q].empty()) albedo[q] = (float)std::exp(best.albedo[q]);
        albedo = smooth(albedo, 0.7f);
        white = albedo;
        for (float& v : white) v = std::max(0.02f, v * best.unit);
        parallel(H, 64, [&](int y) {
            for (int x = 0; x < W; x++) {
                const int cx = 2 * x, cy = 2 * y;
                const float gx = (soft.clampAt(cx + 3, cy) - soft.clampAt(cx - 2, cy)) / 5, gy = (soft.clampAt(cx, cy + 3) - soft.clampAt(cx, cy - 2)) / 5;
                const float rough0 = std::max(0.02f, cell(albedo, (float)cx, (float)cy) * best.unit);
                double X, Y;
                apply(toPlane, cx + 0.5, cy + 0.5, X, Y);
                struct Seen { float w, v, room, t; };
                Seen seen_[48];
                int count = 0;
                for (int k = 0; k < K && count < 48; k++) {
                    const Frame& f = frames[lightHeads[k]];
                    if (!f.covers((float)cx, (float)cy, (float)cx, (float)cy)) continue;
                    float u, v;
                    f.toFrame(cx + 0.5f, cy + 0.5f, u, v);
                    const int a = (int)u, b = (int)v;
                    if (a < 4 || b < 4 || a >= hw - 5 || b >= hh - 5) continue;
                    const Dng& r = *f.raw;
                    float sum = 0;
                    bool white = false;
                    for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) for (int c = 0; c < 4; c++) if (r.cfa[c] == 1) {
                        const float raw = r.raw(2 * (a + i) + (c & 1), 2 * (b + j) + (c >> 1));
                        white |= raw >= r.white * 0.98f;
                        sum += raw - r.black[c];
                    }
                    const double p = 2.0 * u / hw - 1, q = (2.0 * v - hh) / hw, z = p * p + q * q;
                    const std::vector<double>& e = best.x;
                    const float fall = (float)std::exp(lit(pose[lightHeads[k]], best.lx, best.ly, X, Y, gx, gy) + e[T + k] + e[0] * p + e[1] * q + e[2] * p * p + e[3] * p * q + e[4] * q * q + e[5] * z * z);
                    Seen& s = seen_[count++];
                    s.v = sum / 8 / fall * best.unit;
                    s.room = white ? std::max(0.f, s.v - rough0) : 1e9f;
                    s.t = tilt(pose[lightHeads[k]], best.lx, best.ly, X, Y, gx, gy);
                    s.w = std::min(1.f, 0.1f + 4 * std::min({u, v, hw - 1 - u, hh - 1 - v}) / hh);
                }
                if (count < 2) continue;
                float near = 9;
                for (int i = 0; i < count; i++) near = std::min(near, seen_[i].t);
                const float noise = 0.10f * rough0 + 0.01f, count_ = caught(near);
                for (int k = 0; k < LOBES; k++) {
                    float sw = 0, se = 0, see = 0;
                    for (int i = 0; i < count; i++) {
                        const Seen& s = seen_[i];
                        const float e = s.v - std::min(glare(LOBE[k], s.t, WOBBLE), s.room);
                        sw += s.w; se += s.w * e; see += s.w * e * e;
                    }
                    cost[k].at(x, y) = count_ * std::min(60.f, (see - se * se / sw) / (2 * noise * noise));
                }
            }
        });
        for (auto& c : cost) c = box(box(c, 3), 2);
        parallel(H, 64, [&](int y) {
            for (int x = 0; x < W; x++) {
                const float r0 = cell(filled_, 2.f * x, 2.f * y);
                float low = 1e30f, c[LOBES];
                for (int k = 0; k < LOBES; k++) {
                    const float d = (LOBE[k] - r0) / 0.13f;
                    c[k] = 4 * cost[k].at(x, y) + 0.5f * d * d;
                    low = std::min(low, c[k]);
                }
                float p = 0, m = 0;
                for (int k = 0; k < LOBES; k++) { const float g = std::exp(-(c[k] - low)); p += g; m += g * LOBE[k]; }
                rough.at(x, y) = m / p;
            }
        });
    }

    // ---- Relief and roughness from a sweep ----
    //
    // The sweep shows every spot under dozens of flash directions. Everything about the light is measured from the scan
    // itself: the room light (from the flash-off photos), the flash's beam, its place next to the lens and each frame's
    // level. All of this works on a grid of 2 x 2 canvas half pixels, the resolution of the sweep frames.

    struct Source {                     // One picture with its own light.
        int frame = -1;
        Img q;                          // Light level at quarter size, -1 where blown out.
        Img fine;                       // What the plain model does not explain, without anything broad.
        double level = 1;
        double cx = 0, cy = 0, cz = 1, lx = 0, ly = 0, lz = 1;   // Lens and flash over the surface.
    };
    std::vector<Source> sources;
    std::vector<std::pair<int, Img>> darks;     // Frame number and its flash-off picture at quarter size.
    static constexpr int PW = 64, PH = 48;      // Light patterns that stay fixed in the picture.
    Img room, beam, mirrored;                   // Room light, flash, and reflections of lamps in the surface.
    Img base;                                   // Even-lit color of the surface, from the green pixels.

    static float lobe(float r, float t) { const float a = r * r * r * r, d = a + t; return 0.0125f * a * (1 + t) * (1 + t) / (d * d); }
    static float lobeSlope(float r, float t) { const float a = r * r * r * r, d = a + t; return 0.025f * a * (1 + t) * (a - 1) / (d * d * d); }

    // Average green level over 4 x 4 RAW pixels.
    static Img quarterGreen(const Dng& r, int qw, int qh) {
        Img o(qw, qh);
        const float full = r.white - r.black[1], clip = r.white * 0.98f;
        for (int y = 0; y < qh; y++) for (int x = 0; x < qw; x++) {
            float s = 0; bool over = false;
            for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) {
                const int X = 4 * x + i, Y = 4 * y + j;
                if (r.cfa[(Y & 1) * 2 + (X & 1)] != 1) continue;
                s += r.at(X, Y); over |= r.raw(X, Y) >= clip;
            }
            o.at(x, y) = over ? -1 : std::max(0.f, s / 8 / full);
        }
        return o;
    }

    // Finds where a sweep frame belongs, from the photos around it, and lines it up with the merged picture.
    bool placeSweep(Frame& f, const Img& q, const std::vector<int>& heads, const std::vector<Spot>& spots) const {
        Img c(q.w, q.h);
        for (size_t i = 0; i < c.d.size(); i++) c.d[i] = (q.d[i] < 0 ? 1 : q.d[i]) * 1000;
        const Img m = box(c, 8);
        for (size_t i = 0; i < c.d.size(); i++) c.d[i] = std::clamp(c.d[i] / std::max(m.d[i], 1.f) - 1, -1.f, 3.f);
        Spot s;
        s.quarter = box(c, 1);
        s.pts = corners(s.quarter);
        s.features = describe(s.quarter, s.pts, 0);
        std::vector<std::pair<double, int>> near;
        for (int i = 0; i < (int)heads.size(); i++) if (frames[heads[i]].used)
            near.push_back({std::hypot(frames[heads[i]].hintX - f.hintX, frames[heads[i]].hintY - f.hintY), i});
        std::sort(near.begin(), near.end());
        std::vector<Match> all;         // From the canvas to this frame, in half pixels.
        for (int n = 0; n < std::min(4, (int)near.size()) && (n < 2 || all.size() < 150); n++) {
            const Frame& h = frames[heads[near[n].second]];
            auto found = link(h, spots[near[n].second], f, s, n == 0);
            if (found.size() < 15) continue;
            const Mat back = inverse(h.H);
            for (auto& p : straighten(std::move(found), bend)) {
                double x, y;
                if (apply(back, 2 * p.x + 0.5, 2 * p.y + 0.5, x, y)) all.push_back({x, y, 2 * p.u + 0.5, 2 * p.v + 0.5});
            }
        }
        if (all.size() < 25) return false;
        std::vector<int> use(all.size());
        for (size_t i = 0; i < use.size(); i++) use[i] = (int)i;
        for (int k = 0; k < 4; k++) {
            if (use.size() < 25 || !fit(all, use, hw, f.H)) return false;
            use.clear();
            for (size_t i = 0; i < all.size(); i++) {
                double u, v;
                if (apply(f.H, all[i].x, all[i].y, u, v) && std::hypot(u - all[i].u, v - all[i].v) < (k ? 6 : 12)) use.push_back((int)i);
            }
        }
        if (!plausible(f.H, hw * 2, hh * 2) && !plausible(mul(f.H, inverse(frames[ref].H)), hw, hh)) return false;
        window(f);
        return alignSweep(f, c);
    }

    // Like align, but at the lower resolution of the sweep frames.
    Img mosaicHalf;
    bool alignSweep(Frame& f, const Img& con) const {
        Flow& w = f.flow;
        const int n = w.w * w.h;
        Img R1(f.bw / 2, f.bh / 2);
        for (int y = 0; y < R1.h; y++) std::copy_n(&mosaicHalf.d[(size_t)(y + f.oy / 2) * mosaicHalf.w + f.ox / 2], R1.w, &R1.d[(size_t)y * R1.w]);
        const Img R2 = down(R1);
        auto draw = [&] {
            Img o(R1.w, R1.h);
            for (int y = 0; y < o.h; y++) {
                float u0 = 0, v0 = 0, u1, v1;
                for (int x = 0; x < o.w; x += 4) {      // The mapping is smooth, so every fourth pixel is enough.
                    if (!x) f.toFrame(f.ox + 0.5f, f.oy + 2 * y + 0.5f, u0, v0);
                    f.toFrame(f.ox + 2 * (x + 4) + 0.5f, f.oy + 2 * y + 0.5f, u1, v1);
                    for (int i = 0; i < 4 && x + i < o.w; i++) o.at(x + i, y) = con.bilinear((u0 + (u1 - u0) * i / 4) / 2 - 0.25f, (v0 + (v1 - v0) * i / 4) / 2 - 0.25f);
                    u0 = u1; v0 = v1;
                }
            }
            return o;
        };
        auto known = [&](int x, int y) { return x >= 0 && y >= 0 && x < CW && y < CH && filled[(size_t)y * CW + x]; };
        std::vector<char> ok(n);
        for (int y = 0; y < w.h; y++) for (int x = 0; x < w.w; x++) {
            const int X = x * NODE + f.ox, Y = y * NODE + f.oy, m = 16;
            ok[y * w.w + x] = inside(f, (float)X, (float)Y, (float)m) && known(X - m, Y - m) && known(X + m, Y - m) && known(X - m, Y + m) && known(X + m, Y + m);
        }
        Img P1 = draw();
        const Img P2 = down(P1);
        for (int y = 0; y < w.h; y++) for (int x = 0; x < w.w; x++) {
            const int k = y * w.w + x;
            if (!ok[k]) continue;
            float best = 0.3f; int bx = 0, by = 0; bool any = false;
            for (int j = -2; j <= 2; j++) for (int i = -2; i <= 2; i++) {
                const float s = ncc(R2, P2, x * NODE / 4, y * NODE / 4, i, j, 5) - 0.01f * std::hypot((float)i, (float)j);
                if (s > best) { best = s; bx = i; by = j; any = true; }
            }
            if (any) { w.x[k] = bx * 4.f; w.y[k] = by * 4.f; w.ok[k] = 1; }
        }
        clean(w, 8);
        int good = 0, seen = 0;
        for (int pass = 0; pass < 2; pass++) {
            Flow extra = w;
            if (pass) P1 = draw();
            good = seen = 0;
            for (int k = 0; k < n; k++) {
                const float sx = pass ? 0 : w.x[k] / 2, sy = pass ? 0 : w.y[k] / 2;
                extra.x[k] = extra.y[k] = extra.ok[k] = 0;
                if (!ok[k]) continue;
                seen++;
                float dx = sx, dy = sy;
                const float c = refine(R1, P1, (k % w.w) * NODE / 2.f, (k / w.w) * NODE / 2.f, 8, dx, dy, pass ? 1 : 4);
                if (c > (pass ? 0.4f : 0.35f)) { extra.x[k] = dx * 2; extra.y[k] = dy * 2; extra.ok[k] = c; good++; }
            }
            clean(extra, pass ? 1 : 3);
            for (int k = 0; k < n; k++) { w.x[k] = extra.x[k] + (pass ? w.x[k] : 0); w.y[k] = extra.y[k] + (pass ? w.y[k] : 0); w.ok[k] = extra.ok[k]; }
        }
        return seen > n * 0.06 && good > seen * 0.35;
    }

    // Share of the light on the surface that is the room's and not the flash's, going by the flash-off photos.
    double roomShare(const std::vector<Shot>& shots, const SweepFile& sweep, const std::vector<int>& heads) const {
        auto mean = [](const Img& q) {
            double s = 0; size_t n = 0;
            for (float v : q.d) if (v >= 0) { s += v; n++; }
            return n ? s / n : 0.0;
        };
        std::vector<double> all;
        for (auto& d : sweep.darks) for (int i : heads) if (frames[i].used && frames[i].position == d.position) {
            Dng r;
            std::string error;
            if (!r.open(d.file, error) || (r.w & ~1) != w || (r.h & ~1) != h) continue;
            const double lit = mean(quarterGreen(*frames[i].raw, hw / 2, hh / 2)), dark = mean(quarterGreen(r, hw / 2, hh / 2));
            const double level = d.exposure > 0 && shots[i].exposure > 0 ? d.exposure / shots[i].exposure : 1;
            if (lit > 0) all.push_back(std::clamp(dark / level / lit, 0.0, 1.0));
        }
        if (all.empty()) return 0;
        std::nth_element(all.begin(), all.begin() + all.size() / 2, all.end());
        return all[all.size() / 2];
    }

    // New method. The flash-off photo shows what the room gave each spot, so the rest came from the flash. It is kept as a
    // smooth share of the brightness, which adds no noise and does not mind the hand moving between the two pictures. All
    // positions need one, or none get it.
    void flashMaps(const std::vector<Shot>& shots, const SweepFile& sweep, const std::vector<int>& heads) {
        const int qw = hw / 2, qh = hh / 2;
        std::map<int, std::shared_ptr<const Img>> maps;
        for (auto& d : sweep.darks) for (int i : heads) if (frames[i].used && frames[i].position == d.position) {
            Dng r;
            std::string error;
            if (!r.open(d.file, error) || (r.w & ~1) != w || (r.h & ~1) != h) continue;
            Img lit = quarterGreen(*frames[i].raw, qw, qh), dark = quarterGreen(r, qw, qh);
            const float level = d.exposure > 0 && shots[i].exposure > 0 ? (float)(d.exposure / shots[i].exposure) : 1;
            for (size_t k = 0; k < lit.d.size(); k++) {
                if (lit.d[k] < 0 || dark.d[k] < 0) lit.d[k] = dark.d[k] = 0;    // Blown out.
                else dark.d[k] /= level;
            }
            lit = box(box(lit, 12), 12);
            dark = box(box(dark, 12), 12);
            auto share = std::make_shared<Img>(qw, qh, 1.f);
            for (size_t k = 0; k < lit.d.size(); k++) if (lit.d[k] > 1e-5f) share->d[k] = std::clamp(1 - dark.d[k] / lit.d[k], 0.02f, 1.f);
            maps[d.position] = share;
        }
        for (int i : heads) if (frames[i].used && !maps.count(frames[i].position)) return;
        for (auto& f : frames) if (maps.count(f.position)) f.flash = maps[f.position];
    }

    // Enough sweep frames found their place to measure from.
    bool swept() const {
        int moving = 0;
        for (auto& s : sources) moving += frames[s.frame].raw == nullptr;
        return moving >= 15;
    }

    // Loads the flash-off photos and the sweep, and places every sweep frame.
    void addSweep(const std::vector<Shot>& shots, const SweepFile& sweep, const std::vector<int>& heads, const std::vector<Spot>& spots,
                  const Shot& R, double focalPx, const std::atomic<bool>& stop, std::atomic<int>& progress) {
        const int qw = hw / 2, qh = hh / 2;
        if (sweep.width != qw || sweep.height != qh) return;
        std::map<int, int> headAt;
        for (int i : heads) if (frames[i].used) headAt[frames[i].position] = i;
        double unit = 0;
        for (auto& s : shots) if (s.exposure > 0) { unit = s.exposure; break; }
        for (int i : heads) if (frames[i].used) {
            Source s;
            s.frame = i;
            s.q = quarterGreen(*frames[i].raw, qw, qh);
            s.level = unit > 0 && shots[i].exposure > 0 ? shots[i].exposure / unit : 1;
            sources.push_back(std::move(s));
        }
        for (auto& d : sweep.darks) {
            const auto h = headAt.find(d.position);
            Dng r;
            std::string error;
            if (h == headAt.end() || !r.open(d.file, error) || (r.w & ~1) != w || (r.h & ~1) != this->h) continue;
            Img q = quarterGreen(r, qw, qh);
            const float level = unit > 0 && d.exposure > 0 ? (float)(d.exposure / unit) : 1;
            for (float& v : q.d) if (v >= 0) v /= level;
            darks.push_back({h->second, std::move(q)});
        }
        mosaicHalf = down(mosaic);
        // Evenly chosen frames are plenty, and memory is not endless.
        const int have = (int)sweep.frames.size(), take = std::min(have, 130), first = (int)frames.size();
        std::vector<Source> add(take);
        std::vector<char> ok(take, 0);
        for (int k = 0; k < take; k++) {
            const auto& s = sweep.frames[(size_t)k * have / take];
            Frame f;
            f.position = -1;
            f.bend = &bend;
            const double px = focalPx / 2 / std::max(3.0, R.distance);
            f.hintX = (s.up - R.up) * px;
            f.hintY = (s.right - R.right) * px;
            frames.push_back(std::move(f));
            add[k].frame = first + k;
            add[k].level = unit > 0 && s.exposure > 0 ? s.exposure / unit : 1;
        }
        std::atomic<int> placed{0};
        float unpack[256];
        for (int i = 0; i < 256; i++) unpack[i] = i == 255 ? -1.f : i * i / 65025.f;
        parallel(take, 6, [&](int k) {
            if (stop) return;
            std::ifstream in(sweep.file, std::ios::binary);
            std::vector<uint8_t> bytes((size_t)qw * qh);
            in.seekg((std::streamoff)(sweep.frames[(size_t)k * have / take].index * sweep.bytes));
            if (!in.read((char*)bytes.data(), (std::streamsize)bytes.size())) return;
            Img& q = add[k].q;
            q = Img(qw, qh);
            for (size_t i = 0; i < bytes.size(); i++) q.d[i] = unpack[bytes[i]];
            ok[k] = placeSweep(frames[first + k], q, heads, spots);
            progress = 400 + 60 * ++placed / take;
        });
        for (int k = 0; k < take; k++) if (ok[k]) sources.push_back(std::move(add[k]));
        mosaicHalf = Img();
    }

    static float pattern(const Img& p, float u, float v) { return p.bilinear(u * PW - 0.5f, v * PH - 0.5f); }

    // Where one row of the working grid falls in a frame, as shares of its width and height. Returns the columns it covers.
    std::pair<int, int> trace(const Frame& f, int y, std::vector<float>& us, std::vector<float>& vs) const {
        const int W = CW / 2, a = std::max(0, f.ox / 2), b = std::min(W, (f.ox + f.bw) / 2);
        us.resize(W + 8); vs.resize(W + 8);
        if (2 * y + 0.5f < f.oy || 2 * y + 0.5f >= f.oy + f.bh || b <= a) return {0, 0};
        float u0, v0, u1, v1;
        f.toFrame(2 * a + 0.5f, 2 * y + 0.5f, u0, v0);
        for (int x = a; x < b; x += 4) {
            f.toFrame(2 * (x + 4) + 0.5f, 2 * y + 0.5f, u1, v1);
            for (int i = 0; i < 4; i++) {
                us[x + i] = (u0 + (u1 - u0) * i / 4 + 0.5f) / hw;
                vs[x + i] = (v0 + (v1 - v0) * i / 4 + 0.5f) / hh;
            }
            u0 = u1; v0 = v1;
        }
        return {a, b};
    }

    // Everything about one spot in one picture.
    struct Look { float value, aa, flash, sx, sy, hx, hy, t, edge, lamp, fine; };
    bool look(const Source& s, float u, float v, float X, float Y, Look& o) const {
        const float edge = std::min({u, v * hh / hw, 1 - u, (1 - v) * hh / hw});
        if (edge < 0.004f) return false;
        const float a = u * s.q.w - 0.5f, b = v * s.q.h - 0.5f;
        const int i = (int)a, j = (int)b;
        if (i < 0 || j < 0 || i >= s.q.w - 1 || j >= s.q.h - 1) return false;
        const float* p = &s.q.d[(size_t)j * s.q.w + i];
        if (p[0] < 0 || p[1] < 0 || p[s.q.w] < 0 || p[s.q.w + 1] < 0) return false;
        const float fu = a - i, fv = b - j;
        auto mix = [&](const float* q) { return (q[0] * (1 - fu) + q[1] * fu) * (1 - fv) + (q[s.q.w] * (1 - fu) + q[s.q.w + 1] * fu) * fv; };
        o.value = mix(p) / (float)s.level;
        o.fine = s.fine.w ? mix(&s.fine.d[(size_t)j * s.q.w + i]) : 0;
        const float cx = (float)s.cx - X, cy = (float)s.cy - Y, cz = (float)s.cz, lx = (float)s.lx - X, ly = (float)s.ly - Y, lz = (float)s.lz;
        const float d2 = cx * cx + cy * cy + cz * cz, A = 1 / std::sqrt(d2), B = 1 / std::sqrt(lx * lx + ly * ly + lz * lz), hz = A * cz + B * lz;
        o.flash = pattern(beam, u, v) * cz / (d2 * std::sqrt(d2));
        o.aa = pattern(room, u, v) + o.flash;
        o.sx = lx / lz; o.sy = ly / lz;
        o.hx = (A * cx + B * lx) / hz; o.hy = (A * cy + B * ly) / hz;
        o.t = o.hx * o.hx + o.hy * o.hy;
        const float e = std::min(1.f, edge / 0.09f);
        o.edge = std::max(0.003f, e * e * (3 - 2 * e));
        o.lamp = pattern(mirrored, u, v);
        return true;
    }

    // Splits the light into room, flash and glare. Returns the overall roughness.
    float separate(const std::vector<Pose>& pose, const Mat& toPlane) {
        struct Seen { int cell; float u, v, X, Y, value, geom, w; };
        const int W = CW / 2, H = CH / 2, step = std::max(4, (int)std::sqrt(W * (double)H / 18000));
        const int gw = W / step, gh = H / step, n = gw * gh, K = (int)sources.size();
        std::vector<std::vector<Seen>> obs(K), dark(darks.size());
        auto collect = [&](const Frame& f, const Img& q, const Pose& p, double level, std::vector<Seen>& out) {
            for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++) {
                const float hx = 2.f * (x * step + step / 2) + 0.5f, hy = 2.f * (y * step + step / 2) + 0.5f;
                if (hx < f.ox || hy < f.oy || hx >= f.ox + f.bw || hy >= f.oy + f.bh || !inside(f, hx, hy, 8)) continue;
                float u, v;
                f.toFrame(hx, hy, u, v);
                const int a = (int)(u / 2), b = (int)(v / 2);
                if (a < 1 || b < 1 || a >= q.w - 1 || b >= q.h - 1) continue;
                float s = 0; bool ok = true;
                for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) { const float t = q.at(a + i, b + j); ok &= t >= 0; s += t; }
                if (!ok) continue;
                double X, Y;
                apply(toPlane, hx, hy, X, Y);
                const double d2 = (X - p.x) * (X - p.x) + (Y - p.y) * (Y - p.y) + p.z * p.z;
                out.push_back({y * gw + x, (u + 0.5f) / hw, (v + 0.5f) / hh, (float)X, (float)Y, (float)(s / 9 / level), (float)(p.z / (d2 * std::sqrt(d2))), 1});
            }
        };
        parallel(K, 16, [&](int i) { collect(frames[sources[i].frame], sources[i].q, pose[sources[i].frame], sources[i].level, obs[i]); });
        parallel((int)darks.size(), 16, [&](int i) { collect(frames[darks[i].first], darks[i].second, pose[darks[i].first], 1, dark[i]); });

        std::vector<float> rho(n, 1);
        std::vector<double> level(K, 1);
        room = Img(PW, PH); beam = Img(PW, PH, 1); mirrored = Img(PW, PH);
        float r0 = 0.6f, spotU = -1, spotV = -1, hide = 0;
        bool lit = false;               // Glare is part of the model.
        const float focal = (float)(focalHalf / hw), tall = (float)hh / hw;
        auto gauss = [](const Img& a, float s) {
            const int r = (int)std::ceil(2.5f * s);
            Img t(a.w, a.h), o(a.w, a.h);
            std::vector<float> k(r + 1);
            for (int i = 0; i <= r; i++) k[i] = std::exp(-i * i / (2 * s * s));
            for (int pass = 0; pass < 2; pass++) for (int y = 0; y < a.h; y++) for (int x = 0; x < a.w; x++) {
                float v = 0;
                for (int i = -r; i <= r; i++) {
                    const int X = pass ? x : x + i, Y = pass ? y + i : y;
                    if (X >= 0 && Y >= 0 && X < a.w && Y < a.h) v += k[std::abs(i)] * (pass ? t : a).at(X, Y);
                }
                (pass ? o : t).at(x, y) = v;
            }
            return o;
        };
        auto shine = [&](int i, const Seen& s) {
            if (!lit) return 0.f;
            const Source& q = sources[i];
            const float cx = (float)q.cx - s.X, cy = (float)q.cy - s.Y, lx = (float)q.lx - s.X, ly = (float)q.ly - s.Y;
            const float A = 1 / std::sqrt(cx * cx + cy * cy + (float)(q.cz * q.cz)), B = 1 / std::sqrt(lx * lx + ly * ly + (float)(q.lz * q.lz));
            const float hz = A * (float)q.cz + B * (float)q.lz, hx = (A * cx + B * lx) / hz, hy = (A * cy + B * ly) / hz;
            return lobe(r0, hx * hx + hy * hy);
        };
        auto hidden = [&](const Seen& s) { return hide > 0 && std::hypot(s.u - spotU, (s.v - spotV) * tall) < hide; };
        // Averages a quantity in the picture, then fills what is hidden by glare from around it.
        auto draw = [&](const std::vector<std::vector<Seen>>& all, auto value, float blur) {
            const int P = 6;
            std::vector<Img> sums(P, Img(PW, PH)), wts(P, Img(PW, PH));
            parallel(P, P, [&](int part) {
                for (size_t i = part; i < all.size(); i += P) for (auto& s : all[i]) {
                    float w = s.w;
                    const float v = value((int)i, s, w);
                    const int k = std::clamp((int)(s.v * PH), 0, PH - 1) * PW + std::clamp((int)(s.u * PW), 0, PW - 1);
                    sums[part].d[k] += w * v; wts[part].d[k] += w;
                }
            });
            for (int i = 1; i < P; i++) for (int k = 0; k < PW * PH; k++) { sums[0].d[k] += sums[i].d[k]; wts[0].d[k] += wts[i].d[k]; }
            double mean = 0, weight = 1e-9;
            for (int k = 0; k < PW * PH; k++) { mean += sums[0].d[k]; weight += wts[0].d[k]; }
            mean /= weight;
            Img a = gauss(sums[0], blur), b = gauss(wts[0], blur);
            const float few = (float)(1e-3 * weight / (PW * PH));
            for (int k = 0; k < PW * PH; k++) a.d[k] = (float)((a.d[k] + few * mean) / (b.d[k] + few));
            return a;
        };
        auto patch = [&](Img& p) {      // A smooth curve through the ring around the glare.
            if (hide <= 0) return;
            const int T = 15;
            std::vector<double> A(T * T, 0), B(T, 0);
            auto terms = [&](int x, int y, double* t) {
                const double a = (x + 0.5) / PW - spotU, b = ((y + 0.5) / PH - spotV) * tall;
                int k = 0;
                for (int d = 0; d <= 4; d++) for (int i = 0; i <= d; i++) t[k++] = std::pow(3 * a, d - i) * std::pow(3 * b, i);
                return std::hypot(a, b);
            };
            double t[T];
            for (int y = 0; y < PH; y++) for (int x = 0; x < PW; x++) {
                const double d = terms(x, y, t);
                if (d < hide || d > hide + 0.22) continue;
                for (int i = 0; i < T; i++) { for (int j = 0; j < T; j++) A[i * T + j] += t[i] * t[j]; B[i] += t[i] * p.at(x, y); }
            }
            for (int i = 0; i < T; i++) A[i * T + i] += 0.02;
            if (!solve(A, B, T)) return;
            for (int y = 0; y < PH; y++) for (int x = 0; x < PW; x++) {
                const double d = terms(x, y, t);
                if (d > hide) continue;
                double v = 0;
                for (int i = 0; i < T; i++) v += t[i] * B[i];
                p.at(x, y) = (float)std::max(0.0, v);
            }
        };
        double misfit = 0;
        auto rounds = [&](int count) {
            for (int it = 0; it < count; it++) {
                // Surface color.
                std::vector<double> num(n, 0), den(n, 1e-12);
                std::vector<std::vector<float>> gl(K);
                std::vector<double> part(K, 0), many(K, 1e-9);
                parallel(K, 16, [&](int i) {
                    gl[i].resize(obs[i].size());
                    for (size_t k = 0; k < obs[i].size(); k++) {
                        Seen& s = obs[i][k];
                        const float fl = pattern(beam, s.u, s.v) * s.geom, aa = pattern(room, s.u, s.v) + fl, g = gl[i][k] = shine(i, s) * fl;
                        const float sg = 0.05f * rho[s.cell] * aa + 0.4f * g + 0.002f, e = (float)(s.value / level[i] - rho[s.cell] * aa - g) / sg;
                        s.w = hidden(s) ? 0 : 1 / ((1 + e * e / 3) * sg * sg);
                        if (!hidden(s)) { part[i] += 3 * std::log(1 + e * e / 3) + 2 * std::log(sg); many[i]++; }
                    }
                });
                misfit = std::accumulate(part.begin(), part.end(), 0.0) / std::accumulate(many.begin(), many.end(), 0.0);
                for (int i = 0; i < K; i++) for (size_t k = 0; k < obs[i].size(); k++) {
                    const Seen& s = obs[i][k];
                    const float aa = pattern(room, s.u, s.v) + pattern(beam, s.u, s.v) * s.geom;
                    num[s.cell] += s.w * aa * (s.value / level[i] - gl[i][k]); den[s.cell] += s.w * aa * aa;
                }
                std::vector<float> sorted;
                for (int q = 0; q < n; q++) { rho[q] = (float)std::max(0.004, num[q] / den[q]); if (den[q] > 1e-6) sorted.push_back(rho[q]); }
                if (sorted.size() < 50) return;
                std::nth_element(sorted.begin(), sorted.begin() + sorted.size() * 9 / 10, sorted.end());
                const float top = sorted[sorted.size() * 9 / 10];
                for (float& r : rho) r /= top;
                // Each frame's own level.
                parallel(K, 16, [&](int i) {
                    double a = 0, b = 1e-12;
                    for (size_t k = 0; k < obs[i].size(); k++) {
                        const Seen& s = obs[i][k];
                        const float m = rho[s.cell] * (pattern(room, s.u, s.v) + pattern(beam, s.u, s.v) * s.geom) * (it ? 1 : top) + gl[i][k];
                        a += s.w * m * s.value; b += s.w * m * m;
                    }
                    level[i] = a / b;
                });
                std::vector<double> l = level;
                std::nth_element(l.begin(), l.begin() + K / 2, l.end());
                for (double& v : level) v = std::max(0.02, v / l[K / 2]);
                // Room light, then the flash. Bright lamps reflected in the surface are kept apart.
                if (!dark.empty()) room = draw(dark, [&](int, const Seen& s, float& w) { w = rho[s.cell]; return s.value / rho[s.cell]; }, 1.5f);
                beam = draw(obs, [&](int i, const Seen& s, float& w) {
                    const float r = rho[s.cell], g = r * s.geom + (lit ? shine(i, s) * s.geom : 0);
                    w *= g * g;
                    return std::max(0.f, (float)(s.value / level[i] - r * pattern(room, s.u, s.v)) / g);
                }, 2);
                patch(beam);
            }
        };
        rounds(6);
        // Glare lights up at nearly the same place in every picture.
        auto leftover = [&] {
            return draw(obs, [&](int i, const Seen& s, float& w) {
                const float m = rho[s.cell] * (pattern(room, s.u, s.v) + pattern(beam, s.u, s.v) * s.geom);
                w = 1;
                return std::clamp((float)(s.value / level[i] - m) / (pattern(beam, s.u, s.v) * s.geom + 1e-4f), -1.f, 8.f);
            }, 1.2f);
        };
        Img e = leftover();
        // The averages already swallowed part of the glare, so the beam itself shows a bump too.
        Img bump = beam;
        const Img wide = gauss(beam, 7), one = gauss(Img(PW, PH, 1), 7);
        for (int k = 0; k < PW * PH; k++) bump.d[k] = beam.d[k] / (wide.d[k] / one.d[k]) - 1 + e.d[k];
        int at = -1;
        for (int y = PH / 6; y < PH * 5 / 6; y++) for (int x = PW / 6; x < PW * 5 / 6; x++) if (at < 0 || bump.at(x, y) > bump.d[at]) at = y * PW + x;
        const float peak = bump.d[at];
        double fx = 0, fy = 0;          // Flash next to the lens, along the picture's own axes.
        if (peak > 0.12f) {
            spotU = (at % PW + 0.5f) / PW; spotV = (at / PW + 0.5f) / PH;
            hide = 0.11f;
            rounds(8);
            fx = 2 * (spotU - 0.5) / focal; fy = 2 * (spotV - 0.5) * tall / focal;
        }
        // Where the glare really sits in each frame gives the flash's place, and corrects how each frame was tilted.
        struct Glint { double x = 0, y = 0, top = 0; };
        std::vector<Glint> glint(K);
        auto place = [&](int i, double ox, double oy) {
            Source& s = sources[i];
            const Pose& p = pose[s.frame];
            s.cx = p.x + ox; s.cy = p.y + oy; s.cz = s.lz = p.z;
            s.lx = s.cx + fx * p.right[0] + fy * p.down[0];
            s.ly = s.cy + fx * p.right[1] + fy * p.down[1];
        };
        if (hide > 0) {
            parallel(K, 16, [&](int i) {
                std::vector<std::array<float, 3>> near;
                for (auto& s : obs[i]) if (std::hypot(s.u - spotU, (s.v - spotV) * tall) < 0.17f) {
                    const float fl = pattern(beam, s.u, s.v) * s.geom;
                    near.push_back({s.X, s.Y, std::min(6.f, (float)(s.value / level[i] - rho[s.cell] * (pattern(room, s.u, s.v) + fl)) / (fl + 1e-4f))});
                }
                double most = 0;
                std::vector<float> soft(near.size());
                for (size_t a = 0; a < near.size(); a++) {
                    double v = 0, w = 0;
                    for (auto& b : near) { const double d = std::hypot(near[a][0] - b[0], near[a][1] - b[1]); if (d < 0.05) { const double k = std::exp(-d * d / 8e-4); v += k * b[2]; w += k; } }
                    soft[a] = (float)(v / w);
                    most = std::max(most, v / w);
                }
                Glint g;
                double w = 0;
                for (size_t a = 0; a < near.size(); a++) { const double k = std::max(0.0, soft[a] - 0.4 * most); g.x += k * near[a][0]; g.y += k * near[a][1]; w += k; }
                if (w > 0 && near.size() > 20) { g.x /= w; g.y /= w; g.top = most; glint[i] = g; }
            });
            std::vector<double> ax, ay;
            for (int i = 0; i < K; i++) if (glint[i].top > 0.25) {
                const Pose& p = pose[sources[i].frame];
                const double dx = 2 * (glint[i].x - p.x) / p.z, dy = 2 * (glint[i].y - p.y) / p.z;
                ax.push_back(dx * p.right[0] + dy * p.right[1]); ay.push_back(dx * p.down[0] + dy * p.down[1]);
            }
            if (ax.size() >= 5) {
                std::nth_element(ax.begin(), ax.begin() + ax.size() / 2, ax.end()); fx = ax[ax.size() / 2];
                std::nth_element(ay.begin(), ay.begin() + ay.size() / 2, ay.end()); fy = ay[ay.size() / 2];
            }
        }
        for (int i = 0; i < K; i++) {
            place(i, 0, 0);
            if (glint[i].top <= 0.25) continue;
            const Source& s = sources[i];
            const double dx = glint[i].x - (s.cx + s.lx) / 2, dy = glint[i].y - (s.cy + s.ly) / 2;
            const double w = std::min(1.0, glint[i].top / 0.6) * (std::hypot(dx, dy) < 0.14 ? 1 : 0);
            place(i, dx * w, dy * w);
        }
        // Try how rough the surface is as a whole. A broad glare looks much like the flash's own beam, so both are fitted together.
        lit = true;
        const float keep = hide;
        const auto rho1 = rho; const auto level1 = level; const Img beam1 = beam;
        double least = 1e30; float bestR = 0.6f;
        for (float r : {0.14f, 0.19f, 0.25f, 0.33f, 0.43f, 0.56f, 0.75f, 1.f}) {
            rho = rho1; level = level1; beam = beam1; r0 = r;
            hide = keep > 0 ? 0.0f : 0;
            rounds(4);
            if (misfit < least) { least = misfit; bestR = r; }
        }
        rho = rho1; level = level1; beam = beam1; r0 = bestR;
        hide = keep > 0 && r0 < 0.3f ? keep : 0;
        rounds(6);
        for (int i = 0; i < K; i++) sources[i].level *= level[i];
        flashX = fx; flashY = fy;
        for (int y = 0; y < PH; y++) for (int x = 0; x < PW; x++) {
            std::vector<float> v;
            for (int j = -14; j <= 14; j += 2) for (int i = -14; i <= 14; i += 2)
                if (x + i >= 0 && y + j >= 0 && x + i < PW && y + j < PH) v.push_back(room.at(x + i, y + j));
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            mirrored.at(x, y) = std::max(0.f, room.at(x, y) - 1.1f * v[v.size() / 2]);
        }
        if (LOG) {
            printf("glare peak %.2f at %.2f %.2f flash %.3f %.3f rough %.2f room share %.2f\n", peak, spotU, spotV, fx, fy, r0,
                   room.at(PW / 2, PH / 2) / (room.at(PW / 2, PH / 2) + beam.at(PW / 2, PH / 2)));
        }
        return r0;
    }

    // Even-lit color of the surface, from every view of each spot.
    void evenColor(const Mat& toPlane) {
        const int W = CW / 2, H = CH / 2;
        base = Img(W, H);
        parallel(H, 64, [&](int y) {
            static thread_local std::vector<std::vector<Look>> row;
            static thread_local std::vector<float> us, vs;
            gather(toPlane, y, row, us, vs);
            for (int x = 0; x < W; x++) {
                auto& o = row[x];
                if (o.size() < 2) continue;
                float rh = 0.5f;
                std::vector<float> w(o.size(), 1);
                for (size_t i = 0; i < o.size(); i++) { const float s = 0.05f * o[i].aa + 0.8f * o[i].flash * lobe(0.4f, o[i].t); w[i] = o[i].edge / (s * s); }
                for (int k = 0; k < 5; k++) {
                    float s = 0, t = 1e-12f;
                    for (size_t i = 0; i < o.size(); i++) { const float g = o[i].flash * lobe(typical, o[i].t); s += w[i] * o[i].aa * (o[i].value - g); t += w[i] * o[i].aa * o[i].aa; }
                    rh = std::max(0.004f, s / t);
                    for (size_t i = 0; i < o.size(); i++) {
                        const float g = o[i].flash * lobe(typical, o[i].t), sg = 0.03f * rh * o[i].aa + 0.35f * g + 0.6f * o[i].flash * lobe(0.4f, o[i].t) + 1.5f * o[i].lamp + 0.0015f;
                        const float e = (o[i].value - rh * o[i].aa - g) / sg;
                        w[i] = o[i].edge / ((1 + e * e / 5) * sg * sg);
                    }
                }
                base.at(x, y) = rh;
            }
        });
    }
    float typical = 0.5f;               // Overall roughness.
    Img slopeX, slopeY;                 // Slopes of the finished relief on the working grid, once known.

    // Every view of every spot in one row of the working grid.
    void gather(const Mat& toPlane, int y, std::vector<std::vector<Look>>& row, std::vector<float>& us, std::vector<float>& vs) const {
        row.resize(CW / 2);
        for (auto& r : row) r.clear();
        for (const Source& s : sources) {
            const auto [a, b] = trace(frames[s.frame], y, us, vs);
            for (int x = a; x < b; x++) {
                Look o;
                double X, Y;
                if (us[x] < 0 || vs[x] < 0 || us[x] > 1 || vs[x] > 1) continue;
                apply(toPlane, 2 * x + 0.5, 2 * y + 0.5, X, Y);
                if (!look(s, us[x], vs[x], (float)X, (float)Y, o)) continue;
                if (slopeX.w) {
                    const float p = slopeX.at(x, y), q = slopeY.at(x, y), n = 1 + p * p + q * q, d = std::max(0.2f, 1 + p * o.hx + q * o.hy);
                    o.aa += o.flash * (std::max(0.f, 1 + p * o.sx + q * o.sy) / std::sqrt(n) - 1);
                    o.t = std::max(0.f, (1 + o.t) * n / (d * d) - 1);
                }
                row[x].push_back(o);
            }
        }
    }

    // ---- Shine, from places that look alike ----
    // The flash's glare is a small spot, and most places never came near it. So places that look alike are taken to shine
    // alike: what the frames saw of all of them together gives one curve of glare against angle, and how wide that curve
    // is, is the roughness. Color only says which places belong together. The number comes from how they reflect the flash.

    static constexpr int BINS = 40;             // Of the slope halfway between flash and lens, as seen from a spot.
    static constexpr float BIN = 0.015f;
    static constexpr int TONES = 3, GRAINS = 3, GROUPS = TONES * GRAINS;

    struct Curve {                              // Glare against that slope, for one group of spots.
        double w[BINS] = {}, e[BINS] = {}, t[BINS] = {};
        void add(const Curve& o) { for (int b = 0; b < BINS; b++) { w[b] += o.w[b]; e[b] += o.e[b]; t[b] += o.t[b]; } }
    };

    // Which spots look alike: about as bright over a small area, and lighter, darker or even against their surroundings.
    std::vector<uint8_t> alike() const {
        const int W = base.w, H = base.h;
        Img value(W, H), have(W, H);
        for (size_t i = 0; i < base.d.size(); i++) if (base.d[i] > 0) { value.d[i] = base.d[i]; have.d[i] = 1; }
        auto blur = [&](int r) {
            Img a = box(box(value, r), r);
            const Img n = box(box(have, r), r);
            for (size_t i = 0; i < a.d.size(); i++) a.d[i] = n.d[i] > 0.02f ? a.d[i] / n.d[i] : 0;
            return a;
        };
        const Img fine = blur(1), near = blur(4), around = blur(16);
        std::vector<float> grain, tone;
        for (size_t i = 0; i < base.d.size(); i += 7) if (have.d[i] > 0 && around.d[i] > 0) {
            grain.push_back(fine.d[i] / around.d[i]);
            tone.push_back(std::log(std::max(0.004f, near.d[i])));
        }
        std::vector<uint8_t> group(base.d.size(), 255);
        if (tone.size() < 100) return group;
        std::sort(grain.begin(), grain.end());
        std::sort(tone.begin(), tone.end());
        // The darkest and lightest quarter against their surroundings, but only as far as they really stand out, or the
        // noise on a plain surface would be sorted into kinds.
        const float darker = std::min(grain[grain.size() / 4], 1 / 1.08f), lighter = std::max(grain[grain.size() * 3 / 4], 1.08f);
        // Up to three brightnesses that really differ, such as a label or a strip of tape on a darker surface.
        float mid[TONES] = {tone[tone.size() / 20], tone[tone.size() / 2], tone[tone.size() * 19 / 20]};
        for (int it = 0; it < 12; it++) {
            double sum[TONES] = {}, n[TONES] = {};
            for (const float v : tone) {
                int k = 0;
                for (int j = 1; j < TONES; j++) if (std::abs(v - mid[j]) < std::abs(v - mid[k])) k = j;
                sum[k] += v; n[k]++;
            }
            for (int j = 0; j < TONES; j++) if (n[j] > 0) mid[j] = (float)(sum[j] / n[j]);
        }
        std::sort(mid, mid + TONES);
        int name[TONES] = {0, 0, 0};
        float last = mid[0];
        for (int j = 1; j < TONES; j++) {
            name[j] = name[j - 1];
            if (mid[j] - last > std::log(1.35f)) { name[j]++; last = mid[j]; }
        }
        if (LOG) printf("grain quarters %.3f %.3f tones %.2f %.2f %.2f\n", grain[grain.size() / 4], grain[grain.size() * 3 / 4], std::exp(mid[0]), std::exp(mid[1]), std::exp(mid[2]));
        for (size_t i = 0; i < base.d.size(); i++) if (have.d[i] > 0 && around.d[i] > 0) {
            const float v = std::log(std::max(0.004f, near.d[i])), g = fine.d[i] / around.d[i];
            int k = 0;
            for (int j = 1; j < TONES; j++) if (std::abs(v - mid[j]) < std::abs(v - mid[k])) k = j;
            group[i] = (uint8_t)(name[k] * GRAINS + (g < darker ? 0 : g > lighter ? 2 : 1));
        }
        return group;
    }

    // The roughness that best explains a curve: a narrow reflection of that roughness, perhaps a broad one under it.
    // The excess light was counted over each spot's own color, taken from views far from the mirror angle assuming
    // roughness guess, so only the difference from what those views show carries meaning. How strong a reflection is
    // tells rough surfaces apart better than its shape does, so a strength far from that of ordinary surfaces (1) has
    // to earn its place by explaining the curve much better. False if the curve saw too little near the mirror angle.
    static bool fitCurve(const Curve& c, float guess, float& roughness) {
        std::vector<double> x, y, w, n;
        double near = 0, far = 0;
        for (int b = 0; b < BINS; b++) if (c.w[b] > 20) {
            x.push_back(c.t[b] / c.w[b]); y.push_back(c.e[b] / c.w[b]); n.push_back(c.w[b]);
            if (x.back() < 0.07) near += c.w[b];
            if (x.back() >= 0.22) far += c.w[b];
        }
        if (near < 1000 || far <= 0 || x.size() < 12) return false;
        const size_t N = x.size();
        std::vector<double> sorted = n;
        std::sort(sorted.begin(), sorted.end());
        double total = 0;
        for (size_t i = 0; i < N; i++) {
            w.push_back(std::min(n[i], sorted[N / 2]) / std::pow(0.02 + 0.1 * std::abs(y[i]), 2));
            total += w.back();
        }
        for (double& v : w) v /= total;
        // A curve of the given roughness, against its own average over the far views.
        auto shape = [&](float r, double& level) {
            std::vector<double> v;
            level = 0;
            for (size_t i = 0; i < N; i++) {
                v.push_back(lobe(r, (float)(x[i] * x[i])));
                if (x[i] >= 0.22) level += n[i] * v[i];
            }
            level /= far;
            for (double& q : v) q -= level;
            return v;
        };
        auto dot = [&](const std::vector<double>& a, const std::vector<double>& b) {
            double s = 0;
            for (size_t i = 0; i < N; i++) s += w[i] * a[i] * b[i];
            return s;
        };
        double level;
        shape(guess, level);
        for (double& v : y) v -= level;
        constexpr int R = 70, S = 70;
        const float wide[3] = {0.55f, 0.7f, 0.9f};
        std::vector<double> broad[3];
        for (int b = 0; b < 3; b++) { double l; broad[b] = shape(wide[b], l); }
        const double yy = dot(y, y);
        double low = 1e30, strength = 1;
        for (int k = 0; k < R; k++) {
            const float r = 0.12f * std::pow(0.95f / 0.12f, k / (R - 1.f));
            double l;
            const std::vector<double> v = shape(r, l);
            const double yv = dot(y, v), vv = dot(v, v);
            for (int b = -1; b < 3; b++) {
                if (b >= 0 && wide[b] <= r + 0.15f) continue;
                const double yu = b < 0 ? 0 : dot(y, broad[b]), uu = b < 0 ? 1 : dot(broad[b], broad[b]), uv = b < 0 ? 0 : dot(v, broad[b]);
                for (int i = 0; i < S; i++) {
                    const double s = 0.05 * std::pow(40 / 0.05, i / (S - 1.0));
                    const double left = b < 0 ? 0 : std::max(0.0, yu - s * uv);
                    const double misfit = yy - 2 * s * yv + s * s * vv - left * left / uu;
                    const double cost = misfit / 2e-4 + std::pow(std::log(s) / 0.7, 2);
                    if (cost < low) { low = cost; roughness = r; strength = s; }
                }
            }
        }
        if (LOG) printf("fit rough %.3f strength %.2f cost %.2f near %.0f\n", roughness, strength, low, near);
        return true;
    }

    void shine(const Mat& toPlane) {
        const int W = CW / 2, H = CH / 2;
        constexpr int PARTS = 16, ROWS = 3, COLS = 2;   // A sample of the spots is plenty.
        constexpr float FAR = 0.22f, NEAR = 0.07f;
        const std::vector<uint8_t> group = alike();
        std::vector<std::array<Curve, GROUPS>> part;
        std::vector<double> close, seen;
        std::array<Curve, GROUPS> curve;
        const bool drowned = flashTrust <= 0;     // The room light hides the glare, so the first estimate stands.
        float usual = typical, lastGuess = typical;
        // A second round, when the first says the surface is not what was first guessed: the guess is used to tell how
        // much glare still reaches the views that give each spot's own color.
        for (int pass = 0; pass < 2; pass++) {
        const float guess = lastGuess = usual;
        part.assign(PARTS, {});
        close.assign(PARTS, 0);
        seen.assign(PARTS, 0);
        parallel(PARTS, PARTS, [&](int c) {
            std::vector<std::vector<Look>> row;
            std::vector<float> us, vs;
            for (int y = c * ROWS; y < H; y += PARTS * ROWS) {
                gather(toPlane, y, row, us, vs);
                for (int x = 0; x < W; x += COLS) {
                    const auto& o = row[x];
                    const int g = group[(size_t)y * W + x];
                    if (g == 255 || o.size() < 3) continue;
                    // The spot's own color, only from views well away from the glare.
                    float rh = 0;
                    int away = 0;
                    for (int k = 0; k < 3; k++) {
                        float s = 0, t = 1e-12f;
                        away = 0;
                        for (const Look& q : o) {
                            if (q.t < FAR * FAR) continue;
                            const float soft = 0.05f * std::max(rh, 0.05f) * q.aa + 0.002f, d = k ? (q.value - rh * q.aa - q.flash * lobe(guess, q.t)) / soft : 0;
                            const float w = q.edge * (q.lamp > 0.003f ? 0.02f : 1.f) / (1 + d * d / 5);
                            s += w * q.aa * (q.value - q.flash * lobe(guess, q.t)); t += w * q.aa * q.aa;
                            away++;
                        }
                        rh = std::max(0.004f, s / t);
                    }
                    if (away < 3) continue;
                    seen[c]++;
                    bool glared = false;
                    Curve& curve = part[c][g];
                    for (const Look& q : o) {
                        const float slope = std::sqrt(q.t);
                        const int b = (int)(slope / BIN);
                        glared |= slope < NEAR;
                        if (b >= BINS) continue;
                        const float w = q.edge * (q.lamp > 0.003f ? 0.02f : 1.f);
                        curve.w[b] += w; curve.t[b] += w * slope;
                        curve.e[b] += w * std::clamp((q.value - rh * q.aa) / q.flash, -1.f, 40.f);
                    }
                    close[c] += glared;
                }
            }
        });
        curve = {};
        for (auto& p : part) for (int g = 0; g < GROUPS; g++) curve[g].add(p[g]);
        Curve whole;
        for (const Curve& c : curve) whole.add(c);
        if (drowned || !fitCurve(whole, guess, usual) || std::abs(usual - guess) < 0.06f) break;
        }
        if (LOG) for (int g = 0; g < GROUPS; g++) for (int b = 0; b < BINS; b++) if (curve[g].w[b] > 0)
            printf("curve %d %d %.0f %.5f %.6f\n", g, b, curve[g].w[b], curve[g].t[b] / curve[g].w[b], curve[g].e[b] / curve[g].w[b]);
        float value[GROUPS];
        for (int g = 0; g < GROUPS; g++) if (drowned || !fitCurve(curve[g], lastGuess, value[g])) value[g] = usual;
        rough = Img(W, H, usual);
        for (size_t i = 0; i < group.size(); i++) if (group[i] != 255) rough.d[i] = value[group[i]];
        rough = box(box(rough, 2), 2);
        stats.roughness = usual;
        stats.roughnessMeasured = std::accumulate(close.begin(), close.end(), 0.0) / std::max(1.0, std::accumulate(seen.begin(), seen.end(), 0.0));
    }

    // Fine slopes: how the detail around each spot changes as the flash moves. Only detail against its own surroundings
    // counts, so slow changes in the light cannot turn into hills, and frame edges leave no steps.
    // known holds slopes measured from the photos alone, as x and y pairs. The sweep decides how much of each is true.
    void fineRelief(const Mat& toPlane, const std::vector<Img>& known, std::vector<double>& share, Img& h) {
        const int W = CW / 2, H = CH / 2, reach = 14;
        parallel((int)sources.size(), 8, [&](int i) {
            Source& s = sources[i];
            const Frame& f = frames[s.frame];
            // The model drawn into the frame: walk the canvas, and spread what is left over into the picture's own grid.
            Img e(s.q.w, s.q.h), n(s.q.w, s.q.h);
            std::vector<float> us, vs;
            for (int y = f.oy / 2; y < std::min(H, (f.oy + f.bh) / 2); y++) {
                const auto [a, b] = trace(f, y, us, vs);
                for (int x = a; x < b; x++) {
                    const float r = base.at(x, y);
                    if (r <= 0 || us[x] < 0 || vs[x] < 0 || us[x] > 1 || vs[x] > 1) continue;
                    double X, Y;
                    Look o;
                    apply(toPlane, 2 * x + 0.5, 2 * y + 0.5, X, Y);
                    if (!look(s, us[x], vs[x], (float)X, (float)Y, o)) continue;
                    const float d = o.value - r * o.aa, px = us[x] * s.q.w - 0.5f, py = vs[x] * s.q.h - 0.5f;
                    const int ix = (int)px, iy = (int)py;
                    if (ix < 0 || iy < 0 || ix >= s.q.w - 1 || iy >= s.q.h - 1) continue;
                    const float u = px - ix, v = py - iy, k[4] = {(1 - u) * (1 - v), u * (1 - v), (1 - u) * v, u * v};
                    for (int q = 0; q < 4; q++) { const size_t at = (size_t)(iy + q / 2) * s.q.w + ix + q % 2; e.d[at] += k[q] * d; n.d[at] += k[q]; }
                }
            }
            for (int k = 0; k < 3; k++) { e = box(e, reach); n = box(n, reach); }
            for (size_t q = 0; q < e.d.size(); q++) e.d[q] = n.d[q] > 0.3f ? e.d[q] / n.d[q] : 1e3f;    // The broad part.
            s.fine = std::move(e);
        });
        Img uneven(W, H);
        for (int y = 1; y < H - 1; y++) for (int x = 1; x < W - 1; x++)
            uneven.at(x, y) = std::hypot(base.at(x + 1, y) - base.at(x - 1, y), base.at(x, y + 1) - base.at(x, y - 1)) / 2;
        const float r0 = std::max(0.25f, typical);
        float prior = 1 / (0.3f * 0.3f);
        Img A(W, H), B(W, H), C(W, H), P(W, H), Q(W, H);
        // How strongly glints flicker around the glare shows how steep the small bumps are, wherever they may be.
        std::vector<std::array<double, 2>> glint(H, std::array<double, 2>{});
        parallel(H, 64, [&](int y) {
            static thread_local std::vector<std::vector<Look>> row;
            static thread_local std::vector<float> us, vs;
            gather(toPlane, y, row, us, vs);
            struct T { float e, a, x, y, s; };
            std::vector<T> l;
            for (int x = 0; x < W; x++) {
                const float r = base.at(x, y);
                l.clear();
                for (auto& o : row[x]) if (o.fine < 100) {
                    const float g = o.flash * lobe(r0, o.t), d = 2 * o.flash * lobeSlope(r0, o.t) * (1 + o.t);
                    l.push_back({o.value - r * o.aa - o.fine, o.aa, r * o.flash * o.sx - d * o.hx, r * o.flash * o.sy - d * o.hy,
                                 (0.015f * r + 0.35f * uneven.at(x, y)) * o.aa + 0.35f * g + 0.0006f + o.lamp});
                }
                for (size_t k = 0, i = 0; k < row[x].size(); k++) {
                    const Look& o = row[x][k];
                    if (o.fine >= 100) continue;
                    const T& t = l[i++];
                    const float g = o.flash * lobe(r0, o.t), tan2 = o.t;
                    if (tan2 < 0.0016f || tan2 > 0.02f || g < 0.25f * r * o.aa || o.lamp > 0.003f || uneven.at(x, y) > 0.02f * r) continue;
                    const double e = std::min(std::fabs(t.e), 2 * g), n = (0.015 * r + 0.5 * uneven.at(x, y)) * o.aa + 0.0006, w = 1 / ((double)g * g);
                    glint[y][0] += w * (e * e - n * n); glint[y][1] += w * (t.x * t.x + t.y * t.y) / 2;
                }
                if (l.size() < 5) continue;
                double p = 0, q = 0, c = 0, a11 = 0, a12 = 0, a22 = 0, g1 = 0, g2 = 0;
                for (int k = 0; k < 4; k++) {
                    double m00 = 1e-9, m01 = 0, m02 = 0, m11 = 0, m12 = 0, m22 = 0, b0 = 0, b1 = 0, b2 = 0;
                    for (auto& t : l) {
                        const double z = (t.e - c * t.a - p * t.x - q * t.y) / t.s, w = 1 / ((1 + z * z / 5) * t.s * t.s);
                        m00 += w * t.a * t.a; m01 += w * t.a * t.x; m02 += w * t.a * t.y;
                        m11 += w * t.x * t.x; m12 += w * t.x * t.y; m22 += w * t.y * t.y;
                        b0 += w * t.a * t.e; b1 += w * t.x * t.e; b2 += w * t.y * t.e;
                    }
                    a11 = m11 - m01 * m01 / m00; a12 = m12 - m01 * m02 / m00; a22 = m22 - m02 * m02 / m00;
                    g1 = b1 - m01 * b0 / m00; g2 = b2 - m02 * b0 / m00;
                    const double u = a11 + prior, v = a22 + prior, d = u * v - a12 * a12;
                    p = (v * g1 - a12 * g2) / d; q = (u * g2 - a12 * g1) / d; c = (b0 - m01 * p - m02 * q) / m00;
                }
                // Where the color changes sharply, tiny height differences slide it along with the light, which looks just
                // like a slope and does not average out. Such spots never count as well measured.
                const double doubt = 1.5 * uneven.at(x, y) / r + 0.004, cap = 1 / (1 + doubt * doubt * (a11 + a22) / 2);
                a11 *= cap; a12 *= cap; a22 *= cap; g1 *= cap; g2 *= cap;
                A.at(x, y) = (float)a11; B.at(x, y) = (float)a12; C.at(x, y) = (float)a22; P.at(x, y) = (float)g1; Q.at(x, y) = (float)g2;
            }
        });
        const int bands = (int)known.size() / 2;
        share.assign(bands, 0);
        {
            std::vector<double> m(bands * bands, 0), g(bands, 0);
            for (int y = 2; y < H; y += 3) for (int x = 2; x < W; x += 3) {
                const double a = A.at(x, y), b = B.at(x, y), c = C.at(x, y);
                if (a <= 0) continue;
                const double most = 4 / (0.02 + a + c);         // No single spot decides.
                for (int i = 0; i < bands; i++) {
                    const double u = known[2 * i].at(x, y), v = known[2 * i + 1].at(x, y);
                    g[i] += most * (u * P.at(x, y) + v * Q.at(x, y));
                    for (int j = 0; j < bands; j++) m[i * bands + j] += most * (u * (a * known[2 * j].at(x, y) + b * known[2 * j + 1].at(x, y)) + v * (b * known[2 * j].at(x, y) + c * known[2 * j + 1].at(x, y)));
                }
            }
            for (int i = 0; i < bands; i++) m[i * (bands + 1)] = m[i * (bands + 1)] * 1.01 + 1e-9;
            if (bands && solve(m, g, bands)) for (int i = 0; i < bands; i++) share[i] = std::clamp(g[i], 0.0, 1.6);
            for (double& v : share) if (v < 0.1) v = 0;
            // What the photos already explain is taken out. Only the rest is measured again.
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                float u = 0, v = 0;
                for (int i = 0; i < bands; i++) { u += (float)share[i] * known[2 * i].at(x, y); v += (float)share[i] * known[2 * i + 1].at(x, y); }
                P.at(x, y) -= A.at(x, y) * u + B.at(x, y) * v; Q.at(x, y) -= B.at(x, y) * u + C.at(x, y) * v;
            }
            if (LOG) for (double v : share) printf("share %.2f\n", v);
        }
        // How steep this surface usually is: the steepness that explains the measured slopes best.
        {
            double best = -1e30;
            float steep = 0.03f;
            for (float d : {0.03f, 0.05f, 0.08f, 0.12f, 0.2f, 0.3f, 0.5f}) {
                double sum = 0;
                const double k = 1 / (d * d);
                for (int y = 3; y < H; y += 7) for (int x = 3; x < W; x += 7) {
                    const double u = A.at(x, y) + k, v = C.at(x, y) + k, b = B.at(x, y), det = u * v - b * b;
                    if (A.at(x, y) <= 0) continue;
                    const double g1 = P.at(x, y), g2 = Q.at(x, y);
                    const double e = 0.5 * (v * g1 * g1 - 2 * b * g1 * g2 + u * g2 * g2) / det - 0.5 * std::log(det / (k * k));
                    sum += std::min(e, 30.0);
                }
                if (sum > best) { best = sum; steep = d; }
            }
            prior = 1 / (steep * steep);
            if (LOG) printf("steepness %.2f\n", steep);
        }
        // One connected surface through all slopes, each counted by how well it was seen, flat where nothing was.
        h = Img(W, H);
        const size_t n = h.d.size();
        const float back = prior / (6.25f * reach * reach);
        Img r(W, H), D(W, H), z(W, H), p(W, H), Ap(W, H), fx(W, H), fy(W, H);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            float v = 0, d = back;
            if (x < W - 1) { v += P.at(x, y); d += A.at(x, y) + prior; }
            if (x > 0) { v -= P.at(x - 1, y); d += A.at(x - 1, y) + prior; }
            if (y < H - 1) { v += Q.at(x, y); d += C.at(x, y) + prior; }
            if (y > 0) { v -= Q.at(x, y - 1); d += C.at(x, y - 1) + prior; }
            r.at(x, y) = v; D.at(x, y) = d; z.at(x, y) = p.at(x, y) = v / d;
        }
        auto dot = [&](const Img& a, const Img& b) {
            std::vector<double> s(H, 0);
            parallel(H, 16, [&](int y) { double t = 0; for (int x = 0; x < W; x++) t += (double)a.at(x, y) * b.at(x, y); s[y] = t; });
            return std::accumulate(s.begin(), s.end(), 0.0);
        };
        double rz = dot(r, z);
        for (int k = 0; k < 60 && rz > 0; k++) {
            parallel(H, 16, [&](int y) {
                for (int x = 0; x < W; x++) {
                    const float a = x < W - 1 ? p.at(x, y) - p.at(x + 1, y) : 0, b = y < H - 1 ? p.at(x, y) - p.at(x, y + 1) : 0;
                    fx.at(x, y) = (A.at(x, y) + prior) * a + B.at(x, y) * b;
                    fy.at(x, y) = B.at(x, y) * a + (C.at(x, y) + prior) * b;
                }
            });
            parallel(H, 16, [&](int y) {
                for (int x = 0; x < W; x++) {
                    float v = back * p.at(x, y);
                    if (x < W - 1) v += fx.at(x, y);
                    if (x > 0) v -= fx.at(x - 1, y);
                    if (y < H - 1) v += fy.at(x, y);
                    if (y > 0) v -= fy.at(x, y - 1);
                    Ap.at(x, y) = v;
                }
            });
            const float al = (float)(rz / dot(p, Ap));
            for (size_t i = 0; i < n; i++) { h.d[i] += al * p.d[i]; r.d[i] -= al * Ap.d[i]; z.d[i] = r.d[i] / D.d[i]; }
            const double next = dot(r, z);
            const float be = (float)(next / rz);
            rz = next;
            for (size_t i = 0; i < n; i++) p.d[i] = z.d[i] + be * p.d[i];
        }
        double a = 0, b = 0, have = 0, count = 0;
        for (auto& g : glint) { a += g[0]; b += g[1]; }
        for (int y = 2; y < H - 2; y += 2) for (int x = 2; x < W - 2; x += 2) if (A.at(x, y) > 0) {
            const double u = h.at(x, y) - h.at(x + 1, y), v = h.at(x, y) - h.at(x, y + 1);
            have += u * u + v * v; count += 2;
        }
        if (LOG) printf("bumps: glints say %.4f, found %.4f from %.0f\n", b > 0 ? std::sqrt(std::max(0.0, a / b)) : 0, std::sqrt(have / std::max(1.0, count)), b);
    }

    // Broad shapes: raised spots slide differently between views. What is left of the lens's distortion slides too, but
    // stays fixed in the picture while the surface moves, so with many views the two can be told apart. Heights in half
    // pixels on the working grid. Only what two halves of the pictures agree on is kept, so a flat surface stays flat.
    // The local alignment of every frame, explained as: a lens error fixed in the picture, plus each frame's own
    // leftover misplacement, plus height times viewing direction.
    struct Slides {
        struct Slide { int node, bin; double w, keep, dx, dy, fx, fy, u, v; };
        struct Node { double w = 0, dx = 0, dy = 0, fx = 0, fy = 0, h = 0, den = 0; };
        static constexpr int DW = 24, DH = 18;
        int n = 0;
        std::vector<std::vector<Slide>> all;                                // Per frame.
        std::vector<double> lensX = std::vector<double>(DW * DH, 0), lensY = std::vector<double>(DW * DH, 0);
        std::vector<std::array<double, 12>> pull;                           // Each frame's own leftover misplacement.
        std::vector<Node> node[3];                                          // Even frames, odd frames, all of them.

        static void own(const std::array<double, 12>& c, const Slide& s, double& x, double& y) {
            const double t[6] = {1, s.u, s.v, s.u * s.u, s.u * s.v, s.v * s.v};
            x = y = 0;
            for (int i = 0; i < 6; i++) { x += c[i] * t[i]; y += c[6 + i] * t[i]; }
        }
        void heights(int half) {
            auto& o = node[half];
            o.assign(n, Node{});
            auto each = [&](auto f) { for (int k = 0; k < (int)all.size(); k++) if (half == 2 || k % 2 == half) for (auto& s : all[k]) {
                double x, y;
                own(pull[k], s, x, y);
                f(o[s.node], s, s.w * s.keep, s.fx - x - lensX[s.bin], s.fy - y - lensY[s.bin]);
            } };
            each([](Node& q, const Slide& s, double w, double fx, double fy) { q.w += w; q.dx += w * s.dx; q.dy += w * s.dy; q.fx += w * fx; q.fy += w * fy; });
            for (auto& q : o) if (q.w > 0) { q.dx /= q.w; q.dy /= q.w; q.fx /= q.w; q.fy /= q.w; }
            each([](Node& q, const Slide& s, double w, double fx, double fy) {
                const double dx = s.dx - q.dx, dy = s.dy - q.dy;
                q.h += w * (dx * (fx - q.fx) + dy * (fy - q.fy)); q.den += w * (dx * dx + dy * dy);
            });
            for (auto& q : o) q.h /= q.den + 0.05;
        }
    };

    // Fits the lens error and each frame's misplacement. "used" lists the frames, one entry of the result for each.
    Slides fitSlides(const std::vector<int>& used, const std::vector<Pose>& pose, const Mat& toPlane) const {
        const int gw = CW / NODE + 2, gh = CH / NODE + 2, K = (int)used.size();
        constexpr int DW = Slides::DW, DH = Slides::DH;
        using Slide = typename Slides::Slide;
        Slides o;
        o.n = gw * gh;
        o.all.resize(K);
        o.pull.assign(K, std::array<double, 12>{});
        parallel(K, 16, [&](int k) {
            const Frame& f = frames[used[k]];
            const Pose& p = pose[used[k]];
            for (int b = 0; b < f.flow.h; b++) for (int a = 0; a < f.flow.w; a++) {
                const int x = a + f.ox / NODE, y = b + f.oy / NODE;
                const double w = used[k] == ref ? 1 : f.flow.ok[(size_t)b * f.flow.w + a];
                if (x >= gw || y >= gh || w <= 0 || !inside(f, (float)x * NODE, (float)y * NODE, 4)) continue;
                float u, v;
                f.toFrame((float)x * NODE, (float)y * NODE, u, v);
                double X, Y;
                apply(toPlane, x * NODE, y * NODE, X, Y);
                const size_t q = (size_t)b * f.flow.w + a;
                o.all[k].push_back({y * gw + x, std::clamp((int)(v / hh * DH), 0, DH - 1) * DW + std::clamp((int)(u / hw * DW), 0, DW - 1),
                                    w, 1, (X - p.x) / p.z, (Y - p.y) / p.z, f.flow.x[q], f.flow.y[q], u / hw - 0.5, v / hh - 0.5});
            }
        });
        for (int round = 0; round < 8; round++) {
            o.heights(2);
            std::vector<double> sx(DW * DH, 0), sy(DW * DH, 0), sw(DW * DH, 0.5);
            for (int k = 0; k < K; k++) {
                std::vector<double> A(36, 0), bx(6, 0), by(6, 0);
                for (Slide& s : o.all[k]) {
                    const auto& q = o.node[2][s.node];
                    double x, y;
                    Slides::own(o.pull[k], s, x, y);
                    const double ex = s.fx - q.fx - q.h * (s.dx - q.dx), ey = s.fy - q.fy - q.h * (s.dy - q.dy);
                    const double rx = ex - x - o.lensX[s.bin], ry = ey - y - o.lensY[s.bin];
                    s.keep = 1 / (1 + (rx * rx + ry * ry) / 0.25);
                    const double w = s.w * s.keep, t[6] = {1, s.u, s.v, s.u * s.u, s.u * s.v, s.v * s.v};
                    sx[s.bin] += w * (ex - x); sy[s.bin] += w * (ey - y); sw[s.bin] += w;
                    for (int i = 0; i < 6; i++) { for (int j = 0; j < 6; j++) A[i * 6 + j] += w * t[i] * t[j]; bx[i] += w * t[i] * (ex - o.lensX[s.bin]); by[i] += w * t[i] * (ey - o.lensY[s.bin]); }
                }
                if (used[k] == ref) continue;
                for (int i = 0; i < 6; i++) A[i * 7] += 0.5;
                auto A2 = A;
                if (solve(A, bx, 6) && solve(A2, by, 6)) for (int i = 0; i < 6; i++) { o.pull[k][i] = bx[i]; o.pull[k][6 + i] = by[i]; }
            }
            for (size_t i = 0; i < sx.size(); i++) { o.lensX[i] = sx[i] / sw[i]; o.lensY[i] = sy[i] / sw[i]; }
        }
        return o;
    }

    Img broadShape(const std::vector<int>& used, const std::vector<Pose>& pose, const Mat& toPlane) const {
        const int gw = CW / NODE + 2, gh = CH / NODE + 2, n = gw * gh;
        constexpr int DW = Slides::DW, DH = Slides::DH;
        Slides fit = fitSlides(used, pose, toPlane);
        fit.heights(0); fit.heights(1); fit.heights(2);
        const auto& node = fit.node;
        const auto& lensX = fit.lensX;
        const auto& lensY = fit.lensY;
        // Spread each spot's height over its neighbours by how well it was seen, falling back to flat.
        auto spread = [&](int half) {
            Img a(gw, gh), w(gw, gh);
            const int T = 10;
            std::vector<double> c(T, 0);
            auto terms = [&](int i, double* t) {
                const double x = 2.0 * (i % gw) / gw - 1, y = 2.0 * (i / gw) / gh - 1;
                int k = 0;
                for (int d = 0; d <= 3; d++) for (int e = 0; e <= d; e++) t[k++] = std::pow(x, d - e) * std::pow(y, e);
            };
            double t[T];
            for (int i = 0; i < n; i++) { w.d[i] = (float)std::clamp((node[half][i].den - 0.3) / 1.2, 0.0, 1.0); a.d[i] = (float)node[half][i].h; }
            // A gentle bend across the whole scan looks exactly like leftover lens error, so it cannot be measured.
            for (int pass = 0; pass < 4; pass++) {
                std::vector<double> A(T * T, 0), b(T, 0);
                for (int i = 0; i < n; i++) if (w.d[i] > 0) {
                    terms(i, t);
                    double e = a.d[i];
                    for (int r = 0; r < T; r++) e -= c[r] * t[r];
                    const double k = w.d[i] / (1 + (pass ? e * e / 4 : 0));
                    for (int r = 0; r < T; r++) { for (int q = 0; q < T; q++) A[r * T + q] += k * t[r] * t[q]; b[r] += k * t[r] * a.d[i]; }
                }
                for (int r = 0; r < T; r++) A[r * (T + 1)] += 1e-2;
                if (!solve(A, b, T)) break;
                c = b;
            }
            for (int i = 0; i < n; i++) { terms(i, t); for (int r = 0; r < T; r++) a.d[i] -= (float)(c[r] * t[r]); }
            for (int i = 0; i < n; i++) a.d[i] *= w.d[i];
            a = box(a, 1); w = box(w, 1);
            for (int i = 0; i < n; i++) a.d[i] /= w.d[i] + 0.15f;
            return a;
        };
        const Img a = spread(0), b = spread(1);
        Img o = spread(2), both(gw, gh), size(gw, gh);
        for (int i = 0; i < n; i++) { both.d[i] = a.d[i] * b.d[i]; size.d[i] = (a.d[i] * a.d[i] + b.d[i] * b.d[i]) / 2; }
        both = box(box(both, 4), 4); size = box(box(size, 4), 4);
        double q = 0, r = 0;
        for (int i = 0; i < n; i++) {
            q += o.d[i] * o.d[i];
            const float share = both.d[i] / (size.d[i] + 0.4f);      // The constant is the smallest relief this can tell from errors.
            o.d[i] *= std::clamp((share - 0.4f) / 0.4f, 0.f, 1.f);
            r += o.d[i] * o.d[i];
        }
        if (LOG) { double l = 0; for (double v : lensX) l += v * v; for (double v : lensY) l += v * v; printf("broad: measured %.2f kept %.2f lens %.2f half px\n", std::sqrt(q / n), std::sqrt(r / n), std::sqrt(l / lensX.size())); }
        Img g(CW / 2, CH / 2);
        parallel(g.h, 64, [&](int y) { for (int x = 0; x < g.w; x++) g.at(x, y) = o.bilinear((2 * x + 0.5f) / NODE, (2 * y + 0.5f) / NODE); });
        return box(box(g, 5), 5);
    }

    // ---- Shape from the shots' angles ----

    // A raised spot lies a little differently in pictures taken from different places, in any light. So every spot tries
    // a range of heights and keeps the one at which the shots agree best. Then one surface is fitted through these,
    // trusting each spot as far as its match deserves. Returns heights in canvas half pixels, positive towards the camera,
    // or nothing with fewer than 3 positions.
    Img angleShape(const std::atomic<bool>& stop) const {
        std::vector<int> used, photos;
        for (int i = 0; i < (int)frames.size(); i++) if (frames[i].used) {
            used.push_back(i);
            if (frames[i].sharpest) photos.push_back(i);
        }
        if (photos.size() < 3) return Img();
        Mat toCanvas;
        const auto pose = poses(used, toCanvas);
        const Mat toPlane = inverse(toCanvas);
        Img start, unused;     // Rough heights on the alignment grid, where the search begins.
        parallax(used, pose, toPlane, start, unused);
        const Slides fit = fitSlides(photos, pose, toPlane);
        constexpr int DW = Slides::DW, DH = Slides::DH;
        Img lensX(DW, DH), lensY(DW, DH);
        for (int i = 0; i < DW * DH; i++) { lensX.d[i] = (float)fit.lensX[i]; lensY.d[i] = (float)fit.lensY[i]; }
        const int K = (int)photos.size();
        std::vector<Img> detail(K);
        parallel(K, 8, [&](int k) { detail[k] = contrast(halfLuma(*frames[photos[k]].raw)); });

        // The search, tile by tile. What it finds is collected at half the canvas's size, with how much to believe it.
        constexpr int STEPS = 12, R = 6, T = 256, RIM = 48;
        const int W = CW / 2, H = CH / 2;
        Img data(W, H), trust(W, H), covered(W, H);
        const Pose& home = pose[ref];
        parallel((CW + T - 1) / T * ((CH + T - 1) / T), 16, [&](int t) {
            if (stop) return;
            const int tx = (CW + T - 1) / T, x0 = (t % tx) * T, y0 = (t / tx) * T;
            const int ax = std::max(0, x0 - R), ay = std::max(0, y0 - R), bx = std::min(CW, x0 + T + R), by = std::min(CH, y0 + T + R);
            const int w = bx - ax, h = by - ay, n = w * h;
            // For each shot: where each spot of the tile lies in it at the starting height, and how that moves with height.
            struct Where { int k; std::vector<float> u, v, du, dv; std::vector<uint8_t> in; };
            std::vector<Where> at;
            for (int k = 0; k < K; k++) {
                const Frame& f = frames[photos[k]];
                const Pose& p = pose[photos[k]];
                if (!f.covers((float)ax, (float)ay, (float)bx, (float)by)) continue;
                Where q{k, std::vector<float>(n), std::vector<float>(n), std::vector<float>(n), std::vector<float>(n), std::vector<uint8_t>(n, 0)};
                bool any = false;
                for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                    const double px = ax + x, py = ay + y;
                    double X, Y;
                    apply(toPlane, px, py, X, Y);
                    const double dx = (X - p.x) / p.z - (X - home.x) / home.z, dy = (Y - p.y) / p.z - (Y - home.y) / home.z;
                    const double z = start.bilinear((float)(px / NODE), (float)(py / NODE));
                    double a, b;
                    if (!apply(f.H, px + z * dx, py + z * dy, a, b)) continue;
                    f.bend->toRaw(a, b);
                    // The lens error and the shot's own misplacement at this place in the picture.
                    typename Slides::Slide here{};
                    here.u = a / hw - 0.5; here.v = b / hh - 0.5;
                    double ox, oy;
                    Slides::own(fit.pull[k], here, ox, oy);
                    ox += lensX.bilinear((float)(a / hw * DW - 0.5), (float)(b / hh * DH - 0.5));
                    oy += lensY.bilinear((float)(a / hw * DW - 0.5), (float)(b / hh * DH - 0.5));
                    double a1, b1;
                    if (!apply(f.H, px + ox + z * dx, py + oy + z * dy, a, b) || !apply(f.H, px + ox + (z + 1) * dx, py + oy + (z + 1) * dy, a1, b1)) continue;
                    f.bend->toRaw(a, b);
                    f.bend->toRaw(a1, b1);
                    if (a < RIM || b < RIM || a >= hw - RIM || b >= hh - RIM) continue;    // The lens error is wildest at the rim.
                    const size_t m = (size_t)y * w + x;
                    q.u[m] = (float)a; q.v[m] = (float)b; q.du[m] = (float)(a1 - a); q.dv[m] = (float)(b1 - b); q.in[m] = 1;
                    any = true;
                }
                if (any) at.push_back(std::move(q));
            }
            if (at.size() < 2) return;
            std::vector<float> sum(n), sq(n), num(n), den(n), tmp(n), best(n, -2), below(n, -2), above(n, -2), last(n, -2), pick(n, 0);
            std::vector<uint8_t> count(n, 0), fresh(n, 0);
            std::vector<double> column(w);
            auto spread = [&](std::vector<float>& a) {      // Sums over a square around each spot.
                for (int y = 0; y < h; y++) {
                    const float* r = &a[(size_t)y * w];
                    double s = 0;
                    for (int x = 0; x <= std::min(R, w - 1); x++) s += r[x];
                    for (int x = 0; x < w; x++) {
                        tmp[(size_t)y * w + x] = (float)s;
                        if (x + R + 1 < w) s += r[x + R + 1];
                        if (x - R >= 0) s -= r[x - R];
                    }
                }
                std::fill(column.begin(), column.end(), 0);
                for (int y = 0; y <= std::min(R, h - 1); y++) for (int x = 0; x < w; x++) column[x] += tmp[(size_t)y * w + x];
                for (int y = 0; y < h; y++) {
                    for (int x = 0; x < w; x++) a[(size_t)y * w + x] = (float)column[x];
                    if (y + R + 1 < h) for (int x = 0; x < w; x++) column[x] += tmp[(size_t)(y + R + 1) * w + x];
                    if (y - R >= 0) for (int x = 0; x < w; x++) column[x] -= tmp[(size_t)(y - R) * w + x];
                }
            };
            for (const Where& q : at) for (int m = 0; m < n; m++) count[m] += q.in[m];
            for (int step = -STEPS; step <= STEPS; step++) {
                std::fill(sum.begin(), sum.end(), 0.f);
                std::fill(sq.begin(), sq.end(), 0.f);
                for (const Where& q : at) {
                    const Img& picture = detail[q.k];
                    for (int m = 0; m < n; m++) if (q.in[m]) {
                        const float a = picture.bilinear(q.u[m] + step * q.du[m], q.v[m] + step * q.dv[m]);
                        sum[m] += a; sq[m] += a * a;
                    }
                }
                // How alike the shots are: the average product of every two of them.
                for (int m = 0; m < n; m++) {
                    num[m] = count[m] >= 2 ? sum[m] * sum[m] - sq[m] : 0;
                    den[m] = count[m] >= 2 ? (count[m] - 1) * sq[m] : 0;
                }
                spread(num);
                spread(den);
                for (int m = 0; m < n; m++) {
                    const float c = num[m] / (den[m] + 1e-3f);
                    if (fresh[m]) above[m] = c;
                    fresh[m] = 0;
                    if (c > best[m]) { best[m] = c; below[m] = last[m]; above[m] = -2; pick[m] = (float)step; fresh[m] = 1; }
                    last[m] = c;
                }
            }
            for (int y = y0; y < std::min(2 * H, y0 + T); y++) for (int x = x0; x < std::min(2 * W, x0 + T); x++) {
                const int m = (y - ay) * w + (x - ax);
                if (count[m] < 2) continue;
                covered.at(x / 2, y / 2) = 1;
                if (best[m] < 0.35f) continue;
                float off = 0, bend = 0;
                if (below[m] > -1.5f && above[m] > -1.5f) {
                    bend = 2 * best[m] - below[m] - above[m];
                    if (bend > 1e-6f) off = std::clamp(0.5f * (above[m] - below[m]) / bend, -0.5f, 0.5f);
                }
                // A clear peak where the shots agree well is worth much, a flat or doubtful one little.
                const float doubt = std::max(0.01f, 1 - best[m]) / (std::max(bend, 1e-4f) * (count[m] - 1));
                const float k = 1 / (doubt + 1);
                data.at(x / 2, y / 2) += k * (pick[m] + off + start.bilinear(x / (float)NODE, y / (float)NODE));
                trust.at(x / 2, y / 2) += k;
            }
        });
        detail.clear();
        if (stop) return Img();
        for (size_t i = 0; i < data.d.size(); i++) {
            if (trust.d[i] > 0) data.d[i] /= trust.d[i];
            trust.d[i] /= 4;
        }
        return fitShape(data, trust, covered);
    }

    // The surface through the heights found: stray values are dropped, the camera's tilt and anything broad is taken out,
    // and spots that nothing is known about lie flat.
    Img fitShape(const Img& data, const Img& trust, const Img& covered) const {
        const int W = data.w, H = data.h;
        Img middle(W, H);
        parallel(H, 16, [&](int y) {
            for (int x = 0; x < W; x++) {
                float v[25];
                int k = 0;
                for (int j = std::max(0, y - 2); j <= std::min(H - 1, y + 2); j++)
                    for (int i = std::max(0, x - 2); i <= std::min(W - 1, x + 2); i++) if (trust.at(i, j) > 0) v[k++] = data.at(i, j);
                if (!k) continue;
                std::nth_element(v, v + k / 2, v + k);
                middle.at(x, y) = v[k / 2];
            }
        });
        Img weight(W, H);
        for (size_t i = 0; i < weight.d.size(); i++) {
            const float e = (data.d[i] - middle.d[i]) / 1.5f;
            weight.d[i] = trust.d[i] / (1 + e * e * e * e);
        }
        std::vector<double> c(3, 0);
        for (int pass = 0; pass < 6; pass++) {
            std::vector<double> a(9, 0), b(3, 0);
            for (int y = 0; y < H; y += 2) for (int x = 0; x < W; x += 2) {
                if (weight.at(x, y) <= 0) continue;
                const double t[3] = {1, (double)x / W, (double)y / H}, e = middle.at(x, y) - c[0] - c[1] * t[1] - c[2] * t[2];
                const double k = weight.at(x, y) / (1 + (pass ? e * e / 4 : 0));
                for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) a[i * 3 + j] += k * t[i] * t[j]; b[i] += k * t[i] * middle.at(x, y); }
            }
            for (int i = 0; i < 3; i++) a[i * 4] += 1e-9;
            if (!solve(a, b, 3)) break;
            c = b;
        }
        constexpr float FLAT = 0.004f;      // A weak pull towards flat, which only counts where little else does.
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            const float level = middle.at(x, y) - (float)(c[0] + c[1] * x / W + c[2] * y / H);
            middle.at(x, y) = level * weight.at(x, y) / (weight.at(x, y) + FLAT);
            weight.at(x, y) += FLAT;
        }
        Img o = surfaceThrough(middle, weight);
        for (int pass = 0; pass < 2; pass++) {
            Img again = weight;
            for (size_t i = 0; i < again.d.size(); i++) { const float e = middle.d[i] - o.d[i]; again.d[i] /= 1 + e * e; }
            o = surfaceThrough(middle, again);
        }
        // What is left over broad areas cannot be told from lens error.
        Img sum(W, H), seenShare = covered;
        for (size_t i = 0; i < o.d.size(); i++) sum.d[i] = covered.d[i] * o.d[i];
        constexpr int REACH = 80;
        sum = box(box(sum, REACH), REACH);
        seenShare = box(box(seenShare, REACH), REACH);
        // Where only one shot looked, or none, nothing was measured: that fades to flat.
        const Img inside = box(covered, 10);
        for (size_t i = 0; i < o.d.size(); i++)
            o.d[i] = (o.d[i] - sum.d[i] / (seenShare.d[i] + 1e-6f)) * std::clamp(3 * inside.d[i] - 2, 0.f, 1.f);
        Img full(CW, CH);
        parallel(CH, 64, [&](int y) { for (int x = 0; x < CW; x++) full.at(x, y) = o.bilinear(x / 2.f - 0.25f, y / 2.f - 0.25f); });
        return full;
    }

    // A smooth surface close to the data, closer where it weighs more. Coarse sizes first, so that holes fill in.
    static Img surfaceThrough(const Img& data, const Img& weight) {
        std::vector<Img> d{data}, p{weight};
        for (float& v : p[0].d) v *= 0.5f;
        while (std::min(d.back().w, d.back().h) > 24) {
            const Img &a = d.back(), &k = p.back();
            Img nd(a.w / 2, a.h / 2), np(a.w / 2, a.h / 2);
            for (int y = 0; y < nd.h; y++) for (int x = 0; x < nd.w; x++) {
                float s = 0, ws = 0;
                for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) { const float v = k.at(2 * x + i, 2 * y + j); s += v * a.at(2 * x + i, 2 * y + j); ws += v; }
                nd.at(x, y) = ws > 0 ? s / ws : 0;
                np.at(x, y) = ws;
            }
            d.push_back(std::move(nd));
            p.push_back(std::move(np));
        }
        Img o;
        for (int level = (int)d.size() - 1; level >= 0; level--) {
            const int w = d[level].w, h = d[level].h;
            const bool top = level == (int)d.size() - 1;
            Img n = d[level];
            if (!top) for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) n.at(x, y) = o.at(std::min(x / 2, o.w - 1), std::min(y / 2, o.h - 1));
            o = std::move(n);
            const int rows = 64, blocks = (h + rows - 1) / rows;
            for (int it = 0; it < (top ? 200 : 12); it++) for (int odd = 0; odd < 2; odd++) parallel(blocks, 16, [&](int b) {
                for (int y = b * rows; y < std::min(h, (b + 1) * rows); y++) for (int x = (y + odd) & 1; x < w; x += 2) {
                    float sum = 0, count = 0;
                    if (x > 0) { sum += o.at(x - 1, y); count++; }
                    if (x < w - 1) { sum += o.at(x + 1, y); count++; }
                    if (y > 0) { sum += o.at(x, y - 1); count++; }
                    if (y < h - 1) { sum += o.at(x, y + 1); count++; }
                    const float k = p[level].at(x, y) + 1e-6f;
                    o.at(x, y) = (sum + k * d[level].at(x, y)) / (count + k);
                }
            });
        }
        return o;
    }

    // Where the room drowns the flash, light cannot show the shape. The shots' angles still can.
    void shapeFromAngles(const std::atomic<bool>& stop) {
        const Img shape = angleShape(stop);
        if (shape.d.size() != relief.d.size()) return;
        const float t = flashTrust;
        for (size_t i = 0; i < relief.d.size(); i++) relief.d[i] = t * relief.d[i] + (1 - t) * shape.d[i];
        stats.shapeFromAngles = 1 - t;
    }

    // Glare must not end up in the color. Photos lose their vote where the measured light says they glare, and what is
    // left anyway is taken out by comparing with the even-lit color from the sweep.
    void cleanColor(const Mat& toPlane, float photoShare) {
        const int W = CW / 2, H = CH / 2;
        for (const Source& s : sources) {
            const Frame& f = frames[s.frame];
            if (!f.raw) continue;
            View& v = views.at(f.position);
            parallel(H, 64, [&](int y) {
                static thread_local std::vector<float> us, vs;
                const auto [a, b] = trace(f, y, us, vs);
                for (int x = a; x < b; x++) {
                    if (us[x] < 0 || vs[x] < 0 || us[x] > 1 || vs[x] > 1) continue;
                    Look o;
                    double X, Y;
                    apply(toPlane, 2 * x + 0.5, 2 * y + 0.5, X, Y);
                    float keep = 0;
                    if (look(s, us[x], vs[x], (float)X, (float)Y, o)) {
                        const float g = o.flash * lobe(std::max(typical, 0.25f), o.t) / (0.06f * o.aa * std::max(0.1f, base.at(x, y))), l = o.lamp / (0.02f * o.aa);
                        keep = 1 / (1 + g * g + l * l);
                    }
                    for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {
                        const int p = 2 * x + i - v.x0, q = 2 * y + j - v.y0;
                        if (p >= 0 && q >= 0 && p < v.w && q < v.h) { uint8_t& t = v.trust[(size_t)q * v.w + p]; t = (uint8_t)std::lround(t * keep); }
                    }
                }
            });
        }
        // The merged green as it will be drawn.
        Img m(W, H), w(W, H);
        parallel(H, 64, [&](int y) {
            for (const Frame& f : frames) {
                if (!f.used || 2 * y < f.oy || 2 * y >= f.oy + f.bh) continue;
                const View& v = views.at(f.position);
                const Dng& r = *f.raw;
                for (int x = f.ox / 2; x < std::min(W, (f.ox + f.bw) / 2); x++) {
                    float u, t;
                    f.toFrame(2 * x + 0.5f, 2 * y + 0.5f, u, t);
                    const int a = (int)std::lround(u), b = (int)std::lround(t);
                    if (a < 1 || b < 1 || a >= hw - 1 || b >= hh - 1) continue;
                    float k = v.trust[(size_t)std::clamp(2 * y - v.y0, 0, v.h - 1) * v.w + std::clamp(2 * x - v.x0, 0, v.w - 1)] / 255.f;
                    if (f.sharpest) k += 2e-3f;
                    k *= std::min(1.f, 2.f * std::min({a, b, hw - 1 - a, hh - 1 - b}) / 100.f);
                    if (blown(r, a, b)) continue;
                    float s = 0;
                    for (int q = 0; q < 4; q++) if (r.cfa[q] == 1) s += r.at(2 * a + (q & 1), 2 * b + (q >> 1)) / 2;
                    m.at(x, y) += k * s * cell(f.gain[1], 2.f * x, 2.f * y); w.at(x, y) += k;
                }
            }
        });
        Img seen(W, H), b = base;
        std::vector<float> ratio;
        for (size_t i = 0; i < m.d.size(); i++) {
            if (w.d[i] > 0) m.d[i] /= w.d[i];
            const bool ok = w.d[i] > 0 && base.d[i] > 0;
            seen.d[i] = ok;
            if (!ok) m.d[i] = b.d[i] = 0;
            else if (i % 7 == 0) ratio.push_back(m.d[i] / base.d[i]);
        }
        // The photos' own fine shading, as far as the sweep confirmed it.
        const Img around = box(box(evenLight, 12), 12);
        for (size_t i = 0; i < evenLight.d.size(); i++) evenLight.d[i] = 1 + std::min(1.f, photoShare) * (evenLight.d[i] / std::max(0.2f, around.d[i]) - 1);
        haze = Img(W, H);
        if (ratio.size() < 1000) return;
        std::nth_element(ratio.begin(), ratio.begin() + ratio.size() / 2, ratio.end());
        const float scale = ratio[ratio.size() / 2];
        m = box(box(m, 3), 3); b = box(box(b, 3), 3); seen = box(box(seen, 3), 3);
        Img even(W, H, 1);
        for (size_t i = 0; i < m.d.size(); i++) if (seen.d[i] > 0.3f) {
            const float is = m.d[i] / seen.d[i], should = scale * b.d[i] / seen.d[i];
            // Small differences are uneven light. Anything brighter is glare, which has the color of the light itself.
            const float part = std::clamp(should / std::max(is, 1.f), 0.93f, 1.6f);
            haze.d[i] = std::max(0.f, is - should / part);
            even.d[i] = part;
        }
        parallel(CH, 64, [&](int y) { for (int x = 0; x < CW; x++) evenLight.at(x, y) *= even.bilinear(x / 2.f - 0.25f, y / 2.f - 0.25f); });
    }

    bool measureFromSweep() {
        int moving = 0;
        for (auto& s : sources) moving += frames[s.frame].raw == nullptr;
        stats.sweepUsed = moving;
        if (!swept()) return false;
        std::vector<int> used;
        for (auto& s : sources) used.push_back(s.frame);
        Mat toCanvas;
        const auto pose = poses(used, toCanvas);
        const Mat toPlane = inverse(toCanvas);
        typical = separate(pose, toPlane);
        slopeX = Img(); slopeY = Img();
        evenColor(toPlane);
        // The relief from the photos alone, split into fine and middle sized shapes.
        const Img photo = std::move(relief);
        Img part[2];
        part[0] = box(box(box(photo, 12), 12), 12);
        part[1] = box(box(box(part[0], 40), 40), 40);
        for (size_t i = 0; i < photo.d.size(); i++) { const float f = photo.d[i] - part[0].d[i]; part[1].d[i] = part[0].d[i] - part[1].d[i]; part[0].d[i] = f; }
        std::vector<Img> known;
        const int W = CW / 2, H = CH / 2;
        auto slopes = [&](const Img& a, Img& sx, Img& sy) {     // As the surface leans: positive when it drops to the right or down.
            sx = Img(W, H); sy = Img(W, H);
            for (int y = 0; y < H - 1; y++) for (int x = 0; x < W - 1; x++) {
                auto at = [&](int i, int j) { return (a.at(2 * i, 2 * j) + a.at(2 * i + 1, 2 * j) + a.at(2 * i, 2 * j + 1) + a.at(2 * i + 1, 2 * j + 1)) / 4; };
                const float h = at(x, y);
                sx.at(x, y) = (h - at(x + 1, y)) / 2; sy.at(x, y) = (h - at(x, y + 1)) / 2;
            }
        };
        for (auto& p : part) { Img x, y; slopes(p, x, y); known.push_back(std::move(x)); known.push_back(std::move(y)); }
        Img fine;
        std::vector<double> share;
        fineRelief(toPlane, known, share, fine);
        const Img all = broadShape(used, pose, toPlane);
        // The sweep overrules the photos where it can judge their slopes. When it confirms next to nothing although two
        // halves of the photos see the same shapes, it is the sweep that could not judge (the sharp color changes of a
        // painting do that), and the photos stand.
        const float trust = std::clamp((agree - 0.4f) / 0.12f, 0.f, 1.f) * std::clamp((0.4f - (float)std::max(share[0], share[1])) / 0.3f, 0.f, 1.f);
#ifdef MERGE_LOG
        printf("relief from the photos %.2f\n", trust);
#endif
        relief = Img(CW, CH);
        const float calm = newMethod ? flashTrust : std::max(0.2f, flashTrust);    // Parallax is plain geometry and needs no calming.
        parallel(CH, 64, [&](int y) {
            for (int x = 0; x < CW; x++)
            {
                const float judged = 2 * fine.bilinear(x / 2.f - 0.25f, y / 2.f - 0.25f) + (float)share[0] * part[0].at(x, y) + (float)share[1] * part[1].at(x, y);
                relief.at(x, y) = all.bilinear(x / 2.f - 0.25f, y / 2.f - 0.25f) + calm * (judged + trust * (part[0].at(x, y) + part[1].at(x, y) - judged));
            }
        });
        // Bumps spread the glare. Now that they are known, what is left is the roughness itself.
        slopes(relief, slopeX, slopeY);
        evenColor(toPlane);
        shine(toPlane);
        slopeX = Img(); slopeY = Img();
        cleanColor(toPlane, (float)share[0] + trust * std::max(0.f, 1 - (float)share[0]));
        return true;
    }

    // ---- Smart crop ----

    // Learns what most of the scan looks like (color, brightness, grain, height), marks cells that differ clearly,
    // and returns the largest rectangle without any of them, as left, top, right, bottom in canvas half pixels.
    std::array<int, 4> findTexture() const {
        const int n = cw * ch;
        constexpr int F = 6;
        std::vector<std::array<float, F>> feat(n);
        const Img low = box(mosaic, 2);
        const Img wide = box(mosaic, 7);
        std::vector<uint8_t> ok(n, 0);
        const int few = views.size() >= 4 ? 4 : 1;
        parallel(ch, 16, [&](int cy) {
            for (int cx = 0; cx < cw; cx++) {
                const int i = cy * cw + cx, x0 = std::max(0, cx * CELL - CELL / 2), y0 = std::max(0, cy * CELL - CELL / 2);
                const int x1 = std::min(CW, cx * CELL + CELL / 2), y1 = std::min(CH, cy * CELL + CELL / 2);
                // Relief needs at least two positions, so places seen only once are left out too.
                if (seen[i] < few || surface[1][i] <= 0 || x1 - x0 < 4 || y1 - y0 < 4) continue;
                float fine = 0, coarse = 0, height = 0;
                int count = 0, empty = 0;
                for (int y = y0; y < y1; y += 2) for (int x = x0; x < x1; x += 2) {
                    if (!filled[(size_t)y * CW + x]) { empty++; continue; }
                    const float a = mosaic.at(x, y) - low.at(x, y), b = low.at(x, y) - wide.at(x, y);
                    fine += a * a; coarse += b * b; height += relief.at(x, y); count++;
                }
                if (empty > count / 8) continue;
                ok[i] = 1;
                feat[i] = {std::log(surface[1][i]), std::log(surface[0][i] / surface[1][i]), std::log(surface[2][i] / surface[1][i]),
                           0.5f * std::log(fine / count + 1e-6f), 0.5f * std::log(coarse / count + 1e-6f), height / count};
            }
        });
        // Average over neighbours, so the pattern of the texture itself does not count as a difference.
        auto even = feat;
        for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) if (ok[y * cw + x]) {
            std::array<float, F> s{};
            float c = 0;
            for (int j = std::max(0, y - 1); j <= std::min(ch - 1, y + 1); j++)
                for (int i = std::max(0, x - 1); i <= std::min(cw - 1, x + 1); i++) if (ok[j * cw + i]) {
                    const float w = (i == x ? 2.f : 1.f) * (j == y ? 2.f : 1.f);
                    for (int f = 0; f < F; f++) s[f] += w * feat[j * cw + i][f];
                    c += w;
                }
            for (int f = 0; f < F; f++) even[y * cw + x][f] = s[f] / c;
        }
        const float pxPerMm = (float)(focalHalf / refDistanceMm);
        const float least[F] = {0.10f, 0.05f, 0.06f, 0.16f, 0.16f, 0.35f * pxPerMm};
        const std::vector<uint8_t> none(n, 0);
        auto median = [](std::vector<float>& v) {
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            return v[v.size() / 2];
        };

        // Borders: places where the cells on opposite sides differ much more than cells usually do.
        auto step = [&](int x, int y, int dx, int dy, std::array<float, F>& d) {
            const int a = (y - dy) * cw + x - dx, b = (y + dy) * cw + x + dx;
            if (x < dx || y < dy || x + dx >= cw || y + dy >= ch || !ok[a] || !ok[b]) return false;
            for (int f = 0; f < F; f++) d[f] = std::fabs(even[a][f] - even[b][f]);
            return true;
        };
        std::vector<float> all_[F];
        std::array<float, F> d;
        for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) for (int k = 0; k < 2; k++)
            if (step(x, y, k == 0, k == 1, d)) for (int f = 0; f < F; f++) all_[f].push_back(d[f]);
        if (all_[0].size() < 40) return cover(ok, none);
        float usual[F];
        for (int f = 0; f < F; f++) usual[f] = std::max(least[f], 1.48f * median(all_[f]));
        std::vector<int> region(n, -1);     // -1 not covered, 0 border, then numbered regions.
        for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) if (ok[y * cw + x]) {
            float worst = 0;
            for (int k = 0; k < 2; k++) if (step(x, y, k == 0, k == 1, d)) {
                float r = 0;
                for (int f = 0; f < F; f++) r += d[f] * d[f] / (usual[f] * usual[f]);
                worst = std::max(worst, r);
            }
            region[y * cw + x] = worst > 4.5f * 4.5f ? 0 : -2;
        }
        auto grow = [&](int start, const std::function<bool(int)>& same) {
            std::vector<int> g = {start};
            std::vector<uint8_t> in(n, 0);
            in[start] = 1;
            for (size_t k = 0; k < g.size(); k++) for (int e = 0; e < 4; e++) {
                const int x = g[k] % cw + (e == 0) - (e == 1), y = g[k] / cw + (e == 2) - (e == 3), q = y * cw + x;
                if (x < 0 || y < 0 || x >= cw || y >= ch || in[q] || !same(q)) continue;
                in[q] = 1;
                g.push_back(q);
            }
            return g;
        };
        std::vector<std::vector<int>> regions;
        for (int i = 0; i < n; i++) if (region[i] == -2) {
            regions.push_back(grow(i, [&](int q) { return region[q] == -2; }));
            for (int q : regions.back()) region[q] = (int)regions.size();
        }
        if (regions.empty()) return cover(ok, none);

        // The largest region is the texture. Others join it if they look alike, such as bricks split by mortar.
        size_t main = 0;
        for (size_t k = 1; k < regions.size(); k++) if (regions[k].size() > regions[main].size()) main = k;
        float mid[F], spread[F];
        for (int f = 0; f < F; f++) {
            std::vector<float> v;
            for (int i : regions[main]) v.push_back(even[i][f]);
            mid[f] = median(v);
            for (float& q : v) q = std::fabs(q - mid[f]);
            spread[f] = std::max(least[f], 1.48f * median(v));
        }
        std::vector<uint8_t> odd(n, 0);
        for (int i = 0; i < n; i++) odd[i] = region[i] == 0;
        for (size_t k = 0; k < regions.size(); k++) {
            if (k == main) continue;
            float r = 0;
            for (int f = 0; f < F; f++) {
                std::vector<float> v;
                for (int i : regions[k]) v.push_back(even[i][f]);
                const float e = (median(v) - mid[f]) / spread[f];
                r += e * e;
            }
            // A patch of its own with a different look is an object, however small.
            if (r > 3.5f * 3.5f) for (int i : regions[k]) odd[i] = regions[k].size() >= 5 ? 3 : 1;
        }
        // Keep small marks and thin lines, which usually belong to the surface, unless they stand up from it.
        std::vector<uint8_t> done(n, 0);
        for (int i = 0; i < n; i++) if (odd[i] && !done[i]) {
            const auto g = grow(i, [&](int q) { return odd[q] != 0; });
            for (int q : g) done[q] = 1;
            bool thick = false;
            for (int q : g) thick |= odd[q] == 3;
            std::vector<float> rise;
            for (int q : g) {
                const int x = q % cw, y = q / cw;
                bool full = x >= 2 && y >= 2 && x < cw - 2 && y < ch - 2;
                for (int b = -2; b <= 2 && full; b++) for (int a = -2; a <= 2 && full; a++) full = odd[(y + b) * cw + x + a];
                thick |= full;
                // Height compared with the texture nearby.
                std::vector<float> near;
                for (int b = std::max(0, y - 4); b <= std::min(ch - 1, y + 4); b++)
                    for (int a = std::max(0, x - 4); a <= std::min(cw - 1, x + 4); a++)
                        if (ok[b * cw + a] && !odd[b * cw + a]) near.push_back(feat[b * cw + a][5]);
                if (!near.empty()) rise.push_back(feat[q][5] - median(near));
            }
            bool raised = false;
            if (g.size() >= 6 && !rise.empty()) {
                std::sort(rise.begin(), rise.end());
                raised = rise[rise.size() * 7 / 10] > 0.5f * pxPerMm;
            }
            if (!thick && !raised) for (int q : g) odd[q] = 2;
        }
        for (auto& o : odd) if (o == 2) o = 0;
        const auto all = cover(ok, none), best = cover(ok, odd);
        auto area = [](const std::array<int, 4>& r) { return (double)(r[2] - r[0]) * (r[3] - r[1]); };
        // If hardly anything is left, the guess was wrong.
        return area(best) > 0.12 * area(all) ? best : all;
    }

    float heightLow = 0, heightHigh = 1;

    void scaleHeights() {
        std::vector<float> v;
        for (int y = 0; y < CH; y += 5) for (int x = 0; x < CW; x += 5)
            if (seen[(size_t)std::min(ch - 1, (y + CELL / 2) / CELL) * cw + std::min(cw - 1, (x + CELL / 2) / CELL)]) v.push_back(relief.at(x, y));
        if (v.size() < 100) v = {0, 1};
        std::sort(v.begin(), v.end());
        heightLow = v[(size_t)((v.size() - 1) * 0.0005)];
        heightHigh = std::max(v[(size_t)((v.size() - 1) * 0.9995)], heightLow + 0.01f);
        // A flat surface must come out an even middle gray, not its tiny errors stretched from black to white.
        const float least = (float)(0.3 / stats.mmPerMapPixel);
        if (newMethod && heightHigh - heightLow < least) {
            const float mid = (heightHigh + heightLow) / 2;
            heightLow = mid - least / 2;
            heightHigh = mid + least / 2;
        }
        stats.heightRange = (heightHigh - heightLow) * stats.mmPerMapPixel;
        std::vector<float> s;
        for (int y = 2; y < CH - 2; y += 5) for (int x = 2; x < CW - 2; x += 5)
            if (seen[(size_t)std::min(ch - 1, (y + CELL / 2) / CELL) * cw + std::min(cw - 1, (x + CELL / 2) / CELL)])
                s.push_back(std::hypot(relief.at(x + 1, y) - relief.at(x - 1, y), relief.at(x, y + 1) - relief.at(x, y - 1)) / 2);
        if (s.size() < 100) return;
        std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
        stats.steepness = s[s.size() / 2];
        // Calmed relief must not get its normals strengthened again.
        if (flashTrust < 1) stats.steepness = std::max(stats.steepness, 0.04);
    }

    // Largest rectangle of cells that are covered and not marked.
    std::array<int, 4> cover(const std::vector<uint8_t>& ok, const std::vector<uint8_t>& odd) const {
        std::vector<int> up(cw, 0);
        int best = 0;
        std::array<int, 4> r = {0, 0, cw, ch};
        for (int y = 0; y < ch; y++) {
            for (int x = 0; x < cw; x++) up[x] = ok[y * cw + x] && !odd[y * cw + x] ? up[x] + 1 : 0;
            for (int x = 0; x < cw; x++) for (int k = x, low = up[x]; k < cw && up[k]; k++) {
                low = std::min(low, up[k]);
                if (low * (k - x + 1) > best) { best = low * (k - x + 1); r = {x, y - low + 1, k + 1, y + 1}; }
            }
        }
        // Cells are centered on multiples of CELL. Marked cells also blur into their neighbours, so stay clear of them.
        const int in = best ? CELL / 4 : 0;
        return {std::clamp(r[0] * CELL - CELL / 2 + in, 0, CW - 8), std::clamp(r[1] * CELL - CELL / 2 + in, 0, CH - 8),
                std::clamp(r[2] * CELL - CELL / 2 - in, 8, CW), std::clamp(r[3] * CELL - CELL / 2 - in, 8, CH)};
    }

    // ---- Color ----

    // What a white surface lit by the phone's torch (about 5000 K) looks like to this sensor.
    static bool torchWhite(const Dng& r, double* o) {
        if (!r.hasMatrix) return false;
        const double xyz[3] = {0.9642, 1, 0.8251};
        double t[3] = {0, 0, 0};
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) t[i] += r.matrix[i * 3 + j] * xyz[j];
        for (int i = 0; i < 3; i++) { o[i] = 0; for (int j = 0; j < 3; j++) o[i] += r.calibration[i * 3 + j] * t[j]; }
        if (o[0] <= 0.05 || o[1] <= 0.05 || o[2] <= 0.05) return false;
        const double g = o[1];
        for (int i = 0; i < 3; i++) o[i] /= g;
        return true;
    }

    void prepareColor() {
        const Dng& r = *frames[ref].raw;
        const Frame& f = frames[ref];
        std::vector<std::array<float, 3>> samples;
        double mean[3] = {0, 0, 0};
        for (int y = 8; y < hh - 8; y += 7) for (int x = 8; x < hw - 8; x += 7) {
            std::array<float, 3> c = {0, 0, 0};
            float n[3] = {0, 0, 0};
            for (int q = 0; q < 4; q++) { c[r.cfa[q]] += r.at(2 * x + (q & 1), 2 * y + (q >> 1)); n[r.cfa[q]]++; }
            // The reference is only shifted on the canvas.
            for (int k = 0; k < 3; k++) { c[k] *= cell(f.gain[k], (float)(x - f.H[2]), (float)(y - f.H[5])) / n[k]; mean[k] += c[k]; }
            samples.push_back(c);
        }
        double white[3], torch[3];
        for (int i = 0; i < 3; i++) white[i] = r.neutral[i] / r.neutral[1];
        // With white balance off, Android writes 1, 1, 1, which no real light gives.
        const bool missing = std::fabs(white[0] - 1) < 0.03 && std::fabs(white[2] - 1) < 0.03;
        const bool haveTorch = torchWhite(r, torch);
        auto off = [](double a, double b) { return a > b * 1.6 || b > a * 1.6; };
        if (haveTorch && flash && (missing || off(white[0], torch[0]) || off(white[2], torch[2]))) {
            std::copy_n(torch, 3, white);
            stats.whiteFromFlash = true;
        } else if (missing && mean[0] > 0 && mean[1] > 0 && mean[2] > 0) {
            // Last resort: assume the surface is gray on average.
            for (int i = 0; i < 3; i++) white[i] = mean[i] / mean[1];
            stats.whiteFromFlash = true;
        }
        std::copy_n(white, 3, neutral);
        const double xyzToRgb[9] = {3.1338561, -1.6168667, -0.4906146, -0.9787684, 1.9161415, 0.0334540, 0.0719453, -0.2289914, 1.4052427};
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) {
            double s = i == j;
            if (r.hasForward) { s = 0; for (int k = 0; k < 3; k++) s += xyzToRgb[i * 3 + k] * r.forward[k * 3 + j]; }
            color[i * 3 + j] = s / white[j];
        }
        // Brightness: put the lightest parts just below white.
        std::vector<float> g;
        for (auto& c : samples) {
            float best = 0;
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

    // ---- Drawing. Output pixels are canvas full pixels times the scale. ----

    static constexpr int STEP = 8;

    // Where a block of output pixels lands in one frame, sampled every STEP pixels.
    struct Lattice {
        int w, h;
        std::vector<float> u, v, g[3];
        float minU, maxU, minV, maxV;
    };

    void lattice(const Frame& f, int x0, int y0, int bw, int bh, Lattice& l) const {
        const float inv = (float)(1 / stats.scale);
        l.w = (bw + STEP - 1) / STEP + 1; l.h = (bh + STEP - 1) / STEP + 1;
        l.u.resize((size_t)l.w * l.h); l.v.resize(l.u.size());
        for (auto& q : l.g) q.resize(l.u.size());
        l.minU = l.minV = 1e9; l.maxU = l.maxV = -1e9;
        for (int j = 0; j < l.h; j++) for (int i = 0; i < l.w; i++) {
            const float hx = (((x0 + i * STEP + 0.5f) * inv - 0.5f) - 0.5f) / 2, hy = (((y0 + j * STEP + 0.5f) * inv - 0.5f) - 0.5f) / 2;
            float u, v;
            f.toFrame(hx, hy, u, v);
            const int q = j * l.w + i;
            l.u[q] = 2 * u + 0.5f; l.v[q] = 2 * v + 0.5f;
            l.minU = std::min(l.minU, l.u[q]); l.maxU = std::max(l.maxU, l.u[q]);
            l.minV = std::min(l.minV, l.v[q]); l.maxV = std::max(l.maxV, l.v[q]);
            for (int c = 0; c < 3; c++) l.g[c][q] = cell(f.gain[c], hx, hy);
        }
    }

    bool touches(const Frame& f, int x0, int y0, int bw, int bh) const {
        const float s = (float)(0.5 / stats.scale);
        return f.covers(x0 * s - 1, y0 * s - 1, (x0 + bw) * s + 1, (y0 + bh) * s + 1);
    }

    // Fills one block of linear camera colors by collecting nearby RAW pixels from every shot.
    void block(int x0, int y0, int bw, int bh, float* rgb, int stride) const {
        const float inv = (float)(1 / stats.scale);
        static thread_local std::vector<float> num, den, clean, hot;
        static thread_local Lattice l;
        num.assign((size_t)bw * bh * 3, 0);
        den.assign((size_t)bw * bh * 3, 0);
        clean.assign((size_t)bw * bh, 0);
        hot.assign((size_t)bw * bh, 0);
        constexpr float BLOWN = 1e-4f;     // What a blown-out spot counts for while any other frame has it.
        // With few shots each one has to cover more area to avoid holes.
        const float count = cell(depth, (x0 + bw / 2) * inv / 2, (y0 + bh / 2) * inv / 2);
        const float sigma = std::clamp(0.7f - 0.32f * (count - 6) / 18, 0.38f, 0.7f);
        const float k = -1 / (2 * sigma * sigma);

        for (const Frame& f : frames) {
            if (!touches(f, x0, y0, bw, bh)) continue;
            lattice(f, x0, y0, bw, bh, l);
            if (l.maxU < 2 || l.maxV < 2 || l.minU > w - 3 || l.minV > h - 3) continue;
            const Dng& r = *f.raw;
            const View& t = views.at(f.position);
            const float clip = r.white * 0.98f;
            for (int y = 0; y < bh; y++) {
                const int lj = y / STEP;
                const float fv = (y % STEP) / (float)STEP;
                const int ty = std::clamp((int)((y0 + y) * inv / 2) - t.y0, 0, t.h - 1);
                for (int x = 0; x < bw; x++) {
                    const int q = lj * l.w + x / STEP;
                    const float fu = (x % STEP) / (float)STEP;
                    const float a = (1 - fu) * (1 - fv), b = fu * (1 - fv), c = (1 - fu) * fv, d = fu * fv;
                    auto mix = [&](const std::vector<float>& m) { return a * m[q] + b * m[q + 1] + c * m[q + l.w] + d * m[q + l.w + 1]; };
                    const float u = mix(l.u), v = mix(l.v);
                    const int px = (int)std::floor(u + 0.5f), py = (int)std::floor(v + 0.5f);
                    if (px < 1 || py < 1 || px >= w - 1 || py >= h - 1) continue;
                    const int tx = std::clamp((int)((x0 + x) * inv / 2) - t.x0, 0, t.w - 1);
                    float weight = t.trust[(size_t)ty * t.w + tx] / 255.f;
                    // One frame of each position always counts a little, so nothing is left empty.
                    if (f.sharpest) weight += 2e-3f;
                    else if (weight < 0.004f) continue;
                    // Fade shots out towards their edges so no seams show.
                    weight *= std::min(1.f, std::min({px, py, w - 1 - px, h - 1 - py}) / 100.f);
                    const float gains[3] = {mix(l.g[0]), mix(l.g[1]), mix(l.g[2])};
                    float wx[3], wy[3];
                    for (int i = -1; i <= 1; i++) {
                        float ex = px + i - u, ey = py + i - v;
                        wx[i + 1] = std::exp(k * ex * ex);
                        wy[i + 1] = std::exp(k * ey * ey);
                    }
                    float* N = &num[((size_t)y * bw + x) * 3];
                    float* D = &den[((size_t)y * bw + x) * 3];
                    float level[9];
                    bool over = false;
                    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
                        level[j * 3 + i + 4] = r.raw(px + i, py + j);
                        over |= level[j * 3 + i + 4] >= clip;
                    }
                    (over ? hot : clean)[(size_t)y * bw + x] += weight;
                    const float share = over ? weight * BLOWN : weight;
                    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
                        const int X = px + i, Y = py + j, s = (Y & 1) * 2 + (X & 1), ch3 = r.cfa[s];
                        const float ww = share * wx[i + 1] * wy[j + 1];
                        N[ch3] += ww * (level[j * 3 + i + 4] - r.black[s]) * gains[ch3];
                        D[ch3] += ww;
                    }
                }
            }
        }
        for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++) {
            const size_t p = (size_t)y * bw + x;
            float* o = &rgb[((size_t)y * stride + x) * 3];
            for (int c = 0; c < 3; c++) o[c] = den[p * 3 + c] > 0 ? num[p * 3 + c] / den[p * 3 + c] : 0;
            const float bad = BLOWN * hot[p];
            if (bad > 0.002f * clean[p]) recover(((x0 + x + 0.5f) * inv - 1) / 2, ((y0 + y + 0.5f) * inv - 1) / 2, bad / (clean[p] + bad), o);
        }
    }

    // Full color at one pixel of one shot (Malvar's method), a fair stand-in for a normal photo.
    void demosaic(const Dng& r, int x, int y, float* o) const {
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

    // Fills one block from whichever single frame sees it best.
    void singleBlock(int x0, int blockY, int bw, int bh, float* rgb, int stride, int skip) const {
        const int y0 = blockY + skip;
        for (int y = 0; y < bh; y++) std::fill_n(&rgb[(size_t)y * stride * 3], (size_t)bw * 3, 0.f);
        const float s = (float)(0.5 / stats.scale);
        const Frame* f = nullptr;
        float best = -1e9;
        for (auto& q : frames) {
            if (!q.sharpest || !touches(q, x0, blockY, bw, 128)) continue;
            float u, v;
            q.toFrame((x0 + bw / 2) * s, (blockY + 64) * s, u, v);
            const float e = std::min({u, v, hw - u, hh - v});
            if (e > best) { best = e; f = &q; }
        }
        if (!f) return;
        Lattice l;
        lattice(*f, x0, y0, bw, bh, l);
        if (l.maxU < 0 || l.maxV < 0 || l.minU > w - 1 || l.minV > h - 1) return;
        auto cubic = [](float t, float* k) {
            k[0] = ((-0.5f * t + 1) * t - 0.5f) * t; k[1] = (1.5f * t - 2.5f) * t * t + 1;
            k[2] = ((-1.5f * t + 2) * t + 0.5f) * t; k[3] = (0.5f * t - 0.5f) * t * t;
        };
        const int left = std::max(-2, (int)std::floor(l.minU) - 2), top = std::max(-2, (int)std::floor(l.minV) - 2);
        const int right = std::min(w + 2, (int)std::ceil(l.maxU) + 3), bottom = std::min(h + 2, (int)std::ceil(l.maxV) + 3);
        const int sw = right - left + 1;
        std::vector<float> src((size_t)sw * (bottom - top + 1) * 3);
        for (int y = top; y <= bottom; y++) for (int x = left; x <= right; x++)
            demosaic(*f->raw, std::clamp(x, 0, w - 1), std::clamp(y, 0, h - 1), &src[((size_t)(y - top) * sw + x - left) * 3]);
        // Which of those lie near a blown-out value.
        const int sh = bottom - top + 1;
        std::vector<uint8_t> near((size_t)sw * sh, 0);
        const float clip = f->raw->white * 0.98f;
        for (int y = 0; y < sh; y++) for (int x = 0; x < sw; x++)
            if (f->raw->raw(std::clamp(x + left, 0, w - 1), std::clamp(y + top, 0, h - 1)) >= clip)
                for (int j = std::max(0, y - 2); j <= std::min(sh - 1, y + 2); j++)
                    for (int i = std::max(0, x - 2); i <= std::min(sw - 1, x + 2); i++) near[(size_t)j * sw + i] = 1;
        for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++) {
            const int q = y / STEP * l.w + x / STEP;
            const float fu = (x % STEP) / (float)STEP, fv = (y % STEP) / (float)STEP;
            const float a = (1 - fu) * (1 - fv), b = fu * (1 - fv), c = (1 - fu) * fv, d = fu * fv;
            auto mix = [&](const std::vector<float>& m) { return a * m[q] + b * m[q + 1] + c * m[q + l.w] + d * m[q + l.w + 1]; };
            const float u = mix(l.u), v = mix(l.v);
            if (u < 0 || v < 0 || u > w - 1 || v > h - 1) continue;
            const int ix = (int)std::floor(u), iy = (int)std::floor(v);
            float kx[4], ky[4], o[3] = {0, 0, 0};
            cubic(u - ix, kx);
            cubic(v - iy, ky);
            for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) {
                const float* p = &src[((size_t)(iy - 1 + j - top) * sw + ix - 1 + i - left) * 3];
                for (int e = 0; e < 3; e++) o[e] += ky[j] * kx[i] * p[e];
            }
            float* out = &rgb[((size_t)y * stride + x) * 3];
            for (int e = 0; e < 3; e++) out[e] = o[e] * mix(l.g[e]);
            const size_t at = (size_t)(iy - top) * sw + ix - left;
            if (near[at] | near[at + 1] | near[at + sw] | near[at + sw + 1])
                recover(((x0 + x + 0.5f) / (float)stats.scale - 1) / 2, ((y0 + y + 0.5f) / (float)stats.scale - 1) / 2, 1, out);
        }
    }
};

std::vector<float> Merger::integrateSlopes(std::vector<float> gx, std::vector<float> gy, int w, int h, float sure) {
    Img x(w, h), y(w, h);
    x.d = std::move(gx);
    y.d = std::move(gy);
    return Impl::integrate(x, y, Img(w, h), Img(w, h, sure)).d;
}

Merger::Merger() : p(new Impl) {}
Merger::~Merger() = default;
const MergeStats& Merger::stats() const { return p->stats; }

std::string Merger::prepare(const std::vector<Shot>& shots, const Lens& lens, const SweepFile& sweep) {
    const double focalPx = lens.focal;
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

    std::vector<int> heads;
    std::map<int, int> headOf;
    for (auto& s : shots) {
        Frame f;
        f.raw.reset(new Dng);
        f.bend = &m.bend;
        if (!f.raw->open(s.file, error)) return error;
        f.position = s.position;
        f.sharpest = first[s.position] == &s;
        // Screen right is sensor +y, screen up is sensor +x, as in Tracker.
        const double px = focalPx / 2 / std::max(3.0, R.distance);
        f.hintX = (s.up - R.up) * px;
        f.hintY = (s.right - R.right) * px;
        if (&s == &R) m.ref = (int)m.frames.size();
        if (f.sharpest) { headOf[s.position] = (int)m.frames.size(); heads.push_back((int)m.frames.size()); }
        m.frames.push_back(std::move(f));
    }
    const Dng& rr = *m.frames[m.ref].raw;
    m.w = rr.w & ~1; m.h = rr.h & ~1;
    m.hw = m.w / 2; m.hh = m.h / 2;
    // full = 2 * half + 0.5
    m.bend.f = lens.focal / 2;
    m.bend.cx = ((lens.cx > 0 ? lens.cx : m.w / 2.0) - 0.5) / 2;
    m.bend.cy = ((lens.cy > 0 ? lens.cy : m.h / 2.0) - 0.5) / 2;
    m.bend.most = 1.2 * (double)(m.hw * m.hw + m.hh * m.hh) / 4 / (m.bend.f * m.bend.f);
    for (int i = 0; i < 5; i++) { m.bend.k[i] = lens.k[i]; m.bend.on |= lens.k[i] != 0; }
    for (auto& f : m.frames) if (f.raw->w != rr.w || f.raw->h != rr.h) return "The shots have different sizes";
    m.stats.positions = (int)first.size();
    progress = 10;

    std::vector<Impl::Spot> spots(heads.size());
    parallel((int)heads.size(), 6, [&](int i) { if (!cancelled) spots[i] = m.describeFrame(m.frames[heads[i]]); });
    if (cancelled) return "Stopped";
    progress = 60;
    const std::vector<int> order = m.place(heads, spots, cancelled);
    if (cancelled) return "Stopped";
    progress = 140;

    m.mosaic = Img(m.CW, m.CH);
    m.filled.assign((size_t)m.CW * m.CH, 0);
    for (size_t i = 0; i < order.size(); i++) {
        if (cancelled) return "Stopped";
        Frame& f = m.frames[heads[order[i]]];
        m.window(f);
        const Img con = contrast(halfLuma(*f.raw));
        f.used = i == 0 || m.align(f, con);
        if (f.used) m.lay(f, con);
        progress = 140 + 160 * (int)(i + 1) / (int)order.size();
    }

    // The other frames of each burst were taken from almost the same spot as the sharpest one.
    std::vector<int> mates;
    for (int i = 0; i < (int)m.frames.size(); i++)
        if (!m.frames[i].sharpest && m.frames[headOf[m.frames[i].position]].used) mates.push_back(i);
    std::atomic<int> done{0};
    parallel((int)mates.size(), 4, [&](int i) {
        if (cancelled) return;
        Frame& f = m.frames[mates[i]];
        const int head = headOf[f.position];
        const Frame& h = m.frames[head];
        const auto& spot = spots[std::find(heads.begin(), heads.end(), head) - heads.begin()];
        const auto found = Impl::straighten(m.link(h, spot, f, m.describeFrame(f), false), m.bend);
        Mat Q;
        std::vector<int> all(found.size());
        for (size_t k = 0; k < all.size(); k++) all[k] = (int)k;
        if (found.size() >= Impl::NEED && fit(found, all, m.hw / 2, Q)) {
            f.H = mul(mul(mul({2, 0, 0.5, 0, 2, 0.5, 0, 0, 1}, Q), {0.5, 0, -0.25, 0, 0.5, -0.25, 0, 0, 1}), h.H);
            m.window(f);
            f.used = m.align(f, contrast(halfLuma(*f.raw)));
        }
        progress = 300 + 100 * ++done / (int)mates.size();
    });
    if (cancelled) return "Stopped";
    m.judge();
    m.flash = flash;
    m.stats.roomShare = flash ? m.roomShare(shots, sweep, heads) : 1;
    m.flashTrust = (float)std::clamp((0.75 - m.stats.roomShare) / 0.25, 0.0, 1.0);
    m.newMethod = newMethod;
    if (newMethod && m.flashTrust > 0 && m.stats.roomShare > 0.05) m.flashMaps(shots, sweep, heads);
    if (flash && sweep.frames.size() >= 15) {
        m.addSweep(shots, sweep, heads, spots, R, focalPx, cancelled, progress);
        if (cancelled) return "Stopped";
    }
    m.light();
    m.prepareColor();
    progress = 465;
    m.refDistanceMm = std::max(3.0, R.distance) * 10;
    m.focalHalf = focalPx / 2;
    m.measureRelief();
    if (cancelled) return "Stopped";
    progress = 480;
    if (!m.sources.empty()) m.measureFromSweep();
    if (cancelled) return "Stopped";
    if ((newMethod || !flash) && m.flashTrust < 1) {
        progress = 485;
        m.shapeFromAngles(cancelled);
        if (cancelled) return "Stopped";
    }
    // A patchy shine map made from too little flash looks worse than one even value.
    if (m.flashTrust < 1) {
        const float typical = (float)m.stats.roughness;
        for (float& v : m.rough.d) v = typical + m.flashTrust * (v - typical);
        m.stats.roughnessMeasured *= m.flashTrust;
    }
    m.sources.clear();
    m.darks.clear();
    progress = 495;
    const auto crop = m.findTexture();
    m.mosaic = Img();
    std::vector<uint8_t>().swap(m.filled);
    for (auto& f : m.frames) if (f.used) m.stats.framesUsed++;
    m.stats.positionsUsed = (int)m.views.size();
    const double limit = std::sqrt(100e6 / (4.0 * m.CW * m.CH));   // At most about 100 megapixels.
    m.stats.scale = std::min(limit, m.stats.positionsUsed >= 6 ? 2 : m.stats.positionsUsed >= 2 ? 1.5 : 1);
    m.stats.height = (int)(2 * m.CW * m.stats.scale);
    m.stats.width = (int)(2 * m.CH * m.stats.scale);
    // Upright: canvas x runs down, canvas y runs right to left.
    const double s = 2 * m.stats.scale;
    m.stats.crop[0] = (int)((m.CH - crop[3]) * s);
    m.stats.crop[1] = (int)(crop[0] * s);
    m.stats.crop[2] = std::min(m.stats.width - m.stats.crop[0], (int)((crop[3] - crop[1]) * s));
    m.stats.crop[3] = std::min(m.stats.height - m.stats.crop[1], (int)((crop[2] - crop[0]) * s));
    m.stats.mapWidth = m.CH;
    m.stats.mapHeight = m.CW;
    m.stats.mmPerMapPixel = m.refDistanceMm / m.focalHalf;
    m.scaleHeights();
    progress = 500;
    return "";
}

void Merger::render(bool merged, uint8_t* rgba, size_t strideBytes) {
    const Impl& m = *p;
    // Work in sensor orientation, then turn the result upright while writing it out.
    const int W = m.stats.height, H = m.stats.width, BAND = 128, PAD = 5;
    const int bands = (H + BAND - 1) / BAND;
    std::atomic<int> done{0};
    const float sigma = 0.6f * (float)m.stats.scale;
    float g[PAD + 1], gs = 0;
    for (int i = 0; i <= PAD; i++) { g[i] = std::exp(-i * i / (2 * sigma * sigma)); gs += i ? 2 * g[i] : g[i]; }
    for (float& v : g) v /= gs;
    parallel(bands, 16, [&](int b) {
        if (cancelled) return;
        const int y0 = b * BAND, y1 = std::min(H, y0 + BAND), t = std::max(0, y0 - PAD), rows = std::min(H, y1 + PAD) - t;
        std::vector<float> rgb((size_t)W * rows * 3), luma((size_t)W * rows), tmp((size_t)W * rows);
        for (int x = 0; x < W; x += 128) {
            if (merged) m.block(x, t, std::min(128, W - x), rows, &rgb[(size_t)x * 3], W);
            else {
                // Pick the frame per fixed block, so the overlapping rows of two bands agree.
                for (int y = t; y < t + rows;) {
                    const int end = std::min(t + rows, (y / BAND + 1) * BAND);
                    m.singleBlock(x, y / BAND * BAND, std::min(128, W - x), end - y, &rgb[((size_t)(y - t) * W + x) * 3], W, y % BAND);
                    y = end;
                }
            }
        }
        const float inv = (float)(1 / m.stats.scale);
        for (size_t i = 0; i < luma.size(); i++) {
            float* q = &rgb[i * 3];
            const float lit = merged ? m.evenLight.bilinear((i % W) * inv / 2, (t + i / W) * inv / 2) : 1.f;
            float fog = merged && m.haze.w ? m.haze.bilinear((i % W) * inv / 4 - 0.25f, (t + i / W) * inv / 4 - 0.25f) : 0.f;
            if (fog > 0) for (int k = 0; k < 3; k++) fog = std::min(fog, 0.5f * std::max(0.f, q[k]) / (float)m.neutral[k]);
            const float c[3] = {(q[0] - fog * (float)m.neutral[0]) * lit, (q[1] - fog * (float)m.neutral[1]) * lit, (q[2] - fog * (float)m.neutral[2]) * lit};
            for (int k = 0; k < 3; k++) {
                float v = (float)(m.color[k * 3] * c[0] + m.color[k * 3 + 1] * c[1] + m.color[k * 3 + 2] * c[2]);
                q[k] = m.curve[(int)(std::clamp(v, 0.f, 1.f) * 4096)];
            }
            luma[i] = 0.25f * q[0] + 0.6f * q[1] + 0.15f * q[2];
        }
        for (int y = 0; y < rows; y++) for (int x = 0; x < W; x++) {
            float s = 0;
            for (int i = -PAD; i <= PAD; i++) s += g[std::abs(i)] * luma[(size_t)y * W + std::clamp(x + i, 0, W - 1)];
            tmp[(size_t)y * W + x] = s;
        }
        for (int y = y0 - t; y < y1 - t; y++) for (int x = 0; x < W; x++) {
            float s = 0;
            for (int i = -PAD; i <= PAD; i++) s += g[std::abs(i)] * tmp[(size_t)std::clamp(y + i, 0, rows - 1) * W + x];
            // Sharpening undoes lens blur but also raises noise. Merging lowers noise, so it can take more.
            const float amount = merged ? 1 + std::min(2.5f, 0.35f * std::sqrt(m.cell(m.depth, x * inv / 2, (t + y) * inv / 2))) : 1;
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

void Merger::maps(uint8_t* rgba, size_t strideBytes, uint16_t* height, uint8_t* rough) const {
    const Impl& m = *p;
    const Img& h = m.relief;
    const int W = m.CW, H = m.CH;
    const float scale = 65535 / (m.heightHigh - m.heightLow);
    parallel(H, 64, [&](int y) {
        for (int x = 0; x < W; x++) {
            const float sx = (h.at(std::min(x + 1, W - 1), y) - h.at(std::max(x - 1, 0), y)) / 2;
            const float sy = (h.at(x, std::min(y + 1, H - 1)) - h.at(x, std::max(y - 1, 0))) / 2;
            // Upright right is canvas -y and upright up is canvas -x, and a normal leans away from the uphill side.
            const float n = 1 / std::sqrt(sx * sx + sy * sy + 1);
            uint8_t* o = rgba + (size_t)x * strideBytes + (size_t)(H - 1 - y) * 4;
            o[0] = (uint8_t)std::lround(127.5f + 127.5f * sy * n);
            o[1] = (uint8_t)std::lround(127.5f + 127.5f * sx * n);
            o[2] = (uint8_t)std::lround(127.5f + 127.5f * n);
            o[3] = 255;
            rough[(size_t)x * H + H - 1 - y] = (uint8_t)std::lround(255 * std::clamp(m.rough.bilinear(x / 2.f - 0.25f, y / 2.f - 0.25f), 0.f, 1.f));
            height[(size_t)x * H + H - 1 - y] = (uint16_t)std::lround(std::clamp((h.at(x, y) - m.heightLow) * scale, 0.f, 65535.f));
        }
    });
}
