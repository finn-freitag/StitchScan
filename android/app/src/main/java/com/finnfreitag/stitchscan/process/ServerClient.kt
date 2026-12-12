package com.finnfreitag.stitchscan.process

import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL

class ServerException(val code: Int, message: String) : IOException(message)

/** Client for the StitchScan server API (see server/app.py). */
class ServerClient(baseUrl: String, private val token: String) {
    private val base = baseUrl.trim().trimEnd('/').let { if (it.startsWith("http")) it else "https://$it" }

    private fun open(method: String, path: String, timeoutMs: Int = 30_000): HttpURLConnection {
        val c = URL(base + path).openConnection() as HttpURLConnection
        c.requestMethod = method
        c.connectTimeout = minOf(timeoutMs, 15_000)
        c.readTimeout = timeoutMs
        if (token.isNotBlank()) c.setRequestProperty("Authorization", "Bearer $token")
        return c
    }

    private fun readJson(c: HttpURLConnection): JSONObject {
        val code = c.responseCode
        val stream = if (code in 200..299) c.inputStream else c.errorStream
        val text = stream?.bufferedReader()?.use { it.readText() } ?: ""
        c.disconnect()
        if (code !in 200..299) {
            val msg = runCatching { JSONObject(text).optString("error") }.getOrNull().orEmpty()
            throw ServerException(code, when (code) {
                401 -> "The server rejected the access token."
                404 -> "Not found on the server."
                413 -> "The server rejected a photo as too large."
                else -> "Server error $code${if (msg.isNotBlank()) ": $msg" else ""}"
            })
        }
        return if (text.isBlank()) JSONObject() else JSONObject(text)
    }

    private fun json(method: String, path: String, body: JSONObject? = null, timeoutMs: Int = 30_000): JSONObject {
        val c = open(method, path, timeoutMs)
        if (body != null) {
            c.doOutput = true
            c.setRequestProperty("Content-Type", "application/json")
            c.outputStream.use { it.write(body.toString().toByteArray()) }
        }
        return readJson(c)
    }

    fun info(timeoutMs: Int = 5_000) = json("GET", "/api/info", timeoutMs = timeoutMs)
    fun createJob(manifest: JSONObject) = json("POST", "/api/jobs", manifest)
    fun start(id: String) = json("POST", "/api/jobs/$id/start")
    fun status(id: String) = json("GET", "/api/jobs/$id")
    fun rerender(id: String, opts: JSONObject) = json("POST", "/api/jobs/$id/render", opts)
    fun delete(id: String) = runCatching { json("DELETE", "/api/jobs/$id") }

    fun upload(id: String, name: String, file: File, onBytes: (Long) -> Unit = {}) {
        var attempt = 0
        while (true) {
            try {
                val c = open("PUT", "/api/jobs/$id/images/$name", 120_000)
                c.doOutput = true
                c.setRequestProperty("Content-Type", "image/jpeg")
                c.setFixedLengthStreamingMode(file.length())
                c.outputStream.use { out ->
                    file.inputStream().use { inp ->
                        val buf = ByteArray(64 * 1024)
                        var sent = 0L
                        while (true) {
                            val n = inp.read(buf)
                            if (n < 0) break
                            out.write(buf, 0, n)
                            sent += n
                            onBytes(sent)
                        }
                    }
                }
                readJson(c)
                return
            } catch (e: ServerException) {
                throw e
            } catch (e: IOException) {
                if (++attempt >= 4) throw e
                Thread.sleep(1500L * attempt)
            }
        }
    }

    fun download(path: String, dest: File) {
        val c = open("GET", path, 300_000)
        if (c.responseCode !in 200..299) {
            readJson(c)
            return
        }
        val tmp = File(dest.parentFile, dest.name + ".part")
        c.inputStream.use { inp -> tmp.outputStream().use { inp.copyTo(it, 256 * 1024) } }
        c.disconnect()
        if (!tmp.renameTo(dest)) throw IOException("cannot write ${dest.name}")
    }
}
