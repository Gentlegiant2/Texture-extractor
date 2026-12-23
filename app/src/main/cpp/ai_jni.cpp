// The Java side of ai.h. Part of the AI normals, see "AI normals" in CLAUDE.md.
#include "ai.h"

#include <android/bitmap.h>
#include <exception>
#include <jni.h>

static AiNormals* ai(jlong h) { return reinterpret_cast<AiNormals*>(h); }

// Zero if the bitmap cannot be read or there is not enough memory.
extern "C" JNIEXPORT jlong JNICALL
Java_com_gentlegiant2_textureextractor_NativeAi_create(JNIEnv* env, jobject, jobject bitmap) {
    AndroidBitmapInfo info{};
    void* data = nullptr;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
        AndroidBitmap_lockPixels(env, bitmap, &data) != 0) return 0;
    AiNormals* a = nullptr;
    try {
        a = new AiNormals(static_cast<const uint8_t*>(data), info.stride, (int)info.width, (int)info.height);
    } catch (const std::exception&) {}
    AndroidBitmap_unlockPixels(env, bitmap);
    return reinterpret_cast<jlong>(a);
}

extern "C" JNIEXPORT void JNICALL
Java_com_gentlegiant2_textureextractor_NativeAi_destroy(JNIEnv*, jobject, jlong h) { delete ai(h); }

extern "C" JNIEXPORT jint JNICALL
Java_com_gentlegiant2_textureextractor_NativeAi_tiles(JNIEnv*, jobject, jlong h) { return ai(h)->tiles(); }

// Both buffers are direct, of 1 and 3 times TILE x TILE floats.
extern "C" JNIEXPORT void JNICALL
Java_com_gentlegiant2_textureextractor_NativeAi_tile(JNIEnv* env, jobject, jlong h, jint i, jobject input) {
    ai(h)->tile(i, static_cast<float*>(env->GetDirectBufferAddress(input)));
}

extern "C" JNIEXPORT void JNICALL
Java_com_gentlegiant2_textureextractor_NativeAi_add(JNIEnv* env, jobject, jlong h, jint i, jobject answer) {
    ai(h)->add(i, static_cast<const float*>(env->GetDirectBufferAddress(answer)));
}

// Returns the height range in map pixels, or a negative number if it did not work.
extern "C" JNIEXPORT jdouble JNICALL
Java_com_gentlegiant2_textureextractor_NativeAi_finish(JNIEnv* env, jobject, jlong h, jobject normals, jobject height, jdouble leastRange,
                                                        jobject measured, jdouble measuredRange, jfloat angles) {
    AndroidBitmapInfo info{};
    void* data = nullptr;
    if (AndroidBitmap_getInfo(env, normals, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) return -1;
    auto* z = static_cast<uint16_t*>(env->GetDirectBufferAddress(height));
    if (!z || env->GetDirectBufferCapacity(height) < (jlong)info.width * info.height * 2) return -1;
    const uint16_t* under = nullptr;    // The engine's height map, if it has a measured shape to offer.
    if (measured) {
        under = static_cast<const uint16_t*>(env->GetDirectBufferAddress(measured));
        if (!under || env->GetDirectBufferCapacity(measured) < (jlong)info.width * info.height * 2) return -1;
    }
    if (AndroidBitmap_lockPixels(env, normals, &data) != 0) return -1;
    double range = -1;
    try {
        range = ai(h)->finish((int)info.width, (int)info.height, static_cast<uint8_t*>(data), info.stride, z, leastRange,
                              under, measuredRange, angles);
    } catch (const std::exception&) {}
    AndroidBitmap_unlockPixels(env, normals);
    return range;
}
