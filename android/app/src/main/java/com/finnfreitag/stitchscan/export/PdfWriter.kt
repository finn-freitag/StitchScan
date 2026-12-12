package com.finnfreitag.stitchscan.export

import java.io.ByteArrayOutputStream
import java.io.DataInputStream
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.util.Locale

/**
 * Minimal PDF writer: one page with one image at an exact physical size.
 * JPEG data is embedded as-is (DCTDecode); PNG (8 bit RGB, non interlaced)
 * as its zlib stream with PNG predictors (FlateDecode). Nothing is decoded,
 * so even very large scans need almost no memory.
 */
object PdfWriter {
    private class Img(val w: Int, val h: Int, val filter: String, val decodeParms: String?, val colorSpace: String,
                      val data: (OutputStream) -> Unit, val length: Long)

    fun write(image: File, widthMM: Double, heightMM: Double, out: OutputStream) {
        val img = when (image.extension.lowercase(Locale.ROOT)) {
            "jpg", "jpeg" -> jpeg(image)
            "png" -> png(image)
            else -> throw IOException("unsupported image type")
        }
        var wPt = widthMM / 25.4 * 72
        var hPt = heightMM / 25.4 * 72
        // pages above 200 inches need a user unit
        var userUnit = 1.0
        val maxPt = 14400.0
        if (wPt > maxPt || hPt > maxPt) {
            userUnit = kotlin.math.ceil(maxOf(wPt, hPt) / maxPt)
            wPt /= userUnit
            hPt /= userUnit
        }
        val w = CountingStream(out)
        val offsets = LongArray(6)
        fun f(v: Double) = String.format(Locale.ROOT, "%.3f", v)
        w.ascii("%PDF-1.6\n%âãÏÓ\n")
        offsets[1] = w.count
        w.ascii("1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n")
        offsets[2] = w.count
        w.ascii("2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n")
        offsets[3] = w.count
        w.ascii("3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 ${f(wPt)} ${f(hPt)}] " +
            (if (userUnit != 1.0) "/UserUnit ${f(userUnit)} " else "") +
            "/Resources << /XObject << /Im0 4 0 R >> >> /Contents 5 0 R >>\nendobj\n")
        offsets[4] = w.count
        w.ascii("4 0 obj\n<< /Type /XObject /Subtype /Image /Width ${img.w} /Height ${img.h} " +
            "/ColorSpace ${img.colorSpace} /BitsPerComponent 8 /Filter ${img.filter} " +
            (img.decodeParms?.let { "/DecodeParms $it " } ?: "") + "/Length ${img.length} >>\nstream\n")
        img.data(w)
        w.ascii("\nendstream\nendobj\n")
        val content = "q ${f(wPt)} 0 0 ${f(hPt)} 0 0 cm /Im0 Do Q\n"
        offsets[5] = w.count
        w.ascii("5 0 obj\n<< /Length ${content.length} >>\nstream\n$content\nendstream\nendobj\n")
        val xref = w.count
        w.ascii("xref\n0 6\n0000000000 65535 f \n")
        for (i in 1..5) w.ascii(String.format(Locale.ROOT, "%010d 00000 n \n", offsets[i]))
        w.ascii("trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n$xref\n%%EOF\n")
        w.flush()
    }

    private fun jpeg(file: File): Img {
        // read the frame header for size and components
        DataInputStream(file.inputStream().buffered()).use { s ->
            if (s.readUnsignedShort() != 0xFFD8) throw IOException("not a JPEG")
            while (true) {
                var marker = s.readUnsignedByte()
                while (marker != 0xFF) marker = s.readUnsignedByte()
                var code = s.readUnsignedByte()
                while (code == 0xFF) code = s.readUnsignedByte()
                if (code == 0xD8 || code in 0xD0..0xD7 || code == 0x01) continue
                val len = s.readUnsignedShort()
                if (code in 0xC0..0xCF && code != 0xC4 && code != 0xC8 && code != 0xCC) {
                    s.readUnsignedByte()
                    val h = s.readUnsignedShort()
                    val w = s.readUnsignedShort()
                    val comps = s.readUnsignedByte()
                    val cs = if (comps == 1) "/DeviceGray" else "/DeviceRGB"
                    return Img(w, h, "/DCTDecode", null, cs, { o -> file.inputStream().use { it.copyTo(o, 256 * 1024) } }, file.length())
                }
                s.skipBytes(len - 2)
            }
        }
    }

    private fun png(file: File): Img {
        var w = 0
        var h = 0
        val idat = ArrayList<Pair<Long, Int>>()  // offset, length
        DataInputStream(file.inputStream().buffered()).use { s ->
            val sig = ByteArray(8)
            s.readFully(sig)
            var pos = 8L
            while (true) {
                val len = s.readInt()
                val type = ByteArray(4).also { s.readFully(it) }.toString(Charsets.US_ASCII)
                pos += 8
                when (type) {
                    "IHDR" -> {
                        w = s.readInt(); h = s.readInt()
                        val depth = s.readUnsignedByte(); val color = s.readUnsignedByte()
                        s.readUnsignedByte(); s.readUnsignedByte(); val interlace = s.readUnsignedByte()
                        if (depth != 8 || color != 2 || interlace != 0) throw IOException("PNG must be 8 bit RGB")
                        s.skipBytes(len - 13)
                    }
                    "IDAT" -> {
                        idat.add(Pair(pos, len))
                        var left = len.toLong()
                        while (left > 0) left -= s.skip(left)
                    }
                    "IEND" -> break
                    else -> {
                        var left = len.toLong()
                        while (left > 0) left -= s.skip(left)
                    }
                }
                s.readInt()  // crc
                pos += len + 4L
            }
        }
        val total = idat.sumOf { it.second.toLong() }
        return Img(w, h, "/FlateDecode", "<< /Predictor 15 /Colors 3 /BitsPerComponent 8 /Columns $w >>", "/DeviceRGB",
            { o ->
                java.io.RandomAccessFile(file, "r").use { raf ->
                    val buf = ByteArray(256 * 1024)
                    for ((off, len) in idat) {
                        raf.seek(off)
                        var left = len
                        while (left > 0) {
                            val n = raf.read(buf, 0, minOf(buf.size, left))
                            if (n < 0) throw IOException("truncated PNG")
                            o.write(buf, 0, n)
                            left -= n
                        }
                    }
                }
            }, total)
    }

    private class CountingStream(private val out: OutputStream) : OutputStream() {
        var count = 0L
        override fun write(b: Int) { out.write(b); count++ }
        override fun write(b: ByteArray, off: Int, len: Int) { out.write(b, off, len); count += len }
        override fun flush() = out.flush()
        fun ascii(s: String) {
            val bo = ByteArrayOutputStream()
            for (c in s) bo.write(c.code and 0xFF)
            write(bo.toByteArray())
        }
    }
}
