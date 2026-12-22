#include "merge.h"
#include "shrink.h"

#include <android/bitmap.h>
#include <exception>
#include <jni.h>

static Merger* get(jlong h) { return reinterpret_cast<Merger*>(h); }

extern "C" JNIEXPORT jlong JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_create(JNIEnv*, jobject) { return reinterpret_cast<jlong>(new Merger); }

extern "C" JNIEXPORT void JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_destroy(JNIEnv*, jobject, jlong h) { delete get(h); }

extern "C" JNIEXPORT jint JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_progress(JNIEnv*, jobject, jlong h) { return get(h)->progress; }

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
        shots.push_back({c, pos[i], xyz[3 * i], xyz[3 * i + 1], xyz[3 * i + 2]});
        env->ReleaseStringUTFChars(s, c);
        env->DeleteLocalRef(s);
    }
    std::string error;
    try { error = get(h)->prepare(shots, lens); } catch (const std::exception& e) { error = std::string("Merge failed: ") + e.what(); }
    return env->NewStringUTF(error.c_str());
}

extern "C" JNIEXPORT jdoubleArray JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_stats(JNIEnv* env, jobject, jlong h) {
    const MergeStats& s = get(h)->stats();
    const jdouble v[19] = {(double)s.positions, (double)s.positionsUsed, (double)s.framesUsed, (double)s.width, (double)s.height, s.scale, s.whiteFromFlash ? 1.0 : 0.0,
        (double)s.crop[0], (double)s.crop[1], (double)s.crop[2], (double)s.crop[3], (double)s.mapWidth, (double)s.mapHeight,
        s.heightRange, s.mapsGuessed ? 1.0 : 0.0, s.mmPerMapPixel,
        s.roughness, s.roughnessMeasured, s.lensCorrected ? 1.0 : 0.0};
    jdoubleArray a = env->NewDoubleArray(19);
    if (a) env->SetDoubleArrayRegion(a, 0, 19, v);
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
