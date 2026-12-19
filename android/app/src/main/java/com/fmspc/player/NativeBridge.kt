package com.fmspc.player

import java.nio.ByteBuffer
import java.nio.charset.Charset
import java.nio.charset.CodingErrorAction

enum class PcmMode(val nativeValue: Int, val label: String) {
    AUTO(0, "PCM:AUTO"),
    DRUMS(1, "PCM:DRUM"),
    OFF(2, "FM-ONLY");

    fun next(): PcmMode = when (this) {
        AUTO -> DRUMS
        DRUMS -> OFF
        OFF -> AUTO
    }
}

enum class LoopMode(val label: String) {
    OFF("LOOP:OFF"),
    DIRECTORY("LOOP:DIR"),
    SINGLE("LOOP:1");

    fun next(): LoopMode = when (this) {
        OFF -> DIRECTORY
        DIRECTORY -> SINGLE
        SINGLE -> OFF
    }
}

enum class PlayStatus {
    STOPPED,
    CONVERTING,
    PLAYING,
    PAUSED,
    ERROR
}

class NativeLoadResult(
    val ok: Boolean,
    val errorMessage: String,
    val rawTitleBytes: ByteArray?,
    val subtitle: String,
    val totalDurationMs: Long,
    val parts: Array<ByteArray>?,
    val partStartMs: LongArray?,
    val pdx: ByteArray?
)

class VisualSnapshot(
    val elapsedMs: Long = 0L,
    val totalDurationMs: Long = 0L,
    val partIndex: Int = 0,
    val partCount: Int = 1,
    val tempo: Int = 235,
    val tracks: Int = 9,
    val isPcm8: Boolean = false,
    val hasPdx: Boolean = false,
    val loopCount: Int = 0,
    val keyOn: IntArray = IntArray(16),
    val note: IntArray = IntArray(16) { -1 },
    val meter: FloatArray = FloatArray(16),
    val meterPeak: FloatArray = FloatArray(16),
    val spectrum: FloatArray = FloatArray(32),
    val specPeak: FloatArray = FloatArray(32),
    val waveL: FloatArray = FloatArray(256),
    val waveR: FloatArray = FloatArray(256)
)

object NativeBridge {
    init {
        System.loadLibrary("fmspc_android")
    }

    external fun nativeReadRsn(input: ByteArray, entries: ArrayList<ByteArray>)

    external fun nativeConvertAndLoadSpc(
        spcBytes: ByteArray,
        pcmMode: Int,
        defaultDurationMs: Int
    ): NativeLoadResult

    external fun nativeLoadCachedParts(
        parts: Array<ByteArray>,
        partStartMs: LongArray,
        pdx: ByteArray?,
        rawTitle: ByteArray?,
        subtitle: String,
        totalDurationMs: Long,
        isSpc: Boolean
    ): Boolean

    external fun nativeLoadMdx(
        mdxBytes: ByteArray,
        pdxBytes: ByteArray?
    ): NativeLoadResult

    external fun nativeExtractPdxName(mdxBytes: ByteArray): String?

    external fun nativeReadSpcTitleRaw(spcBytes: ByteArray): ByteArray?

    external fun nativeRenderAudio(outPcm: ShortArray, frames: Int): Int

    external fun nativeSeekMs(targetMs: Long): Boolean

    external fun nativeSetVolume(vol0to100: Int)

    external fun nativeSetMuted(muted: Boolean)

    external fun nativeClose()

    external fun nativeFillSnapshot(
        longs: LongArray,
        ints: IntArray,
        keyOn: IntArray,
        note: IntArray,
        meter: FloatArray,
        meterPeak: FloatArray,
        spectrum: FloatArray,
        specPeak: FloatArray,
        waveL: FloatArray,
        waveR: FloatArray
    )

    fun readSnapshot(): VisualSnapshot {
        val longs = LongArray(2)
        val ints = IntArray(7)
        val keyOn = IntArray(16)
        val note = IntArray(16)
        val meter = FloatArray(16)
        val meterPeak = FloatArray(16)
        val spectrum = FloatArray(32)
        val specPeak = FloatArray(32)
        val waveL = FloatArray(256)
        val waveR = FloatArray(256)

        nativeFillSnapshot(
            longs, ints, keyOn, note, meter, meterPeak,
            spectrum, specPeak, waveL, waveR
        )

        return VisualSnapshot(
            elapsedMs = longs[0],
            totalDurationMs = longs[1],
            partIndex = ints[0],
            partCount = ints[1].coerceAtLeast(1),
            tempo = ints[2],
            tracks = ints[3],
            isPcm8 = ints[4] != 0,
            hasPdx = ints[5] != 0,
            loopCount = ints[6],
            keyOn = keyOn,
            note = note,
            meter = meter,
            meterPeak = meterPeak,
            spectrum = spectrum,
            specPeak = specPeak,
            waveL = waveL,
            waveR = waveR
        )
    }

    fun decodeRawTitle(bytes: ByteArray?): String {
        if (bytes == null || bytes.isEmpty()) return ""
        // 1) Try strict UTF-8
        try {
            val decoder = Charsets.UTF_8.newDecoder()
                .onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT)
            val decoded = decoder.decode(ByteBuffer.wrap(bytes)).toString().trim()
            if (decoded.isNotEmpty()) return decoded
        } catch (_: Exception) {
        }
        // 2) Fallback to Shift-JIS (MS932) for classic X68000 MDX / Japanese SPC tags
        return try {
            val sjis = Charset.forName("MS932")
            String(bytes, sjis).trim()
        } catch (_: Exception) {
            String(bytes, Charsets.ISO_8859_1).trim()
        }
    }
}
