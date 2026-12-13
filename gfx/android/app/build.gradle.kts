plugins {
    id("com.android.application")
}

android {
    namespace = "com.idroid.gfx"
    compileSdk = 34
    defaultConfig {
        applicationId = "com.idroid.gfx"
        minSdk = 26
        targetSdk = 34
        versionCode = 2
        versionName = "0.7.1"
        ndk {
            /* the audit targets the same architecture family as the
             * iDroid Legacy compatibility kernel: ARM64 */
            abiFilters += listOf("arm64-v8a", "x86_64", "x86")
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
    packaging { resources.excludes += "/META-INF/*" }
}

dependencies {
    implementation("androidx.core:core-ktx:1.13.1")
}
