#include "color.h"
#include "merge.h"
#include "shrink.h"
#include "smooth.h"
#include "tile.h"
#include "turn.h"

#include <android/bitmap.h>
#include <exception>
#include <jni.h>

// Everything about one merge that Kotlin holds on to.
struct Job { Merger merger; SweepFile sweep; std::vector<double> exposures; };
static Job* job(jlong h) { return reinterpret_cast<Job*>(h); }
static Merger* get(jlong h) { return &job(h)->merger; }

extern "C" JNIEXPORT jlong JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_create(JNIEnv*, jobject) { return reinterpret_cast<jlong>(new Job); }

extern "C" JNIEXPORT void JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_destroy(JNIEnv*, jobject, jlong h) { delete job(h); }

extern "C" JNIEXPORT jint JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_progress(JNIEnv*, jobject, jlong h) { return get(h)->progress; }

extern "C" JNIEXPORT void JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_method(JNIEnv*, jobject, jlong h, jboolean newMethod) { get(h)->newMethod = newMethod; }

extern "C" JNIEXPORT void JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_flash(JNIEnv*, jobject, jlong h, jboolean used) { get(h)->flash = used; }

static std::string text(JNIEnv* env, jstring s) {
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string o = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return o;
}

static std::vector<double> numbers(JNIEnv* env, jdoubleArray a) {
    std::vector<double> v(env->GetArrayLength(a));
    env->GetDoubleArrayRegion(a, 0, (jsize)v.size(), v.data());
    return v;
}

// darkNumbers: position and exposure of each flash-off photo. sizes: green width, green height and bytes of a sweep frame.
// sweepNumbers: index, right, up and exposure of each sweep frame. exposures: one for each file given to prepare.
extern "C" JNIEXPORT void JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_extras(JNIEnv* env, jobject, jlong h, jobjectArray darks, jdoubleArray darkNumbers,
                                                           jstring sweep, jintArray sizes, jdoubleArray sweepNumbers, jdoubleArray exposures) {
    SweepFile& s = job(h)->sweep;
    jint z[3] = {};
    env->GetIntArrayRegion(sizes, 0, 3, z);
    const auto d = numbers(env, darkNumbers), f = numbers(env, sweepNumbers);
    if (env->ExceptionCheck()) return;
    s.file = text(env, sweep);
    s.width = z[0]; s.height = z[1]; s.bytes = (size_t)z[2];
    for (jsize i = 0; i < env->GetArrayLength(darks) && 2 * (size_t)i + 1 < d.size(); i++) {
        auto name = (jstring)env->GetObjectArrayElement(darks, i);
        s.darks.push_back({text(env, name), (int)d[2 * i], d[2 * i + 1]});
        env->DeleteLocalRef(name);
    }
    for (size_t i = 0; i + 3 < f.size(); i += 4) s.frames.push_back({(size_t)f[i], f[i + 1], f[i + 2], f[i + 3]});
    job(h)->exposures = numbers(env, exposures);
}

// places holds right, up and distance for each file.
extern "C" JNIEXPORT jstring JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_prepare(JNIEnv* env, jobject, jlong h, jobjectArray files,
                                                            jintArray positions, jdoubleArray places, jdoubleArray optics) {
    std::vector<Shot> shots;
    const jsize n = env->GetArrayLength(files);
    std::vector<jint> pos(n);
    std::vector<jdouble> xyz(3 * (size_t)n);
    env->GetIntArrayRegion(positions, 0, n, pos.data());
    env->GetDoubleArrayRegion(places, 0, 3 * n, xyz.data());
    jdouble o[8] = {};   // Focal length, center x and y, then the five distortion numbers.
    env->GetDoubleArrayRegion(optics, 0, 8, o);
    if (env->ExceptionCheck()) return nullptr;
    Lens lens;
    lens.focal = o[0]; lens.cx = o[1]; lens.cy = o[2];
    for (int i = 0; i < 5; i++) lens.k[i] = o[3 + i];
    for (jsize i = 0; i < n; i++) {
        auto s = (jstring)env->GetObjectArrayElement(files, i);
        const char* c = env->GetStringUTFChars(s, nullptr);
        const auto& e = job(h)->exposures;
        shots.push_back({c, pos[i], xyz[3 * i], xyz[3 * i + 1], xyz[3 * i + 2], (size_t)i < e.size() ? e[i] : 0});
        env->ReleaseStringUTFChars(s, c);
        env->DeleteLocalRef(s);
    }
    std::string error;
    try { error = get(h)->prepare(shots, lens, job(h)->sweep); } catch (const std::exception& e) { error = std::string("Merge failed: ") + e.what(); }
    return env->NewStringUTF(error.c_str());
}

extern "C" JNIEXPORT jdoubleArray JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_stats(JNIEnv* env, jobject, jlong h) {
    const MergeStats& s = get(h)->stats();
    const jdouble v[23] = {(double)s.positions, (double)s.positionsUsed, (double)s.framesUsed, (double)s.width, (double)s.height, s.scale, s.whiteFromFlash ? 1.0 : 0.0,
        (double)s.crop[0], (double)s.crop[1], (double)s.crop[2], (double)s.crop[3], (double)s.mapWidth, (double)s.mapHeight,
        s.heightRange, s.mapsGuessed ? 1.0 : 0.0, s.mmPerMapPixel,
        s.roughness, s.roughnessMeasured, s.lensCorrected ? 1.0 : 0.0, (double)s.sweepUsed, s.steepness, s.roomShare, s.shapeFromAngles};
    jdoubleArray a = env->NewDoubleArray(23);
    if (a) env->SetDoubleArrayRegion(a, 0, 23, v);
    return a;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_render(JNIEnv* env, jobject, jlong h, jboolean merged, jobject bitmap) {
    AndroidBitmapInfo info;
    void* pixels = nullptr;
    const MergeStats& s = get(h)->stats();
    if (AndroidBitmap_getInfo(env, bitmap, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
        (int)info.width != s.width || (int)info.height != s.height) return JNI_FALSE;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != 0) return JNI_FALSE;
    bool ok = true;
    try { get(h)->render(merged, (uint8_t*)pixels, info.stride); } catch (const std::exception&) { ok = false; }
    AndroidBitmap_unlockPixels(env, bitmap);
    return ok;
}

// height and rough are direct buffers with room for two bytes and one byte per map pixel.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_maps(JNIEnv* env, jobject, jlong h, jobject bitmap, jobject height, jobject rough) {
    AndroidBitmapInfo info;
    void* pixels = nullptr;
    const MergeStats& s = get(h)->stats();
    void* out = env->GetDirectBufferAddress(height);
    void* shine = env->GetDirectBufferAddress(rough);
    if (!shine || env->GetDirectBufferCapacity(rough) < (jlong)s.mapWidth * s.mapHeight) return JNI_FALSE;
    if (!out || env->GetDirectBufferCapacity(height) < (jlong)s.mapWidth * s.mapHeight * 2) return JNI_FALSE;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
        (int)info.width != s.mapWidth || (int)info.height != s.mapHeight) return JNI_FALSE;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != 0) return JNI_FALSE;
    bool ok = true;
    try { get(h)->maps((uint8_t*)pixels, info.stride, (uint16_t*)out, (uint8_t*)shine); } catch (const std::exception&) { ok = false; }
    AndroidBitmap_unlockPixels(env, bitmap);
    return ok;
}

// out needs room for sweepSize(w, h) bytes. Returns the blown out share, or -1 if something does not fit.
extern "C" JNIEXPORT jfloat JNICALL
Java_com_gentlegiant2_textureextractor_NativeShrink_sweep(JNIEnv* env, jobject, jobject raw, jint stride, jint w, jint h,
                                                          jintArray filter, jfloatArray black, jfloat white, jbyteArray out) {
    const auto* in = (const uint8_t*)env->GetDirectBufferAddress(raw);
    if (!in || w < 8 || h < 8 || stride < 2 * w || env->GetDirectBufferCapacity(raw) < (jlong)stride * (h - 1) + 2 * w) return -1;
    if ((size_t)env->GetArrayLength(out) < sweepSize(w, h)) return -1;
    jint cfa[4];
    jfloat b[4];
    env->GetIntArrayRegion(filter, 0, 4, cfa);
    env->GetFloatArrayRegion(black, 0, 4, b);
    if (env->ExceptionCheck()) return -1;
    for (int c : cfa) if (c < 0 || c > 2) return -1;
    std::vector<uint8_t> o(sweepSize(w, h));
    const float blown = shrinkSweep(in, stride, w, h, cfa, b, white, o.data());
    env->SetByteArrayRegion(out, 0, (jsize)o.size(), (const jbyte*)o.data());
    return blown;
}

// Width and height of a RAW file, or null if it cannot be read.
extern "C" JNIEXPORT jintArray JNICALL
Java_com_gentlegiant2_textureextractor_NativeShrink_size(JNIEnv* env, jobject, jstring path) {
    const char* c = env->GetStringUTFChars(path, nullptr);
    Dng r;
    std::string error;
    const bool ok = r.open(c, error);
    env->ReleaseStringUTFChars(path, c);
    if (!ok) return nullptr;
    const jint v[2] = {r.w, r.h};
    jintArray a = env->NewIntArray(2);
    if (a) env->SetIntArrayRegion(a, 0, 2, v);
    return a;
}

// bitmap must be half the size of the RAW file.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeShrink_photo(JNIEnv* env, jobject, jstring path, jobject bitmap) {
    const char* c = env->GetStringUTFChars(path, nullptr);
    Dng r;
    std::string error;
    const bool ok = r.open(c, error);
    env->ReleaseStringUTFChars(path, c);
    AndroidBitmapInfo info;
    void* pixels = nullptr;
    if (!ok || AndroidBitmap_getInfo(env, bitmap, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
        (int)info.width != r.w / 2 || (int)info.height != r.h / 2) return JNI_FALSE;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != 0) return JNI_FALSE;
    shrinkPhoto(r, (uint8_t*)pixels, info.stride);
    AndroidBitmap_unlockPixels(env, bitmap);
    return JNI_TRUE;
}

// height is a direct buffer with two bytes per pixel of the bitmap.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeShrink_normals(JNIEnv* env, jobject, jobject height, jfloat slope, jobject bitmap) {
    AndroidBitmapInfo info;
    void* pixels = nullptr;
    const auto* h = (const uint16_t*)env->GetDirectBufferAddress(height);
    if (!h || AndroidBitmap_getInfo(env, bitmap, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
        env->GetDirectBufferCapacity(height) < (jlong)info.width * info.height * 2) return JNI_FALSE;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != 0) return JNI_FALSE;
    normalsFromHeight(h, (int)info.width, (int)info.height, slope, (uint8_t*)pixels, info.stride);
    AndroidBitmap_unlockPixels(env, bitmap);
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeShrink_grain(JNIEnv* env, jobject, jobject color, jobject rough) {
    AndroidBitmapInfo a, b;
    void *in = nullptr, *out = nullptr;
    if (AndroidBitmap_getInfo(env, color, &a) != 0 || AndroidBitmap_getInfo(env, rough, &b) != 0 ||
        a.format != ANDROID_BITMAP_FORMAT_RGBA_8888 || b.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
        a.width != b.width || a.height != b.height) return JNI_FALSE;
    if (AndroidBitmap_lockPixels(env, color, &in) != 0) return JNI_FALSE;
    bool ok = AndroidBitmap_lockPixels(env, rough, &out) == 0;
    if (ok) {
        try { addGrain((const uint8_t*)in, a.stride, (uint8_t*)out, b.stride, (int)a.width, (int)a.height); }
        catch (const std::exception&) { ok = false; }
        AndroidBitmap_unlockPixels(env, rough);
    }
    AndroidBitmap_unlockPixels(env, color);
    return ok;
}

// An RGBA bitmap, locked for as long as this lives. data is null if that failed.
struct Pixels {
    JNIEnv* env;
    jobject bitmap;
    AndroidBitmapInfo info{};
    void* data = nullptr;
    Pixels(JNIEnv* e, jobject b) : env(e), bitmap(b) {
        if (AndroidBitmap_getInfo(env, bitmap, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
            AndroidBitmap_lockPixels(env, bitmap, &data) != 0) data = nullptr;
    }
    ~Pixels() { if (data) AndroidBitmap_unlockPixels(env, bitmap); }
};

// Smoothing, see smooth.h. heights is a direct buffer of 16 bit values, all three maps of one size.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeShrink_smooth(JNIEnv* env, jobject, jobject normals, jobject heights, jobject rough,
                                                           jfloat amount) {
    AndroidBitmapInfo a, b;
    if (AndroidBitmap_getInfo(env, normals, &a) != 0 || AndroidBitmap_getInfo(env, rough, &b) != 0 ||
        a.format != ANDROID_BITMAP_FORMAT_RGBA_8888 || b.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
        a.width != b.width || a.height != b.height) return JNI_FALSE;
    auto* h = (uint16_t*)env->GetDirectBufferAddress(heights);
    if (!h || env->GetDirectBufferCapacity(heights) < (jlong)a.width * a.height * 2) return JNI_FALSE;
    void *n = nullptr, *r = nullptr;
    if (AndroidBitmap_lockPixels(env, normals, &n) != 0) return JNI_FALSE;
    bool ok = AndroidBitmap_lockPixels(env, rough, &r) == 0;
    if (ok) {
        try { smoothMaps((uint8_t*)n, a.stride, (int)a.width, (int)a.height, h, (uint8_t*)r, b.stride, amount); }
        catch (const std::exception&) { ok = false; }
        AndroidBitmap_unlockPixels(env, rough);
    }
    AndroidBitmap_unlockPixels(env, normals);
    return ok;
}

// The turned box of a rotated crop, see turn.h. to is the box, from the picture it is cut from.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeShrink_turn(JNIEnv* env, jobject, jobject from, jobject to, jfloat x, jfloat y,
                                                         jfloat angle, jint kind) {
    const Pixels in(env, from), out(env, to);
    if (!in.data || !out.data || in.info.width < 2 || in.info.height < 2) return JNI_FALSE;
    const int w = (int)out.info.width, h = (int)out.info.height;
    try {
        turnPicture((const uint8_t*)in.data, (int)in.info.width, (int)in.info.height, in.info.stride, (uint8_t*)out.data, w, h,
                    out.info.stride, Turn(x, y, angle, w, h), kind);
    } catch (const std::exception&) { return JNI_FALSE; }
    return JNI_TRUE;
}

// from and to are direct buffers of 16 bit heights.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeShrink_turnHeights(JNIEnv* env, jobject, jobject from, jint w, jint h, jobject to,
                                                                jint ow, jint oh, jfloat x, jfloat y, jfloat angle) {
    const auto* in = (const uint16_t*)env->GetDirectBufferAddress(from);
    auto* out = (uint16_t*)env->GetDirectBufferAddress(to);
    if (!in || !out || w < 2 || h < 2 || env->GetDirectBufferCapacity(from) < (jlong)w * h * 2 ||
        env->GetDirectBufferCapacity(to) < (jlong)ow * oh * 2) return JNI_FALSE;
    try { turnHeights(in, w, h, out, ow, oh, Turn(x, y, angle, ow, oh)); }
    catch (const std::exception&) { return JNI_FALSE; }
    return JNI_TRUE;
}

// The seamless tile, see tile.h.
static TilePlan* tile(jlong h) { return reinterpret_cast<TilePlan*>(h); }

// The color settings picked by hand, see color.h.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeShrink_adjust(JNIEnv* env, jobject, jobject bitmap, jfloatArray matrix, jfloat sharpen,
                                                           jint radius, jboolean wrap) {
    const Pixels p(env, bitmap);
    if (!p.data || env->GetArrayLength(matrix) < 12) return JNI_FALSE;
    float m[12];
    env->GetFloatArrayRegion(matrix, 0, 12, m);
    try {
        adjustColors((uint8_t*)p.data, (int)p.info.width, (int)p.info.height, p.info.stride, m, sharpen, radius, wrap);
    } catch (const std::exception&) { return JNI_FALSE; }
    return JNI_TRUE;
}

// small is a copy of the color picture, around 500 pixels on its long side. Returns 0 if no tile can be made.
extern "C" JNIEXPORT jlong JNICALL
Java_com_gentlegiant2_textureextractor_NativeTiler_plan(JNIEnv* env, jobject, jobject small, jobject normals, jfloat grow) {
    const Pixels p(env, small), n(env, normals);
    if (!p.data || !n.data || n.info.width != p.info.width || n.info.height != p.info.height) return 0;
    try {
        auto plan = new TilePlan(planTile((const uint8_t*)p.data, (int)p.info.width, (int)p.info.height, p.info.stride, grow,
            (const uint8_t*)n.data, n.info.stride));
        if (plan->ok()) return reinterpret_cast<jlong>(plan);
        delete plan;
    } catch (const std::exception&) { }
    return 0;
}

extern "C" JNIEXPORT void JNICALL
Java_com_gentlegiant2_textureextractor_NativeTiler_free(JNIEnv*, jobject, jlong h) { delete tile(h); }

// The tile's width and height when cut from a picture of this size.
extern "C" JNIEXPORT jintArray JNICALL
Java_com_gentlegiant2_textureextractor_NativeTiler_size(JNIEnv* env, jobject, jlong h, jint w, jint hgt) {
    int v[2];
    tileSize(*tile(h), w, hgt, v[0], v[1]);
    jintArray a = env->NewIntArray(2);
    if (a) env->SetIntArrayRegion(a, 0, 2, v);
    return a;
}

// kind: 0 color, 1 normals, 2 gray. to must have the size that size() gives for from.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeTiler_draw(JNIEnv* env, jobject, jlong h, jint kind, jobject from, jobject to) {
    const Pixels in(env, from), out(env, to);
    if (!in.data || !out.data) return JNI_FALSE;
    const int w = (int)in.info.width, hgt = (int)in.info.height;
    int ow, oh;
    tileSize(*tile(h), w, hgt, ow, oh);
    if ((int)out.info.width != ow || (int)out.info.height != oh) return JNI_FALSE;
    const auto* s = (const uint8_t*)in.data;
    auto* d = (uint8_t*)out.data;
    try {
        if (kind == 0) tileColor(*tile(h), s, w, hgt, in.info.stride, d, out.info.stride);
        else if (kind == 1) tileNormals(*tile(h), s, w, hgt, in.info.stride, d, out.info.stride);
        else tileGray(*tile(h), s, w, hgt, in.info.stride, d, out.info.stride);
    } catch (const std::exception&) { return JNI_FALSE; }
    return JNI_TRUE;
}

// from and to are direct buffers of 16 bit heights.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeTiler_heights(JNIEnv* env, jobject, jlong h, jobject from, jint w, jint hgt, jobject to) {
    const auto* in = (const uint16_t*)env->GetDirectBufferAddress(from);
    auto* out = (uint16_t*)env->GetDirectBufferAddress(to);
    int ow, oh;
    tileSize(*tile(h), w, hgt, ow, oh);
    if (!in || !out || env->GetDirectBufferCapacity(from) < (jlong)w * hgt * 2 || env->GetDirectBufferCapacity(to) < (jlong)ow * oh * 2)
        return JNI_FALSE;
    try { tileHeight(*tile(h), in, w, hgt, out); } catch (const std::exception&) { return JNI_FALSE; }
    return JNI_TRUE;
}
