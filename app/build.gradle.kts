plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

val buildNumber = System.getenv("BUILD_NUMBER")?.toInt() ?: 1

android {
    namespace = "com.gentlegiant2.textureextractor"
    compileSdk = 36

    defaultConfig {
        applicationId = "com.gentlegiant2.textureextractor"
        minSdk = 31
        targetSdk = 36
        versionCode = buildNumber
        versionName = "0.$buildNumber"
        ndk { abiFilters += "arm64-v8a" }
    }

    externalNativeBuild {
        cmake { path = file("src/main/cpp/CMakeLists.txt") }
    }

    signingConfigs {
        create("release") {
            storeFile = System.getenv("KEYSTORE_FILE")?.let { file(it) }
            storePassword = System.getenv("KEYSTORE_PASSWORD")
            keyAlias = "app"
            keyPassword = System.getenv("KEYSTORE_PASSWORD")
        }
    }

    buildTypes {
        release { signingConfig = signingConfigs.getByName("release") }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

kotlin { jvmToolchain(17) }

dependencies {
    // AI normals (MIT license). Runs the network; see "AI normals" in CLAUDE.md before removing.
    implementation("com.microsoft.onnxruntime:onnxruntime-android:1.28.0")
}
