#include "merge.h"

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
                                                            jintArray positions, jdoubleArray places, jdouble focal) {
    std::vector<Shot> shots;
    const jsize n = env->GetArrayLength(files);
    std::vector<jint> pos(n);
    std::vector<jdouble> xyz(3 * (size_t)n);
    env->GetIntArrayRegion(positions, 0, n, pos.data());
    env->GetDoubleArrayRegion(places, 0, 3 * n, xyz.data());
    if (env->ExceptionCheck()) return nullptr;
    for (jsize i = 0; i < n; i++) {
        auto s = (jstring)env->GetObjectArrayElement(files, i);
        const char* c = env->GetStringUTFChars(s, nullptr);
        shots.push_back({c, pos[i], xyz[3 * i], xyz[3 * i + 1], xyz[3 * i + 2]});
        env->ReleaseStringUTFChars(s, c);
        env->DeleteLocalRef(s);
    }
    std::string error;
    try { error = get(h)->prepare(shots, focal); } catch (const std::exception& e) { error = std::string("Merge failed: ") + e.what(); }
    return env->NewStringUTF(error.c_str());
}

extern "C" JNIEXPORT jdoubleArray JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_stats(JNIEnv* env, jobject, jlong h) {
    const MergeStats& s = get(h)->stats();
    const jdouble v[16] = {(double)s.positions, (double)s.positionsUsed, (double)s.framesUsed, (double)s.width, (double)s.height, s.scale, s.whiteFromFlash ? 1.0 : 0.0,
        (double)s.crop[0], (double)s.crop[1], (double)s.crop[2], (double)s.crop[3], (double)s.mapWidth, (double)s.mapHeight,
        s.heightRange, s.mapsGuessed ? 1.0 : 0.0, s.mmPerMapPixel};
    jdoubleArray a = env->NewDoubleArray(16);
    if (a) env->SetDoubleArrayRegion(a, 0, 16, v);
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

// height is a direct buffer with room for two bytes per map pixel.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_gentlegiant2_textureextractor_NativeMerger_maps(JNIEnv* env, jobject, jlong h, jobject bitmap, jobject height) {
    AndroidBitmapInfo info;
    void* pixels = nullptr;
    const MergeStats& s = get(h)->stats();
    void* out = env->GetDirectBufferAddress(height);
    if (!out || env->GetDirectBufferCapacity(height) < (jlong)s.mapWidth * s.mapHeight * 2) return JNI_FALSE;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
        (int)info.width != s.mapWidth || (int)info.height != s.mapHeight) return JNI_FALSE;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != 0) return JNI_FALSE;
    bool ok = true;
    try { get(h)->maps((uint8_t*)pixels, info.stride, (uint16_t*)out); } catch (const std::exception&) { ok = false; }
    AndroidBitmap_unlockPixels(env, bitmap);
    return ok;
}
