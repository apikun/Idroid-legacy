plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.idroid.gfx"
    compileSdk = 34
    defaultConfig {
        applicationId = "com.idroid.gfx"
        minSdk = 26
        targetSdk = 34
        versionCode = 1
        versionName = "1.0"
        ndk {
            /* the audit targets the same architecture family as the
             * iDroid Legacy compatibility kernel: ARM64 */
            abiFilters += listOf("arm64-v8a")
        }
        externalNativeBuild {
            cmake {
                arguments += listOf("-DANDROID_STL=none")
            }
        }
    }
    externalNativeBuild {
        cmake {
            /* gfx/android/CMakeLists.txt — resolved relative to the app
             * module dir (gfx/android/app), so one level up, not two. */
            path = file("../CMakeLists.txt")
            version = "3.22.1"
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    packaging { resources.excludes += "/META-INF/*" }
}

dependencies {
    implementation("androidx.core:core-ktx:1.13.1")
}
