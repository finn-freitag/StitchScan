package com.finnfreitag.stitchscan.export

import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Environment
import android.provider.MediaStore
import androidx.core.content.FileProvider
import com.finnfreitag.stitchscan.data.Scan
import com.finnfreitag.stitchscan.data.ScanStore
import java.io.File
import java.io.IOException

/** Saving to the gallery / Downloads and sharing. */
class Exporter(private val context: Context, private val store: ScanStore) {

    fun resultFile(scan: Scan): File? = scan.resultFile?.let { File(store.dir(scan.id), it) }?.takeIf { it.exists() }

    private fun baseName(scan: Scan) = scan.name.replace(Regex("[^A-Za-z0-9 _-]"), "_").trim().ifBlank { "scan" }

    /** Physical size for the PDF; falls back to 300 dpi when unknown. */
    fun pageSizeMM(scan: Scan): Pair<Double, Double> {
        val r = scan.result?.optJSONObject("render")
        val w = r?.optInt("width") ?: 0
        val h = r?.optInt("height") ?: 0
        if (scan.knownWidthMM > 0 && w > 0) return Pair(scan.knownWidthMM, scan.knownWidthMM * h / w)
        scan.physicalSizeMM()?.let { return it }
        return Pair(w / 300.0 * 25.4, h / 300.0 * 25.4)
    }

    fun makePdf(scan: Scan): File {
        val img = resultFile(scan) ?: throw IOException("No result yet.")
        val out = File(context.cacheDir, "export/${baseName(scan)}.pdf").apply { parentFile?.mkdirs() }
        val (wmm, hmm) = pageSizeMM(scan)
        out.outputStream().buffered(1 shl 20).use { PdfWriter.write(img, wmm, hmm, it) }
        return out
    }

    fun saveImageToGallery(scan: Scan): Uri {
        val img = resultFile(scan) ?: throw IOException("No result yet.")
        val mime = if (img.extension == "png") "image/png" else "image/jpeg"
        val values = ContentValues().apply {
            put(MediaStore.Images.Media.DISPLAY_NAME, "${baseName(scan)}.${img.extension}")
            put(MediaStore.Images.Media.MIME_TYPE, mime)
            put(MediaStore.Images.Media.RELATIVE_PATH, Environment.DIRECTORY_PICTURES + "/StitchScan")
            put(MediaStore.Images.Media.IS_PENDING, 1)
        }
        return insert(MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY), values, img)
    }

    fun savePdfToDownloads(scan: Scan): Uri {
        val pdf = makePdf(scan)
        val values = ContentValues().apply {
            put(MediaStore.Downloads.DISPLAY_NAME, pdf.name)
            put(MediaStore.Downloads.MIME_TYPE, "application/pdf")
            put(MediaStore.Downloads.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS + "/StitchScan")
            put(MediaStore.Downloads.IS_PENDING, 1)
        }
        return insert(MediaStore.Downloads.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY), values, pdf).also { pdf.delete() }
    }

    private fun insert(collection: Uri, values: ContentValues, src: File): Uri {
        val cr = context.contentResolver
        val uri = cr.insert(collection, values) ?: throw IOException("Cannot create the file.")
        try {
            cr.openOutputStream(uri)?.use { out -> src.inputStream().use { it.copyTo(out, 1 shl 20) } }
                ?: throw IOException("Cannot write the file.")
            cr.update(uri, ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }, null, null)
        } catch (e: Exception) {
            cr.delete(uri, null, null)
            throw e
        }
        return uri
    }

    fun shareIntent(scan: Scan, pdf: Boolean): Intent {
        val file = if (pdf) makePdf(scan) else {
            val img = resultFile(scan) ?: throw IOException("No result yet.")
            // share under a readable name
            File(context.cacheDir, "export/${baseName(scan)}.${img.extension}").also {
                it.parentFile?.mkdirs()
                img.copyTo(it, overwrite = true)
            }
        }
        val uri = FileProvider.getUriForFile(context, context.packageName + ".files", file)
        val mime = when (file.extension) { "pdf" -> "application/pdf"; "png" -> "image/png"; else -> "image/jpeg" }
        return Intent.createChooser(Intent(Intent.ACTION_SEND).apply {
            type = mime
            putExtra(Intent.EXTRA_STREAM, uri)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }, "Share scan")
    }
}
