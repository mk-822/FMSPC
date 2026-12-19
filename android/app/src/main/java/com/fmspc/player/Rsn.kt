package com.fmspc.player

import java.nio.ByteBuffer
import me.zhanghai.android.libarchive.Archive
import me.zhanghai.android.libarchive.ArchiveEntry

internal class RsnTrack(val name: String, val bytes: ByteArray)

internal object Rsn {
    const val MAX_BYTES = 32 * 1024 * 1024
    private val signature = "SNES-SPC700 Sound File".toByteArray()

    fun decode(bytes: ByteArray): List<RsnTrack> {
        require(bytes.size in 8..MAX_BYTES && bytes.copyOf(6).contentEquals("Rar!\u001a\u0007".toByteArray())) {
            "Invalid RSN signature"
        }
        val tracks = if (bytes[6].toInt() == 0) {
            val entries = ArrayList<ByteArray>()
            NativeBridge.nativeReadRsn(bytes, entries)
            entries.chunked(2).map { RsnTrack(it[0].decodeToString(), it[1]) }
        } else {
            decodeRar5(bytes)
        }
        require(tracks.isNotEmpty()) { "No SPC files in RSN" }
        for (track in tracks) {
            require(track.bytes.copyOf(signature.size).contentEquals(signature)) { "Invalid SPC in RSN" }
        }
        return tracks.sortedBy { it.name.lowercase() }
    }

    private fun decodeRar5(bytes: ByteArray): List<RsnTrack> {
        val tracks = mutableListOf<RsnTrack>()
        val input = ByteBuffer.allocateDirect(bytes.size)
        input.put(bytes).flip()
        val reader = Archive.readNew()
        try {
            Archive.readSupportFormatRar5(reader)
            Archive.readOpenMemory(reader, input)
            var total = 0L
            while (true) {
                val entry = Archive.readNextHeader(reader)
                if (entry == 0L) break
                val name = ArchiveEntry.pathnameUtf8(entry)
                    ?: ArchiveEntry.pathname(entry)?.decodeToString() ?: continue
                val size = ArchiveEntry.size(entry)
                require(size in 0L..MAX_BYTES.toLong() && total + size <= MAX_BYTES) { "RSN too large" }
                total += size
                if (!name.endsWith(".spc", ignoreCase = true)) continue
                require(size in 0x10180L..16777216L) { "Invalid SPC size" }
                val buffer = ByteBuffer.allocate(size.toInt())
                while (buffer.hasRemaining()) {
                    val offset = buffer.position()
                    Archive.readData(reader, buffer)
                    check(buffer.position() > offset) { "Incomplete SPC in RSN" }
                }
                tracks.add(RsnTrack(name, buffer.array()))
            }
        } finally {
            Archive.readFree(reader)
        }
        return tracks
    }
}
