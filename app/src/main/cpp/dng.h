// Reads the uncompressed Bayer DNG files that Android's DngCreator writes.
#pragma once
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

struct Dng {
    int w = 0, h = 0;
    int cfa[4] = {0, 1, 1, 2};               // 0 red, 1 green, 2 blue, for (y&1)*2+(x&1)
    float black[4] = {0, 0, 0, 0}, white = 1023;
    double neutral[3] = {1, 1, 1};
    double forward[9] = {0};
    bool hasForward = false;
    double matrix[9] = {0};                  // XYZ to camera
    double calibration[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    bool hasMatrix = false;

    Dng() = default;
    Dng(const Dng&) = delete;
    Dng& operator=(const Dng&) = delete;
    ~Dng() { if (base) munmap((void*)base, size); }

    // Level above black, before any scaling.
    inline float at(int x, int y) const { return raw(x, y) - black[(y & 1) * 2 + (x & 1)]; }
    inline float raw(int x, int y) const {
        uint16_t v;
        memcpy(&v, rows[y] + 2 * (size_t)x, 2);
        return big ? (uint16_t)(v << 8 | v >> 8) : v;
    }

    bool open(const std::string& path, std::string& error) {
        int fd = ::open(path.c_str(), O_RDONLY);
        if (fd < 0) { error = "Could not open " + path; return false; }
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_size > 16) {
            size = (size_t)st.st_size;
            void* m = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (m != MAP_FAILED) base = (const uint8_t*)m;
        }
        ::close(fd);
        if (!base) { error = "Could not read " + path; return false; }
        if (!parse()) { error = "Unexpected RAW format in " + path; return false; }
        return true;
    }

private:
    const uint8_t* base = nullptr;
    size_t size = 0;
    bool big = false;
    std::vector<const uint8_t*> rows;

    struct Tag { int type = 0; uint32_t count = 0; size_t offset = 0; };

    bool in(size_t o, size_t n) const { return o <= size && n <= size - o; }
    uint32_t u(size_t o, int n) const {
        if (!in(o, n)) return 0;
        uint32_t v = 0;
        for (int i = 0; i < n; i++) v |= (uint32_t)base[o + i] << 8 * (big ? n - 1 - i : i);
        return v;
    }
    static int typeSize(int t) {
        static const int s[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};
        return t > 0 && t < 13 ? s[t] : 0;
    }
    double num(const Tag& t, uint32_t i) const {
        if (i >= t.count) return 0;
        size_t o = t.offset + (size_t)i * typeSize(t.type);
        switch (t.type) {
            case 1: case 3: case 4: return u(o, typeSize(t.type));
            case 5: { double d = u(o + 4, 4); return d ? u(o, 4) / d : 0; }
            case 10: { double d = (int32_t)u(o + 4, 4); return d ? (int32_t)u(o, 4) / d : 0; }
            default: return 0;
        }
    }

    bool parse() {
        if (base[0] == 'M' && base[1] == 'M') big = true;
        else if (base[0] != 'I' || base[1] != 'I') return false;
        size_t ifd = u(4, 4);
        if (!in(ifd, 2)) return false;
        int n = u(ifd, 2);
        Tag offsets, perStrip, blackTag, f1, f2, m1, m2, c1, c2, cfaTag;
        int bits = 16, compression = 1;
        for (int i = 0; i < n; i++) {
            size_t e = ifd + 2 + 12 * (size_t)i;
            if (!in(e, 12)) return false;
            Tag t;
            t.type = u(e + 2, 2);
            t.count = u(e + 4, 4);
            size_t bytes = (size_t)t.count * typeSize(t.type);
            t.offset = bytes <= 4 ? e + 8 : u(e + 8, 4);
            if (!in(t.offset, bytes)) continue;
            switch (u(e, 2)) {
                case 256: w = (int)num(t, 0); break;
                case 257: h = (int)num(t, 0); break;
                case 258: bits = (int)num(t, 0); break;
                case 259: compression = (int)num(t, 0); break;
                case 273: offsets = t; break;
                case 278: perStrip = t; break;
                case 33422: cfaTag = t; break;
                case 50714: blackTag = t; break;
                case 50717: white = (float)num(t, 0); break;
                case 50728: for (int k = 0; k < 3; k++) neutral[k] = num(t, k); break;
                case 50721: m1 = t; break;
                case 50722: m2 = t; break;
                case 50723: c1 = t; break;
                case 50724: c2 = t; break;
                case 50964: f1 = t; break;
                case 50965: f2 = t; break;
            }
        }
        if (bits != 16 || compression != 1 || w < 64 || h < 64 || w > 30000 || h > 30000 || !offsets.count) return false;
        if (cfaTag.count == 4) for (int i = 0; i < 4; i++) {
            cfa[i] = (int)num(cfaTag, i);
            if (cfa[i] < 0 || cfa[i] > 2) return false;
        }
        for (int i = 0; i < 4 && blackTag.count; i++) black[i] = (float)num(blackTag, blackTag.count >= 4 ? i : 0);
        for (double& v : neutral) if (!(v > 0.01)) v = 1;
        // The phone's torch sits between the two calibration lights, so use the average.
        auto average = [&](const Tag& a, const Tag& b, double* o) {
            if (a.count != 9 && b.count != 9) return false;
            for (int i = 0; i < 9; i++)
                o[i] = a.count != 9 ? num(b, i) : b.count != 9 ? num(a, i) : (num(a, i) + num(b, i)) / 2;
            return true;
        };
        hasForward = average(f1, f2, forward);
        hasMatrix = average(m1, m2, matrix);
        average(c1, c2, calibration);
        int rps = perStrip.count ? (int)num(perStrip, 0) : h;
        if (rps <= 0) return false;
        rows.resize(h);
        for (int y = 0; y < h; y++) {
            uint32_t s = y / rps;
            if (s >= offsets.count) return false;
            size_t o = (size_t)num(offsets, s) + (size_t)(y % rps) * w * 2;
            if (!in(o, (size_t)w * 2)) return false;
            rows[y] = base + o;
        }
        return white > black[0] + 1;
    }
};
