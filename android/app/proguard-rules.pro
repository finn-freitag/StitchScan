# JNI entry points and the progress callback are looked up by name.
-keep class com.finnfreitag.stitchscan.NativeLib { *; }
-keep interface com.finnfreitag.stitchscan.NativeLib$Progress { *; }
-keep class * implements com.finnfreitag.stitchscan.NativeLib$Progress { *; }
-keep class org.opencv.** { *; }
