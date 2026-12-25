package com.wwmm.remote

import com.wwmm.remote.core.DesktopOs
import com.wwmm.remote.core.HidKeys
import com.wwmm.remote.core.isNewerVersion
import com.wwmm.remote.core.parseReleaseJson
import com.wwmm.remote.core.parseSha256Sums
import com.wwmm.remote.core.parseTagFromRedirectUrl
import com.wwmm.remote.ui.input.GestureKeyCombo
import com.wwmm.remote.ui.input.ThreeFingerDirection
import com.wwmm.remote.ui.input.classifyThreeFingerSwipe
import com.wwmm.remote.ui.input.mapPinchZoomWheel
import com.wwmm.remote.ui.input.mapThreeFingerGesture
import com.wwmm.remote.ui.input.zoomModifierMask
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 在线更新纯函数、多指触控手势映射纯函数单元测试。
 */
class AppUpdaterTest {

    // ============================ 版本比较 ============================

    @Test
    fun isNewerVersionHandlesPrefixesAndNumericSegments() {
        assertTrue(isNewerVersion("v3.2.0", "3.1.9"))
        assertTrue(isNewerVersion("3.2.0", "v3.1.9"))
        assertTrue(isNewerVersion("3.2.0", "V3.1.9"))
        assertTrue(isNewerVersion("3.10.0", "3.9.9"))
        assertTrue(isNewerVersion("4.0.0", "3.99.99"))
        assertFalse(isNewerVersion("3.1.9", "3.2.0"))
        assertFalse(isNewerVersion("3.2.0", "3.2.0"))
        assertFalse(isNewerVersion("v3.2.0", "v3.2.0"))
        // 段数不足时按 0 补齐比较。
        assertFalse(isNewerVersion("3.2", "3.2.0"))
        assertTrue(isNewerVersion("3.2.1", "3.2"))
    }

    @Test
    fun isNewerVersionHandlesPrereleaseSuffixes() {
        assertTrue(isNewerVersion("3.2.0", "3.2.0-beta.1"))
        assertFalse(isNewerVersion("3.2.0-beta.1", "3.2.0"))
        assertTrue(isNewerVersion("3.2.0-beta.2", "3.2.0-beta.1"))
        assertFalse(isNewerVersion("3.2.0-beta.1", "3.2.0-beta.2"))
        assertTrue(isNewerVersion("3.2.0-rc.1", "3.2.0-beta.9"))
        assertTrue(isNewerVersion("3.2.0-beta.10", "3.2.0-beta.2"))
        assertFalse(isNewerVersion("3.2.0-beta.2", "3.2.0-beta.10"))
        assertTrue(isNewerVersion("3.3.0-beta.1", "3.2.0"))
        // 构建元数据不参与比较。
        assertFalse(isNewerVersion("3.2.0+build.2", "3.2.0+build.1"))
    }

    @Test
    fun isNewerVersionRejectsInvalidVersions() {
        assertFalse(isNewerVersion("not-a-version", "3.2.0"))
        assertFalse(isNewerVersion("3.2.0", "abc"))
        assertFalse(isNewerVersion("", "3.2.0"))
        assertFalse(isNewerVersion("3.2.0", ""))
        assertFalse(isNewerVersion("3.2.x", "3.1.0"))
        assertFalse(isNewerVersion("v", "3.2.0"))
        assertFalse(isNewerVersion("3.2.0-", "3.1.0"))
    }

    // ============================ Releases JSON 解析 ============================

    @Test
    fun parseReleaseJsonExtractsVersionChangelogAndAssets() {
        val json = """
            {
              "tag_name": "v3.2.0",
              "body": "- 新增折叠屏自动横屏\n- 升级 OPPO 风格交互",
              "html_url": "https://github.com/eggleader-zhang/wwmm-remote/releases/tag/v3.2.0",
              "assets": [
                {
                  "name": "WWMM-Remote.apk",
                  "browser_download_url": "https://github.com/eggleader-zhang/wwmm-remote/releases/download/v3.2.0/WWMM-Remote.apk"
                },
                {
                  "name": "SHA256SUMS.txt",
                  "browser_download_url": "https://github.com/eggleader-zhang/wwmm-remote/releases/download/v3.2.0/SHA256SUMS.txt"
                }
              ]
            }
        """.trimIndent()
        val info = parseReleaseJson(json)
        assertNotNull(info)
        info!!
        assertEquals("v3.2.0", info.tagName)
        assertEquals("3.2.0", info.version)
        assertEquals("- 新增折叠屏自动横屏\n- 升级 OPPO 风格交互", info.changelog)
        assertEquals(
            "https://github.com/eggleader-zhang/wwmm-remote/releases/tag/v3.2.0",
            info.htmlUrl
        )
        assertEquals(
            "https://github.com/eggleader-zhang/wwmm-remote/releases/download/v3.2.0/WWMM-Remote.apk",
            info.apkUrl
        )
        assertEquals(
            "https://github.com/eggleader-zhang/wwmm-remote/releases/download/v3.2.0/SHA256SUMS.txt",
            info.checksumUrl
        )
    }

    @Test
    fun parseReleaseJsonFallsBackToConstructedAssetUrls() {
        val json = """{"tag_name":"v3.2.1","body":"","assets":[]}"""
        val info = parseReleaseJson(json)
        assertNotNull(info)
        assertEquals("3.2.1", info!!.version)
        assertEquals(
            "https://github.com/eggleader-zhang/wwmm-remote/releases/download/v3.2.1/WWMM-Remote.apk",
            info.apkUrl
        )
        assertEquals(
            "https://github.com/eggleader-zhang/wwmm-remote/releases/download/v3.2.1/SHA256SUMS.txt",
            info.checksumUrl
        )
    }

    @Test
    fun parseReleaseJsonReturnsNullForInvalidInput() {
        assertNull(parseReleaseJson(""))
        assertNull(parseReleaseJson("not json"))
        assertNull(parseReleaseJson("[]"))
        assertNull(parseReleaseJson("{}"))
        assertNull(parseReleaseJson("""{"tag_name":""}"""))
    }

    // ============================ 重定向 URL 与校验文件解析 ============================

    @Test
    fun parseTagFromRedirectUrlExtractsReleaseTag() {
        assertEquals(
            "v3.2.0",
            parseTagFromRedirectUrl(
                "https://github.com/eggleader-zhang/wwmm-remote/releases/tag/v3.2.0"
            )
        )
        assertEquals(
            "v3.2.0",
            parseTagFromRedirectUrl(
                "https://github.com/eggleader-zhang/wwmm-remote/releases/tag/v3.2.0?expanded=true"
            )
        )
        assertNull(
            parseTagFromRedirectUrl(
                "https://github.com/eggleader-zhang/wwmm-remote/releases/latest"
            )
        )
        assertNull(parseTagFromRedirectUrl(""))
    }

    @Test
    fun parseSha256SumsMatchesTargetAssetOnly() {
        val hash = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
        val other = "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
        val text = """
            # release checksums
            $other  WWMM-Remote-macOS.dmg
            $hash *WWMM-Remote.apk
        """.trimIndent()
        assertEquals(hash, parseSha256Sums(text, "WWMM-Remote.apk"))
        assertEquals(other, parseSha256Sums(text, "WWMM-Remote-macOS.dmg"))
        assertNull(parseSha256Sums(text, "Other.apk"))
        assertNull(parseSha256Sums("", "WWMM-Remote.apk"))
        assertNull(parseSha256Sums("not-a-hash  WWMM-Remote.apk", "WWMM-Remote.apk"))
    }

    // ============================ 多指触控手势映射 ============================

    @Test
    fun threeFingerSwipeMapsToMacAndWindowsShortcuts() {
        // 三指上滑：macOS Ctrl+↑；Windows Win+Tab。
        assertEquals(
            GestureKeyCombo(HidKeys.KEY_UP, HidKeys.MOD_LEFT_CTRL),
            mapThreeFingerGesture(ThreeFingerDirection.UP, DesktopOs.MACOS)
        )
        assertEquals(
            GestureKeyCombo(HidKeys.KEY_TAB, HidKeys.MOD_LEFT_GUI),
            mapThreeFingerGesture(ThreeFingerDirection.UP, DesktopOs.WINDOWS)
        )
        // 三指下滑：macOS Ctrl+↓；Windows Win+D。
        assertEquals(
            GestureKeyCombo(HidKeys.KEY_DOWN, HidKeys.MOD_LEFT_CTRL),
            mapThreeFingerGesture(ThreeFingerDirection.DOWN, DesktopOs.MACOS)
        )
        assertEquals(
            GestureKeyCombo(HidKeys.KEY_D, HidKeys.MOD_LEFT_GUI, 'D'),
            mapThreeFingerGesture(ThreeFingerDirection.DOWN, DesktopOs.WINDOWS)
        )
        // 三指左/右滑：macOS Ctrl+←/→；Windows Ctrl+Win+←/→。
        assertEquals(
            GestureKeyCombo(HidKeys.KEY_LEFT, HidKeys.MOD_LEFT_CTRL),
            mapThreeFingerGesture(ThreeFingerDirection.LEFT, DesktopOs.MACOS)
        )
        assertEquals(
            GestureKeyCombo(HidKeys.KEY_RIGHT, HidKeys.MOD_LEFT_CTRL),
            mapThreeFingerGesture(ThreeFingerDirection.RIGHT, DesktopOs.MACOS)
        )
        assertEquals(
            GestureKeyCombo(
                HidKeys.KEY_LEFT,
                HidKeys.MOD_LEFT_CTRL or HidKeys.MOD_LEFT_GUI
            ),
            mapThreeFingerGesture(ThreeFingerDirection.LEFT, DesktopOs.WINDOWS)
        )
        assertEquals(
            GestureKeyCombo(
                HidKeys.KEY_RIGHT,
                HidKeys.MOD_LEFT_CTRL or HidKeys.MOD_LEFT_GUI
            ),
            mapThreeFingerGesture(ThreeFingerDirection.RIGHT, DesktopOs.WINDOWS)
        )
    }

    @Test
    fun classifyThreeFingerSwipeDetectsDominantAxis() {
        assertEquals(ThreeFingerDirection.UP, classifyThreeFingerSwipe(4f, -60f))
        assertEquals(ThreeFingerDirection.DOWN, classifyThreeFingerSwipe(-6f, 80f))
        assertEquals(ThreeFingerDirection.LEFT, classifyThreeFingerSwipe(-70f, 10f))
        assertEquals(ThreeFingerDirection.RIGHT, classifyThreeFingerSwipe(90f, -12f))
        assertNull(classifyThreeFingerSwipe(10f, 12f, threshold = 44f))
        assertNull(classifyThreeFingerSwipe(0f, 0f))
    }

    @Test
    fun pinchZoomMapsToPlatformModifierAndVerticalWheel() {
        assertEquals(HidKeys.MOD_LEFT_GUI, zoomModifierMask(DesktopOs.MACOS))
        assertEquals(HidKeys.MOD_LEFT_CTRL, zoomModifierMask(DesktopOs.WINDOWS))
        val macZoomIn = mapPinchZoomWheel(20f, DesktopOs.MACOS)
        assertEquals(0, macZoomIn.dx)
        assertEquals(10, macZoomIn.dy)
        assertEquals(HidKeys.MOD_LEFT_GUI, macZoomIn.mods)
        val winZoomOut = mapPinchZoomWheel(-20f, DesktopOs.WINDOWS)
        assertEquals(0, winZoomOut.dx)
        assertEquals(-10, winZoomOut.dy)
        assertEquals(HidKeys.MOD_LEFT_CTRL, winZoomOut.mods)
    }
}
