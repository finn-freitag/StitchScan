package com.finnfreitag.stitchscan.capture

import android.content.Context
import android.graphics.ImageFormat
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import kotlin.math.abs
import kotlin.math.hypot

/** Properties of the back camera relevant for planning and metadata. */
data class CameraSpecs(
    val cameraId: String,
    val maxWidth: Int,             // largest 4:3 JPEG size (landscape)
    val maxHeight: Int,
    val focal35: Double,           // 35mm equivalent focal length
    val focusCalibrated: Boolean,  // LENS_FOCUS_DISTANCE is in calibrated diopters
    val minFocusCm: Double,
) {
    companion object {
        fun query(context: Context): CameraSpecs {
            val cm = context.getSystemService(Context.CAMERA_SERVICE) as CameraManager
            val id = cm.cameraIdList.firstOrNull {
                cm.getCameraCharacteristics(it).get(CameraCharacteristics.LENS_FACING) == CameraMetadata.LENS_FACING_BACK
            } ?: cm.cameraIdList.first()
            val ch = cm.getCameraCharacteristics(id)
            val map = ch.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
            val sizes = map?.getOutputSizes(ImageFormat.JPEG)?.toList().orEmpty()
            val best = sizes.filter { abs(it.width.toDouble() / it.height - 4.0 / 3.0) < 0.02 }
                .maxByOrNull { it.width.toLong() * it.height } ?: sizes.maxByOrNull { it.width.toLong() * it.height }
            val focal = ch.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)?.firstOrNull()?.toDouble() ?: 0.0
            val phys = ch.get(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE)
            val active = ch.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE)
            val pixArr = ch.get(CameraCharacteristics.SENSOR_INFO_PIXEL_ARRAY_SIZE)
            var f35 = 26.0
            if (focal > 0 && phys != null && phys.width > 0) {
                // physical size of the active area with the 4:3 output crop
                var w = phys.width.toDouble()
                var h = phys.height.toDouble()
                if (active != null && pixArr != null && pixArr.width > 0) {
                    w *= active.width().toDouble() / pixArr.width
                    h *= active.height().toDouble() / pixArr.height
                }
                if (w / h > 4.0 / 3.0) w = h * 4.0 / 3.0 else h = w * 3.0 / 4.0
                f35 = focal * 43.2666 / hypot(w, h)
            }
            val calib = ch.get(CameraCharacteristics.LENS_INFO_FOCUS_DISTANCE_CALIBRATION) ==
                CameraMetadata.LENS_INFO_FOCUS_DISTANCE_CALIBRATION_CALIBRATED
            val minFocusDiopters = ch.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE)?.toDouble() ?: 0.0
            val minFocusCm = if (calib && minFocusDiopters > 0) 100.0 / minFocusDiopters else 10.0
            return CameraSpecs(id, best?.width ?: 4000, best?.height ?: 3000, f35.coerceIn(10.0, 80.0), calib, minFocusCm)
        }
    }
}
