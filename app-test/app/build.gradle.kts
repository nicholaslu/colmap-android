plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "sfm.engine.test"
    compileSdk = 35
    ndkVersion = "27.3.13750724"
    buildToolsVersion = "35.0.0"

    defaultConfig {
        // Separate application id: never replaces or touches the drone app.
        applicationId = "sfm.engine.test"
        minSdk = 26
        targetSdk = 35
        versionCode = 1
        versionName = "0.1"
        ndk { abiFilters += "arm64-v8a" }
    }
    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName("debug")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    packaging {
        // libsfm.so is stripped by build_android.sh already; keep it byte-identical.
        jniLibs.keepDebugSymbols += "**/libsfm.so"
        jniLibs.useLegacyPackaging = false // stored uncompressed, 16 KB aligned in the APK
    }
}
