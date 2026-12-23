// Turns an equirectangular HDR picture into the compact form the 3D viewer loads (app/src/main/assets/env/*.env).
//
//   g++ -O3 -ffast-math -std=c++17 tools/make_env.cpp -o make_env
//   make_env in.raw out.env sun_threshold brightness
//
// in.raw: int32 width, int32 height, then width*height*3 floats, linear RGB, top row first.
// (With the OpenEXR and numpy packages: a = OpenEXR.File(path).channels()['RGB'].pixels.)
//
// The part brighter than sun_threshold times the average becomes a directional light, so relief casts clear shading,
// and the rest is blurred ahead of time: each smaller level is what a rougher surface reflects.
// The pictures used come from Poly Haven (CC0), through the npm package @pmndrs/assets 1.7.0:
//   studio 20, park 20, sunset 4 (brightness 0.72), warehouse 8; brightness 0.85 unless noted.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

struct V { float x, y, z; };
static V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static V operator*(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static float lum(V c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }
static const float PI = 3.14159265f;

struct Pic {
    int w, h;
    std::vector<V> c;
    // Azimuth grows to the right, 0 straight ahead (towards -z), and the top row looks up.
    V dir(int x, int y) const {
        float t = (y + 0.5f) / h * PI, p = ((x + 0.5f) / w - 0.5f) * 2 * PI;
        return {std::sin(t) * std::sin(p), std::cos(t), -std::sin(t) * std::cos(p)};
    }
    float angle(int y) const { return std::sin((y + 0.5f) / h * PI) * (PI / h) * (2 * PI / w); }
};

static Pic shrink(const Pic& a, int w, int h) {
    Pic b{w, h, std::vector<V>((size_t)w * h, V{0, 0, 0})};
    int fx = a.w / w, fy = a.h / h;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        V sum{0, 0, 0}; float all = 0;
        for (int j = 0; j < fy; j++) for (int i = 0; i < fx; i++) {
            float s = a.angle(y * fy + j);
            sum = sum + a.c[(size_t)(y * fy + j) * a.w + x * fx + i] * s;
            all += s;
        }
        b.c[(size_t)y * w + x] = sum * (1 / all);
    }
    return b;
}

/** What a surface of this roughness, facing each direction, reflects. */
static Pic blur(const Pic& in, int w, int h, float rough) {
    std::vector<V> dirs;
    std::vector<float> angles;
    for (int y = 0; y < in.h; y++) for (int x = 0; x < in.w; x++) { dirs.push_back(in.dir(x, y)); angles.push_back(in.angle(y)); }
    Pic out{w, h, std::vector<V>((size_t)w * h)};
    float a2 = rough * rough * rough * rough;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        V n = out.dir(x, y);
        float r = 0, g = 0, b = 0, all = 0;
        for (size_t i = 0; i < dirs.size(); i++) {
            float nl = std::max(dot(n, dirs[i]), 0.0f);
            float d = 0.5f * (1 + nl) * (a2 - 1) + 1;
            float s = nl * angles[i] * a2 / (d * d);
            r += in.c[i].x * s; g += in.c[i].y * s; b += in.c[i].z * s; all += s;
        }
        out.c[(size_t)y * w + x] = {r / all, g / all, b / all};
    }
    return out;
}

/** GL_RGB9_E5: three 9 bit values with one shared 5 bit power of two. */
static uint32_t pack(V c) {
    auto fit = [](float v) { return std::min(std::max(v, 0.0f), 65408.0f); };
    float r = fit(c.x), g = fit(c.y), b = fit(c.z), top = std::max(r, std::max(g, b));
    int e = top > 0 ? std::max(-16, (int)std::floor(std::log2(top))) + 16 : 0;
    float step = std::ldexp(1.0f, e - 24);
    if ((int)(top / step + 0.5f) == 512) { step *= 2; e++; }
    return (uint32_t)(r / step + 0.5f) | (uint32_t)(g / step + 0.5f) << 9 | (uint32_t)(b / step + 0.5f) << 18 | (uint32_t)e << 27;
}

int main(int argc, char** argv) {
    if (argc != 5) { std::fprintf(stderr, "make_env in.raw out.env sun_threshold brightness\n"); return 1; }
    FILE* f = std::fopen(argv[1], "rb");
    int32_t size[2];
    if (!f || std::fread(size, 4, 2, f) != 2 || size[0] != 512 || size[1] != 256) { std::fprintf(stderr, "need a 512x256 picture\n"); return 1; }
    Pic pic{size[0], size[1], std::vector<V>((size_t)size[0] * size[1])};
    if (std::fread(pic.c.data(), sizeof(V), pic.c.size(), f) != pic.c.size()) return 1;
    std::fclose(f);
    float threshold = std::atof(argv[3]), brightness = std::atof(argv[4]);

    // The pack's lossy compression rings around very bright spots: negative values, and around the park's sun pixels
    // with only blue left. Such pixels take the color of the good ones around them. A sun keeps its brightness.
    auto broken = [](V c) {
        float low = std::min(c.x, std::min(c.y, c.z)), top = std::max(std::fabs(c.x), std::max(std::fabs(c.y), std::fabs(c.z)));
        float none = 0.001f * top;
        return low < -0.05f || (top > 1 && (c.x <= none) + (c.y <= none) + (c.z <= none) >= 2);
    };
    auto positive = [](V c) { return V{std::max(c.x, 0.0f), std::max(c.y, 0.0f), std::max(c.z, 0.0f)}; };
    const std::vector<V> as_read = pic.c;
    int repaired = 0;
    for (int y = 0; y < pic.h; y++) for (int x = 0; x < pic.w; x++) {
        V& c = pic.c[(size_t)y * pic.w + x];
        if (!broken(c)) { c = positive(c); continue; }
        V glow{0, 0, 0};
        int good = 0;
        for (int j = -5; j <= 5; j++) for (int i = -5; i <= 5; i++) {
            V q = as_read[(size_t)std::min(std::max(y + j, 0), pic.h - 1) * pic.w + (x + i + pic.w) % pic.w];
            if (!broken(q)) { glow = glow + positive(q); good++; }
        }
        float top = std::max(c.x, std::max(c.y, c.z));
        c = good ? glow * (1.0f / good) : V{0, 0, 0};
        if (top > 1000 && lum(c) > 0) c = c * (0.0722f * top / lum(c));
        repaired++;
    }
    std::printf("repaired %d, ", repaired);

    float total = 0;
    for (int y = 0; y < pic.h; y++) for (int x = 0; x < pic.w; x++) total += lum(pic.c[(size_t)y * pic.w + x]) * pic.angle(y);
    float most = threshold * total / (4 * PI);
    V sun{0, 0, 0}, way{0, 0, 0};
    for (int y = 0; y < pic.h; y++) for (int x = 0; x < pic.w; x++) {
        V& c = pic.c[(size_t)y * pic.w + x];
        float l = lum(c);
        if (l <= most) continue;
        V over = c * ((l - most) / l);
        sun = sun + over * pic.angle(y);
        way = way + pic.dir(x, y) * (lum(over) * pic.angle(y));
        c = c * (most / l);
    }
    way = way * (1 / std::sqrt(dot(way, way)));
    // A light right at the horizon would only graze the shapes.
    float high = std::max(std::asin(way.y), 15 * PI / 180), az = std::atan2(way.x, -way.z);
    way = {std::cos(high) * std::sin(az), std::sin(high), -std::cos(high) * std::cos(az)};

    // Matte light from all around, as nine spherical harmonics written out as a polynomial and already divided by pi.
    V sh[9] = {};
    for (int y = 0; y < pic.h; y++) for (int x = 0; x < pic.w; x++) {
        V d = pic.dir(x, y), c = pic.c[(size_t)y * pic.w + x] * pic.angle(y);
        float basis[9] = {1, d.y, d.z, d.x, d.x * d.y, d.y * d.z, 3 * d.z * d.z - 1, d.x * d.z, d.x * d.x - d.y * d.y};
        for (int k = 0; k < 9; k++) sh[k] = sh[k] + c * basis[k];
    }
    const float K[9] = {0.282095f, 0.488603f, 0.488603f, 0.488603f, 1.092548f, 1.092548f, 0.315392f, 1.092548f, 0.546274f};
    const float A[9] = {1, 2.0f / 3, 2.0f / 3, 2.0f / 3, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f};
    for (int k = 0; k < 9; k++) sh[k] = sh[k] * (K[k] * K[k] * A[k]);

    // Turn the picture so the light comes from the upper left, in front of the shape.
    float yaw = -140 * PI / 180 - az;
    V front = {std::sin(yaw), 0, std::cos(yaw)};          // Towards the camera, in the picture's directions.
    auto matte = [&](V d) {
        float basis[9] = {1, d.y, d.z, d.x, d.x * d.y, d.y * d.z, 3 * d.z * d.z - 1, d.x * d.z, d.x * d.x - d.y * d.y};
        V s{0, 0, 0};
        for (int k = 0; k < 9; k++) s = s + sh[k] * basis[k];
        return s;
    };
    // In a dark surrounding with one strong lamp, some fill keeps the shaded side from turning black.
    float fill = 0.2f * lum(sun) / PI - lum(sh[0]);
    if (fill > 0) sh[0] = sh[0] + V{fill, fill, fill};
    float around = lum(matte(front));
    // Weak or hazy lights are helped along, or relief would be hard to see.
    float key = lum(sun) / PI, least = 1.2f * around;
    if (key < least) { sun = sun * (least / std::max(key, 1e-6f)); key = least; }
    float scale = brightness / (around + key * std::max(dot(front, way), 0.0f));
    for (V& c : pic.c) c = c * scale;
    for (V& c : sh) c = c * scale;
    sun = sun * scale;

    std::vector<Pic> levels{pic};
    const int LEVELS = 7;
    for (int i = 1; i < LEVELS; i++) {
        int w = pic.w >> i, h = pic.h >> i;
        levels.push_back(blur(shrink(pic, std::max(w, 64), std::max(h, 32)), w, h, i / (float)(LEVELS - 1)));
    }

    FILE* out = std::fopen(argv[2], "wb");
    int32_t head[4] = {0x31564e45, pic.w, pic.h, LEVELS};   // "ENV1"
    std::fwrite(head, 4, 4, out);
    std::fwrite(sh, sizeof(V), 9, out);
    std::fwrite(&way, sizeof(V), 1, out);
    std::fwrite(&sun, sizeof(V), 1, out);
    std::fwrite(&yaw, 4, 1, out);
    for (const Pic& l : levels) for (V c : l.c) { uint32_t v = pack(c); std::fwrite(&v, 4, 1, out); }
    std::fclose(out);
    std::printf("sun (%.2f %.2f %.2f) strength %.2f, around %.2f, yaw %.0f\n", way.x, way.y, way.z, lum(sun) / PI, lum(matte(front)), yaw * 180 / PI);
    return 0;
}
