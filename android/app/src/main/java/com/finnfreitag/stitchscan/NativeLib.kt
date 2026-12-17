package com.finnfreitag.stitchscan

import java.nio.ByteBuffer

/** JNI bindings to the C++ StitchScan core (see cpp/jni.cpp). */
object NativeLib {
    init {
        System.loadLibrary("opencv_java4")
        System.loadLibrary("stitchscan")
    }

    fun interface Progress {
        /** Return false to cancel. */
        fun onProgress(fraction: Double, stage: String): Boolean
    }

    @JvmStatic external fun version(): String

    /** manifest JSON -> result JSON (see AnalyzeResult). */
    @JvmStatic external fun analyze(manifest: String, alignmentPath: String, previewPath: String, progress: Progress?): String

    /** options JSON -> result JSON (see RenderResult). */
    @JvmStatic external fun render(alignmentPath: String, options: String, progress: Progress?): String

    /** Builds the deep zoom tile pack (.sstp) of a result image -> {"ok","error"}. */
    @JvmStatic external fun makeTiles(imagePath: String, tilesPath: String): String

    @JvmStatic external fun trackerCreate(): Long
    @JvmStatic external fun trackerDestroy(handle: Long)
    @JvmStatic external fun trackerSetKeyframe(handle: Long, gray: ByteBuffer, width: Int, height: Int, stride: Int)
    /** out = [dx, dy, scale, overlap, inliers]; dx/dy in keyframe widths/heights (camera motion). */
    @JvmStatic external fun trackerTrack(handle: Long, gray: ByteBuffer, width: Int, height: Int, stride: Int, out: DoubleArray): Boolean
    @JvmStatic external fun sharpness(gray: ByteBuffer, width: Int, height: Int, stride: Int): Double
}
