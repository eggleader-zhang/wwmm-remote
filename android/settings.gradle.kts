// Android 工程设置：统一声明插件与依赖仓库，启用 :app 模块。
pluginManagement {
    repositories {
        google()
        // 发布机共享出口可能遇到 Maven Central 限流，先查 Google 托管的镜像。
        if (System.getenv("GITHUB_ACTIONS") == "true") {
            maven("https://maven-central.storage-download.googleapis.com/maven2/")
        }
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        if (System.getenv("GITHUB_ACTIONS") == "true") {
            maven("https://maven-central.storage-download.googleapis.com/maven2/")
        }
        mavenCentral()
    }
}

rootProject.name = "WWMMRemoteAndroid"
include(":app")
