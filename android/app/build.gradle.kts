plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.paddisplay.client"
    compileSdk = 34

    defaultConfig {
        applicationId = "com.paddisplay.client"
        minSdk = 31
        targetSdk = 34
        versionCode = 5
        versionName = "0.5.0-ultra"
    }

    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }
}

dependencies {
    // Zero AndroidX/Material bloat in Phase 1 MVP; Kotlin stdlib is auto-included.
}
