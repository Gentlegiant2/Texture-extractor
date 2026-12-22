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
// The canvas is the whole scanned area, in half pixels of the reference shot, shifted so it starts at 0.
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

struct View { int x0 = 0, y0 = 0, w = 0, h = 0; std::vector<int16_t> d; std::vector<uint8_t> trust; };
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
    Img evenLight;                      // Per canvas half pixel: removes leftover shading from the merged color.
    Img rough;                          // Roughness, one value for every 2 x 2 canvas half pixels.
    std::vector<float> white;           // Brightness of each cell's own color, where 1 is a white surface.
    double flashX = 0, flashY = 0;      // Flash next to the lens, in scan distances.
    double shiny = 0;                   // Share of the scan that glares enough to disturb the relief.
    std::vector<int> lightHeads;        // Sharpest frame of each position, with its average colors per cell.
    std::vector<std::vector<float>> lightCells;
    Img relief;                         // Height in canvas half pixels, positive towards the camera.
    Bend bend;
    double focalHalf = 1414;
    double refDistanceMm = 150;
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

    // Average level of each color in every canvas cell.
    void cellColors(const Frame& f, std::vector<float> out[3]) const {
        for (int c = 0; c < 3; c++) out[c].assign((size_t)cw * ch, 0);
        const Dng& r = *f.raw;
        for (int cy = f.oy / CELL; cy < ch && cy * CELL <= f.oy + f.bh + CELL; cy++)
            for (int cx = f.ox / CELL; cx < cw && cx * CELL <= f.ox + f.bw + CELL; cx++) {
                double sum[3] = {0, 0, 0}, cnt[3] = {0, 0, 0};
                for (int j = 0; j < CELL; j++) for (int i = 0; i < CELL; i++) {
                    float x = cx * CELL + i - CELL / 2.f, y = cy * CELL + j - CELL / 2.f, u, v;
                    if (x < 0 || y < 0 || x >= CW || y >= CH) continue;
                    f.toFrame(x, y, u, v);
                    int a = (int)std::lround(u), b = (int)std::lround(v);
                    if (a < 0 || b < 0 || a >= hw || b >= hh) continue;
                    for (int q = 0; q < 4; q++) {
                        int c = r.cfa[q];
                        sum[c] += r.at(2 * a + (q & 1), 2 * b + (q >> 1)); cnt[c]++;
                    }
                }
                for (int c = 0; c < 3; c++) if (cnt[c] > 200) out[c][(size_t)cy * cw + cx] = (float)std::max(sum[c] / cnt[c], 0.5);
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
        for (int i : used) for (size_t q = 0; q < depth.size(); q++) if (cells[i][1][q] > 0) depth[q]++;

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
        for (int c = 0; c < 3; c++) {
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
            for (auto& o : obs) { s[o.cell] += o.weight * even(o); n[o.cell] += o.weight; }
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
        });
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
            struct Sum { float w, x, y, xx, yy, xy, v, vx, vy; };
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
                const float bx = (yy * vx - xy * vy) / det, by = (xx * vy - xy * vx) / det;
                // Brightness if the light came from straight above.
                const float flat = std::clamp(1 - bx * mx - by * my, 0.4f, 2.5f);
                gx.at(x, y) = std::clamp(-bx / flat, -2.f, 2.f);
                gy.at(x, y) = std::clamp(-by / flat, -2.f, 2.f);
                evenLight.at(x, y) = std::clamp(flat, 0.7f, 1.4f);
            }
        });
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
            shading(used, pose, toPlane, gx, gy);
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
        relief = integrate(gx, gy, broad, sure);
        if (views.size() >= 3) {
            measureRoughness(pose, toPlane);
            for (int pass = 0; pass < PASSES && shiny > 0.03; pass++) {
                shading(used, pose, toPlane, gx, gy);
                relief = integrate(gx, gy, broad, sure);
                measureRoughness(pose, toPlane);
            }
        } else rough = Img(CW / 2, CH / 2, 0.8f);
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
        stats.heightRange = (heightHigh - heightLow) * stats.mmPerMapPixel;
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
        if (haveTorch && (missing || off(white[0], torch[0]) || off(white[2], torch[2]))) {
            std::copy_n(torch, 3, white);
            stats.whiteFromFlash = true;
        } else if (missing && mean[0] > 0 && mean[1] > 0 && mean[2] > 0) {
            // Last resort: assume the surface is gray on average.
            for (int i = 0; i < 3; i++) white[i] = mean[i] / mean[1];
            stats.whiteFromFlash = true;
        }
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
        static thread_local std::vector<float> num, den;
        static thread_local Lattice l;
        num.assign((size_t)bw * bh * 3, 0);
        den.assign((size_t)bw * bh * 3, 0);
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
            for (int e = 0; e < 3; e++) rgb[((size_t)y * stride + x) * 3 + e] = o[e] * mix(l.g[e]);
        }
    }
};

Merger::Merger() : p(new Impl) {}
Merger::~Merger() = default;
const MergeStats& Merger::stats() const { return p->stats; }

std::string Merger::prepare(const std::vector<Shot>& shots, const Lens& lens) {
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
        progress = 300 + 150 * ++done / (int)mates.size();
    });
    if (cancelled) return "Stopped";
    m.judge();
    m.light();
    m.prepareColor();
    progress = 465;
    m.refDistanceMm = std::max(3.0, R.distance) * 10;
    m.focalHalf = focalPx / 2;
    m.measureRelief();
    if (cancelled) return "Stopped";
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
            const float c[3] = {q[0] * lit, q[1] * lit, q[2] * lit};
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
