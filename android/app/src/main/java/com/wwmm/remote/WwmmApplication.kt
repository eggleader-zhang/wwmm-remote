package com.wwmm.remote

import android.app.Application

/**
 * WWMM Remote 应用入口。
 *
 * 在进程启动时创建并启动应用级单例 [AppContainer]，
 * 使主入口与远程桌面 Activity 共享身份、发现、网络桥接与远控会话控制器。
 */
class WwmmApplication : Application() {
    lateinit var container: AppContainer
        private set

    override fun onCreate() {
        super.onCreate()
        container = AppContainer.get(this)
        container.start()
    }
}
