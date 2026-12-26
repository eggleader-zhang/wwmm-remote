import org.gradle.api.GradleException
import java.nio.file.Files
import java.util.Base64
import java.util.Properties

// 应用模块：解析桌面端 CMake 版本号、接入 Go 辅助进程并编译 NDK JNI 原生核心。
plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
    id("org.jetbrains.kotlin.plugin.serialization")
}

// 三端统一版本号：以仓库根 CMakeLists.txt 的 project(WWMMRemote VERSION X.Y.Z) 为单一事实源。
val desktopCmakeFile = rootProject.file("../CMakeLists.txt")
val versionPattern = Regex("""project\s*\(\s*WWMMRemote\s+VERSION\s+(\d+)\.(\d+)\.(\d+)""")
val versionMatch = versionPattern.find(desktopCmakeFile.readText())
    ?: throw GradleException("无法从 ${desktopCmakeFile.path} 解析 project(WWMMRemote VERSION X.Y.Z)")
val versionMajor = versionMatch.groupValues[1].toInt()
val versionMinor = versionMatch.groupValues[2].toInt()
val versionPatch = versionMatch.groupValues[3].toInt()
val appVersionName = "$versionMajor.$versionMinor.$versionPatch"
val appVersionCode = versionMajor * 10000 + versionMinor * 100 + versionPatch

// 读取可选云端构建配置：Gradle -P 属性优先，未设置时回退同名环境变量（与 cmake/Internet.cmake 一致）。
fun resolveBuildOption(name: String): String? {
    val property = providers.gradleProperty(name).orNull?.trim()?.takeIf { it.isNotEmpty() }
    if (property != null) return property
    return providers.environmentVariable(name).orNull?.trim()?.takeIf { it.isNotEmpty() }
}

val cloudEndpoint = resolveBuildOption("WWMM_CLOUD_ENDPOINT").orEmpty()
val cloudCaFile = resolveBuildOption("WWMM_CLOUD_CA_FILE").orEmpty()
val cloudCaB64Input = resolveBuildOption("WWMM_CLOUD_CA_B64").orEmpty()
val cloudCaB64: String = when {
    cloudCaB64Input.isNotEmpty() -> cloudCaB64Input.replace(Regex("[ \\t\\r\\n]+"), "")
    cloudCaFile.isNotEmpty() -> {
        val file = file(cloudCaFile)
        // 与 CMake 一致：文件不存在或无内容时视为未配置，文件内容编码为无换行 Base64。
        if (file.isFile) Base64.getEncoder().encodeToString(file.readBytes()) else ""
    }
    else -> ""
}

// 定位本机 Android SDK：优先 local.properties 中的 sdk.dir，其次 ANDROID_HOME / ANDROID_SDK_ROOT。
fun resolveAndroidSdkDir(): File? {
    val localPropertiesFile = rootProject.file("local.properties")
    if (localPropertiesFile.isFile) {
        val properties = Properties()
        localPropertiesFile.inputStream().use { properties.load(it) }
        val sdkDirValue = properties.getProperty("sdk.dir")?.trim().orEmpty()
        if (sdkDirValue.isNotEmpty()) {
            val sdkDir = File(sdkDirValue)
            val resolved = if (sdkDir.isAbsolute) sdkDir else rootProject.file(sdkDirValue)
            if (resolved.isDirectory) return resolved
        }
    }
    for (envName in listOf("ANDROID_HOME", "ANDROID_SDK_ROOT")) {
        val value = System.getenv(envName)?.trim().orEmpty()
        if (value.isNotEmpty()) {
            val sdkDir = File(value)
            if (sdkDir.isDirectory) return sdkDir
        }
    }
    return null
}

// 解析形如 36.0.0 的稳定版 Build Tools 版本号，用于按语义版本挑选最高版本。
fun parseBuildToolsVersion(version: String): List<Int>? {
    val match = Regex("""^(\d+)\.(\d+)\.(\d+)$""").matchEntire(version) ?: return null
    return match.groupValues.drop(1).map { it.toInt() }
}

// 动态适配 buildToolsVersion：CI 安装了 35.0.0 时交由 AGP 默认解析；
// 本机仅安装更高版本（如 36.0.0）时显式选用最高版本，避免构建时联网下载组件。
val dynamicBuildToolsVersion: String? = run {
    val buildToolsDir = resolveAndroidSdkDir()?.let { File(it, "build-tools") }
    val installedVersions = buildToolsDir
        ?.takeIf { it.isDirectory }
        ?.listFiles()
        ?.filter { it.isDirectory }
        ?.map { it.name }
        ?: return@run null
    if ("35.0.0" in installedVersions) return@run null
    installedVersions
        .mapNotNull { name -> parseBuildToolsVersion(name)?.let { name to it } }
        .maxWithOrNull(
            compareBy<Pair<String, List<Int>>> { it.second[0] }
                .thenBy { it.second[1] }
                .thenBy { it.second[2] }
        )
        ?.first
}

// 读取 Android 发布签名参数：Gradle -P 属性优先，未设置时回退同名环境变量。
val androidKeystoreFileInput = resolveBuildOption("ANDROID_KEYSTORE_FILE").orEmpty()
val androidKeystoreB64Input = resolveBuildOption("ANDROID_KEYSTORE_B64").orEmpty()
val androidKeystorePassword = resolveBuildOption("ANDROID_KEYSTORE_PASSWORD").orEmpty()
val androidKeyAlias = resolveBuildOption("ANDROID_KEY_ALIAS").orEmpty()
val androidKeyPassword = resolveBuildOption("ANDROID_KEY_PASSWORD").orEmpty()

// 解析发布签名 keystore：优先使用显式文件路径，其次把 Base64 内容解码到 build 目录。
val resolvedReleaseKeystoreFile: File? = run {
    val providedFile = androidKeystoreFileInput
        .takeIf { it.isNotEmpty() }
        ?.let { rootProject.file(it) }
    if (providedFile != null && providedFile.isFile) return@run providedFile
    if (androidKeystoreB64Input.isNotEmpty()) {
        val decoded = try {
            Base64.getMimeDecoder().decode(androidKeystoreB64Input)
        } catch (error: IllegalArgumentException) {
            throw GradleException("ANDROID_KEYSTORE_B64 不是合法的 Base64 内容：${error.message}")
        }
        // 密钥库仅供本次构建使用，避免进入项目目录、构建缓存或归档。
        val target = Files.createTempFile("wwmm-release-", ".p12").toFile()
        target.deleteOnExit()
        target.writeBytes(decoded)
        return@run target
    }
    null
}

val releaseSigningConfigured = resolvedReleaseKeystoreFile != null &&
    androidKeystorePassword.isNotEmpty() &&
    androidKeyAlias.isNotEmpty() &&
    androidKeyPassword.isNotEmpty()

// 与 cmake/Internet.cmake 保持完全一致的包路径、变量名与 -s -w 参数。
// Android 目标需要额外追加 -checklinkname=0：Go 1.23+ 默认禁止 //
// go:linkname，而 network 依赖 github.com/wlynxg/anet 在 android 平台
// 会引用 net.zoneCache，不加该链接器参数会导致 Android 交叉编译失败。
val goLdflags = buildString {
    append("-s -w -checklinkname=0")
    if (cloudEndpoint.isNotEmpty()) {
        append(" -X github.com/eggleader-zhang/wwmm-remote/network/internal/agent.builtInEndpoint=$cloudEndpoint")
    }
    if (cloudCaB64.isNotEmpty()) {
        append(" -X github.com/eggleader-zhang/wwmm-remote/network/internal/agent.builtInCAB64=$cloudCaB64")
    }
}

// 定位本机 Go 工具链：优先 PATH，其次常见 Homebrew/官方安装路径。
fun findGoExecutable(): File {
    val candidates = mutableListOf<File>()
    System.getenv("GO")?.trim()?.takeIf { it.isNotEmpty() }?.let { candidates += File(it) }
    System.getenv("PATH").orEmpty().split(File.pathSeparator).filter { it.isNotBlank() }.forEach {
        candidates += File(it, "go")
    }
    candidates += File("/opt/homebrew/bin/go")
    candidates += File("/usr/local/go/bin/go")
    return candidates.firstOrNull { it.isFile && it.canExecute() }
        ?: throw GradleException("未找到 Go 可执行文件，请安装 Go 1.27+ 并加入 PATH。")
}

val goExecutable = findGoExecutable()
val networkDir = rootProject.file("../network")
val goJniLibsDir = layout.buildDirectory.dir("generated/goJniLibs")
val goOutputFile = layout.buildDirectory.file("generated/goJniLibs/arm64-v8a/libwwmm_network.so")

android {
    namespace = "com.wwmm.remote"
    compileSdk = 35
    // 按本机已安装版本动态适配 Build Tools；存在 35.0.0 时保持 AGP 默认解析。
    dynamicBuildToolsVersion?.let { buildToolsVersion = it }
    ndkVersion = "27.3.13750724"

    defaultConfig {
        applicationId = "com.wwmm.remote"
        minSdk = 26
        targetSdk = 35
        versionCode = appVersionCode
        versionName = appVersionName
        buildConfigField("String", "WWMM_VERSION_NAME", "\"$appVersionName\"")
        buildConfigField("int", "WWMM_VERSION_CODE", appVersionCode.toString())

        ndk {
            // Stage 1 仅支持 64 位 ARM（实体设备与主流 Android 模拟器）。
            abiFilters += "arm64-v8a"
        }
        externalNativeBuild {
            cmake {
                // 与桌面端一致启用 C++20；静态链接 C++ 运行时，减少额外 .so 依赖。
                cppFlags += listOf("-std=c++20", "-fexceptions", "-frtti")
                arguments += listOf("-DANDROID_STL=c++_static")
            }
        }
    }

    signingConfigs {
        if (releaseSigningConfigured) {
            create("release") {
                storeFile = resolvedReleaseKeystoreFile
                storePassword = androidKeystorePassword
                keyAlias = androidKeyAlias
                keyPassword = androidKeyPassword
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            if (releaseSigningConfigured) signingConfig = signingConfigs.getByName("release")
        }
        debug {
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

    buildFeatures {
        compose = true
        buildConfig = true
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.31.6"
        }
    }

    packaging {
        jniLibs {
            // 与 Manifest 的 extractNativeLibs=true 配合，确保 Go 辅助程序落到 nativeLibraryDir 并可执行。
            useLegacyPackaging = true
        }
    }

    sourceSets {
        getByName("main") {
            // 生成的 libwwmm_network.so 不污染源码目录，直接作为 jniLibs 源接入 APK。
            jniLibs.srcDir(goJniLibsDir.get().asFile)
        }
    }
}

// 只限制发布构建，开发机和拉取请求的 Debug 构建不需要发布私钥。
tasks.matching { it.name == "preReleaseBuild" }.configureEach {
    doFirst {
        if (!releaseSigningConfigured) {
            throw GradleException("缺少 Android 固定发布签名配置，已停止 Release 构建。请参阅 docs/release-signing.md。")
        }
    }
}

// 自动交叉编译 Go wwmm-network 辅助进程为 Android arm64 可执行文件。
val buildGoNetworkHelper = tasks.register<Exec>("buildGoNetworkHelper") {
    group = "build"
    description = "交叉编译 Go wwmm-network 为 arm64-v8a/libwwmm_network.so"
    workingDir = networkDir
    val outputFile = goOutputFile.get().asFile
    inputs.files(fileTree(networkDir) {
        include("**/*.go", "go.mod", "go.sum")
    })
    inputs.property("ldflags", goLdflags)
    inputs.property("goExecutable", goExecutable.absolutePath)
    outputs.file(outputFile)
    environment("GOOS", "android")
    environment("GOARCH", "arm64")
    environment("CGO_ENABLED", "0")
    commandLine(
        goExecutable.absolutePath,
        "build",
        "-mod=readonly",
        "-trimpath",
        "-ldflags=$goLdflags",
        "-o",
        outputFile.absolutePath,
        "./cmd/wwmm-network"
    )
    doFirst {
        outputFile.parentFile.mkdirs()
    }
}

// preBuild 之前完成 Go 辅助程序编译，确保 APK 打包能收集到生成的 jniLibs。
tasks.named("preBuild") {
    dependsOn(buildGoNetworkHelper)
}

dependencies {
    implementation("androidx.core:core-ktx:1.15.0")
    implementation("androidx.activity:activity-compose:1.9.3")

    // Jetpack Compose BOM 统一管理 Compose 各库版本。
    implementation(platform("androidx.compose:compose-bom:2024.12.01"))
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.ui:ui-graphics")
    implementation("androidx.compose.ui:ui-tooling-preview")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material3:material3-window-size-class")
    implementation("androidx.compose.material:material-icons-extended")
    debugImplementation("androidx.compose.ui:ui-tooling")

    implementation("androidx.compose.material3.adaptive:adaptive:1.0.0")
    implementation("androidx.window:window:1.3.0")
    implementation("androidx.lifecycle:lifecycle-runtime-ktx:2.8.7")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.8.7")
    implementation("androidx.navigation:navigation-compose:2.8.5")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.9.0")
    implementation("org.jetbrains.kotlinx:kotlinx-serialization-json:1.7.3")

    testImplementation("junit:junit:4.13.2")
}
