# JNI 原生桥接类与 native 方法必须保留，避免 Release 混淆/裁剪后出现 UnsatisfiedLinkError。
-keep class com.wwmm.remote.core.NativeCore { *; }
-keepclasseswithmembernames class * {
    native <methods>;
}
-keep class com.wwmm.remote.core.** { *; }
