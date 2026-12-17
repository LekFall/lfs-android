plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.lfsandroid"
    compileSdk = 34
    ndkVersion = "26.3.11579264"

    defaultConfig {
        val appVersionCode = 12
        val appVersionName = "1.0.0-alpha"
        val enableAutoInstaller = (project.findProperty("lfs.enableAutoInstaller") as? String)?.toBoolean() ?: true

        applicationId = "com.lfsandroid"
        minSdk = 26
        targetSdk = 34
        versionCode = appVersionCode
        versionName = appVersionName

        buildConfigField("String", "APP_VERSION", "\"$appVersionName\"")
        buildConfigField("boolean", "ENABLE_AUTO_INSTALLER", enableAutoInstaller.toString())

        ndk {
            abiFilters += listOf("arm64-v8a")
        }

        externalNativeBuild {
            cmake {
                cppFlags += listOf("-std=c++20", "-O3", "-ffast-math", "-fexceptions")
                arguments += listOf(
                    "-DANDROID_STL=c++_shared",
                    "-DLFS_ANDROID_VERSION=$appVersionName",
                    "-DLFS_ANDROID_VERSION_CODE=$appVersionCode",
                    "-DUNICORN_ARM64_DIR=${rootProject.projectDir.parentFile.absolutePath}/work/build/unicorn-arm64",
                    "-DUNICORN_INCLUDE_DIR=${rootProject.projectDir.parentFile.absolutePath}/work/third_party/unicorn/include"
                )
            }
        }
    }

    val keystorePath = System.getenv("LFS_KEYSTORE_PATH")
        ?: "${System.getProperty("user.home")}/.android/debug.keystore"
    val keystoreFile = file(keystorePath)

    signingConfigs {
        if (keystoreFile.isFile) {
            create("lfsRelease") {
                storeFile = keystoreFile
                storePassword = System.getenv("LFS_KEYSTORE_PASS") ?: "android"
                keyAlias = System.getenv("LFS_KEY_ALIAS") ?: "androiddebugkey"
                keyPassword = System.getenv("LFS_KEY_PASS") ?: "android"
            }
        }
    }

    buildTypes {
        release {
            isDebuggable = false
            isMinifyEnabled = false
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            if (keystoreFile.isFile) {
                signingConfig = signingConfigs.getByName("lfsRelease")
            }
        }
        debug {
            isDebuggable = true
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }

    buildFeatures {
        buildConfig = true
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
}

dependencies {
    implementation("androidx.core:core-ktx:1.12.0")
    implementation("androidx.appcompat:appcompat:1.6.1")
    implementation("androidx.documentfile:documentfile:1.0.1")
}
