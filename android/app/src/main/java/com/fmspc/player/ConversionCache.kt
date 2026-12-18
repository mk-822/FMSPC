package com.fmspc.player

import android.content.Context
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.File
import java.security.MessageDigest

data class CachedConversion(
    val rawTitleBytes: ByteArray?,
    val subtitle: String,
    val totalDurationMs: Long,
    val parts: Array<ByteArray>,
    val partStartMs: LongArray,
    val pdx: ByteArray?
)

class ConversionCache(context: Context) {
    private val cacheDir = File(context.cacheDir, "fmspc_v1").apply { mkdirs() }

    private fun keyFor(spcBytes: ByteArray, pcmMode: PcmMode): String {
        val md = MessageDigest.getInstance("SHA-256")
        // Invalidate cached tracks when shared pitch and timbre detection changes.
        md.update("opm-fit-1.10.0".toByteArray())
        md.update(spcBytes)
        md.update(pcmMode.nativeValue.toByte())
        return md.digest().joinToString("") { "%02x".format(it) }.take(32)
    }

    fun load(spcBytes: ByteArray, pcmMode: PcmMode): CachedConversion? {
        val file = File(cacheDir, "${keyFor(spcBytes, pcmMode)}.bin")
        if (!file.isFile) return null
        return try {
            DataInputStream(file.inputStream().buffered()).use { dis ->
                val magic = dis.readInt()
                if (magic != MAGIC) return null
                val totalDurationMs = dis.readLong()
                val titleLen = dis.readInt()
                val rawTitle = if (titleLen > 0) ByteArray(titleLen).also { dis.readFully(it) } else null
                val subtitle = dis.readUTF()
                val partCount = dis.readInt()
                if (partCount <= 0 || partCount > 256) return null
                val parts = Array(partCount) { ByteArray(0) }
                val starts = LongArray(partCount)
                for (i in 0 until partCount) {
                    starts[i] = dis.readLong()
                    val plen = dis.readInt()
                    val buf = ByteArray(plen)
                    if (plen > 0) dis.readFully(buf)
                    parts[i] = buf
                }
                val pdxLen = dis.readInt()
                val pdx = if (pdxLen > 0) ByteArray(pdxLen).also { dis.readFully(it) } else null
                CachedConversion(rawTitle, subtitle, totalDurationMs, parts, starts, pdx)
            }
        } catch (_: Exception) {
            file.delete()
            null
        }
    }

    fun save(spcBytes: ByteArray, pcmMode: PcmMode, result: NativeLoadResult) {
        val parts = result.parts ?: return
        val starts = result.partStartMs ?: return
        if (parts.isEmpty() || parts.size != starts.size) return

        val file = File(cacheDir, "${keyFor(spcBytes, pcmMode)}.bin")
        val tmp = File(cacheDir, "${file.name}.tmp")
        try {
            DataOutputStream(tmp.outputStream().buffered()).use { dos ->
                dos.writeInt(MAGIC)
                dos.writeLong(result.totalDurationMs)
                val title = result.rawTitleBytes
                if (title != null && title.isNotEmpty()) {
                    dos.writeInt(title.size)
                    dos.write(title)
                } else {
                    dos.writeInt(0)
                }
                dos.writeUTF(result.subtitle)
                dos.writeInt(parts.size)
                for (i in parts.indices) {
                    dos.writeLong(starts[i])
                    dos.writeInt(parts[i].size)
                    if (parts[i].isNotEmpty()) dos.write(parts[i])
                }
                val pdx = result.pdx
                if (pdx != null && pdx.isNotEmpty()) {
                    dos.writeInt(pdx.size)
                    dos.write(pdx)
                } else {
                    dos.writeInt(0)
                }
            }
            if (file.exists()) file.delete()
            tmp.renameTo(file)
            trimIfNeeded()
        } catch (_: Exception) {
            tmp.delete()
        }
    }

    fun clearAll() {
        cacheDir.listFiles()?.forEach { it.delete() }
    }

    private fun trimIfNeeded() {
        val files = cacheDir.listFiles()?.filter { it.isFile } ?: return
        val maxBytes = 64L * 1024L * 1024L // 64 MB cap
        var total = files.sumOf { it.length() }
        if (total <= maxBytes) return
        for (f in files.sortedBy { it.lastModified() }) {
            if (total <= maxBytes * 3 / 4) break
            total -= f.length()
            f.delete()
        }
    }

    companion object {
        private const val MAGIC = 0x464D5331 // "FMS1"
    }
}
