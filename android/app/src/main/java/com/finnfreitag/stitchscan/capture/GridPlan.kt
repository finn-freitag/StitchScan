package com.finnfreitag.stitchscan.capture

import kotlin.math.ceil
import kotlin.math.max
import kotlin.math.min

/**
 * Capture plan for the guided grid. Photos are taken in portrait orientation;
 * the grid is chosen so the stitched result reaches the target resolution and
 * neighbors overlap enough for reliable stitching.
 */
data class GridPlan(
    val rows: Int,
    val cols: Int,
    val footprintWcm: Double,    // area covered by one photo
    val footprintHcm: Double,
    val heightCm: Double,        // recommended camera height above the paper
    val effectiveDpi: Int,       // resolution actually reached (may be below the target)
    val stepX: Double,           // camera movement between columns, in frame widths
    val stepY: Double,           // ... between rows, in frame heights
) {
    val count get() = rows * cols

    companion object {
        private const val MARGIN_CM = 2.0          // cover a bit beyond the edges
        private const val MIN_HEIGHT_CM = 12.0
        private const val MAX_HEIGHT_CM = 55.0      // comfortable arm length

        fun compute(docWcm: Double, docHcm: Double, specs: CameraSpecs, targetDpi: Int, overlapPct: Int): GridPlan {
            val pxShort = min(specs.maxWidth, specs.maxHeight).toDouble()
            val pxLong = max(specs.maxWidth, specs.maxHeight).toDouble()
            val ov = overlapPct / 100.0
            // usable resolution: perspective, blending and edge falloff cost some
            val usable = 0.85
            var fw = pxShort * usable / targetDpi * 2.54
            val minH = max(MIN_HEIGHT_CM, specs.minFocusCm * 1.2)
            // footprint (short side) at a given height: 35mm-equivalent short side is 25.96 mm
            fun widthAt(h: Double) = h * 25.96 / specs.focal35
            fw = fw.coerceIn(widthAt(minH), widthAt(MAX_HEIGHT_CM))
            // no need for more photos than one when the document fits into one
            val W = docWcm + 2 * MARGIN_CM
            val H = docHcm + 2 * MARGIN_CM
            var fh = fw * pxLong / pxShort
            if (fw >= W && fh >= H) {
                // single shot is enough; pick the height that just fits
                val need = max(W, H * pxShort / pxLong)
                fw = need.coerceAtLeast(widthAt(minH))
                fh = fw * pxLong / pxShort
            }
            val cols = if (W <= fw) 1 else ceil((W - fw) / (fw * (1 - ov))).toInt() + 1
            val rows = if (H <= fh) 1 else ceil((H - fh) / (fh * (1 - ov))).toInt() + 1
            // spread the grid evenly over the document
            val stepX = if (cols > 1) (W - fw) / (cols - 1) / fw else 0.0
            val stepY = if (rows > 1) (H - fh) / (rows - 1) / fh else 0.0
            val height = fw * specs.focal35 / 25.96
            val dpi = (pxShort * usable / fw * 2.54).toInt()
            return GridPlan(rows, cols, fw, fh, height, dpi, stepX, stepY)
        }

        /** Serpentine order: row 0 left to right, row 1 right to left, ... */
        fun cellAt(index: Int, cols: Int): Pair<Int, Int> {
            val r = index / cols
            val c0 = index % cols
            return Pair(r, if (r % 2 == 0) c0 else cols - 1 - c0)
        }
    }
}
