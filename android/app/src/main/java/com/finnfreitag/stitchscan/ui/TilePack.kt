package com.finnfreitag.stitchscan.ui

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Point
import android.graphics.Rect
import android.net.Uri
import android.util.LruCache
import com.davemorrissey.labs.subscaleview.decoder.ImageRegionDecoder
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.FileChannel
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.min

/**
 * Reader for the deep zoom tile pack ("SSTP", written by the core, see
 * core/src/tiles.cpp): 512 px JPEG tiles of the result at full resolution and
 * every power-of-two downscale, in one file with an offset table. Decoding a
 * view only touches the few small tiles it needs, at the right resolution –
 * unlike region decoding of a huge PNG/JPEG, which reads the file from the top.
 */
class TilePack private constructor(private val channel: FileChannel) {
    class Level(val width: Int, val height: Int, val cols: Int, val rows: Int, val first: Int)

    var width = 0; private set
    var height = 0; private set
    var tileSize = 512; private set
    lateinit var levels: List<Level>; private set
    private lateinit var offsets: LongArray
    private lateinit var lengths: IntArray

    private fun readHeader() {
        val head = read(0, 24)
        if (head.get() != 'S'.code.toByte() || head.get() != 'S'.code.toByte() ||
            head.get() != 'T'.code.toByte() || head.get() != 'P'.code.toByte()) throw IOException("not a tile pack")
        if (head.int != 1) throw IOException("unsupported tile pack version")
        width = head.int
        height = head.int
        tileSize = head.int
        val n = head.int
        if (width <= 0 || height <= 0 || tileSize <= 0 || n !in 1..40) throw IOException("corrupt tile pack")
        val lv = read(24, n * 16)
        var first = 0
        levels = List(n) {
            val l = Level(lv.int, lv.int, lv.int, lv.int, first)
            first += l.cols * l.rows
            l
        }
        val idx = read(24L + n * 16, first * 12)
        offsets = LongArray(first)
        lengths = IntArray(first)
        val size = channel.size()
        for (i in 0 until first) {
            offsets[i] = idx.long
            lengths[i] = idx.int
            if (offsets[i] < 0 || lengths[i] < 0 || offsets[i] + lengths[i] > size) throw IOException("truncated tile pack")
        }
    }

    /** Positional reads are thread safe, so tiles can be decoded in parallel. */
    private fun read(pos: Long, len: Int): ByteBuffer {
        val b = ByteBuffer.allocate(len).order(ByteOrder.LITTLE_ENDIAN)
        var p = pos
        while (b.hasRemaining()) {
            val r = channel.read(b, p)
            if (r < 0) throw IOException("unexpected end of tile pack")
            p += r
        }
        b.flip()
        return b
    }

    fun tileBytes(level: Int, col: Int, row: Int): ByteArray {
        val l = levels[level]
        val i = l.first + row * l.cols + col
        return read(offsets[i], lengths[i]).array()
    }

    fun close() = runCatching { channel.close() }

    companion object {
        fun open(file: File): TilePack {
            val ch = RandomAccessFile(file, "r").channel
            try {
                return TilePack(ch).apply { readHeader() }
            } catch (e: Exception) {
                ch.close()
                throw e
            }
        }

        /** True if [tiles] is a readable pack that is not older than [result]. */
        fun isValidFor(tiles: File, result: File): Boolean {
            if (!tiles.isFile || tiles.lastModified() + 2000 < result.lastModified()) return false
            return runCatching { open(tiles).close() }.isSuccess
        }
    }
}

/** SubsamplingScaleImageView region decoder backed by a [TilePack]. */
class TilePackDecoder : ImageRegionDecoder {
    @Volatile private var pack: TilePack? = null
    private val paint = Paint(Paint.FILTER_BITMAP_FLAG)
    private val cache = object : LruCache<Long, Bitmap>(64 shl 20) {
        override fun sizeOf(key: Long, value: Bitmap) = value.byteCount
    }

    override fun init(context: Context, uri: Uri): Point {
        val p = TilePack.open(File(uri.path ?: throw IOException("no path")))
        pack = p
        return Point(p.width, p.height)
    }

    private fun tile(p: TilePack, level: Int, col: Int, row: Int): Bitmap? {
        val key = (level.toLong() shl 48) or (row.toLong() shl 24) or col.toLong()
        cache.get(key)?.let { return it }
        val bytes = p.tileBytes(level, col, row)
        val bmp = BitmapFactory.decodeByteArray(bytes, 0, bytes.size,
            BitmapFactory.Options().apply { inPreferredConfig = Bitmap.Config.ARGB_8888 }) ?: return null
        cache.put(key, bmp)
        return bmp
    }

    override fun decodeRegion(sRect: Rect, sampleSize: Int): Bitmap {
        val p = pack ?: throw IllegalStateException("decoder not initialised")
        // sampleSize is a power of two: level k is downscaled by 2^k
        var level = 0
        while ((1 shl (level + 1)) <= sampleSize && level + 1 < p.levels.size) level++
        val l = p.levels[level]
        val fx = l.width.toDouble() / p.width
        val fy = l.height.toDouble() / p.height
        val lx0 = sRect.left * fx
        val ly0 = sRect.top * fy
        val lx1 = sRect.right * fx
        val ly1 = sRect.bottom * fy
        val ow = max(1, ceil(sRect.width().toDouble() / sampleSize).toInt())
        val oh = max(1, ceil(sRect.height().toDouble() / sampleSize).toInt())
        val out = Bitmap.createBitmap(ow, oh, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(out)
        canvas.scale((ow / (lx1 - lx0)).toFloat(), (oh / (ly1 - ly0)).toFloat())
        canvas.translate(-lx0.toFloat(), -ly0.toFloat())
        val t = p.tileSize
        val c0 = max(0, floor(lx0 / t).toInt())
        val c1 = min(l.cols - 1, floor((lx1 - 1e-6) / t).toInt())
        val r0 = max(0, floor(ly0 / t).toInt())
        val r1 = min(l.rows - 1, floor((ly1 - 1e-6) / t).toInt())
        for (r in r0..r1) for (c in c0..c1) {
            val bmp = tile(p, level, c, r) ?: continue
            canvas.drawBitmap(bmp, (c * t).toFloat(), (r * t).toFloat(), paint)
        }
        return out
    }

    override fun isReady() = pack != null

    override fun recycle() {
        pack?.close()
        pack = null
        cache.evictAll()
    }
}
