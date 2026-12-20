// The library as an AAR: libcolmap_android.so, its Kotlin class, the R8 rules the
// JNI code needs and the third-party licence texts. ../../build_android.sh puts the
// .so and the notices into place, so build through that script.
plugins {
    id("com.android.library")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "sfm.engine"
    compileSdk = 35
    ndkVersion = "27.3.13750724"
    buildToolsVersion = "35.0.0"

    defaultConfig {
        minSdk = 26
        consumerProguardFiles("consumer-rules.pro")
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    packaging {
        // Stripped by build_android.sh already; keep it byte-identical.
        jniLibs.keepDebugSymbols += "**/libcolmap_android.so"
    }
}
