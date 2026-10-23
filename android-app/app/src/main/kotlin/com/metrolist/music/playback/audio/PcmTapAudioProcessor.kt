/**
 * Metrolist Project (C) 2026
 * Licensed under GPL-3.0 | See git history for contributors
 */

package com.metrolist.music.playback.audio

import androidx.media3.common.C
import androidx.media3.common.audio.AudioProcessor
import androidx.media3.common.audio.BaseAudioProcessor
import androidx.media3.common.util.UnstableApi
import java.nio.ByteBuffer

/** Where the tapped PCM goes. The Cardputer hub sets these while a Cardputer is listening. */
object CardputerAudioBus {
    @Volatile
    var onPcm: ((bytes: ByteArray, sampleRate: Int, channels: Int) -> Unit)? = null

    @Volatile
    var onFlush: (() -> Unit)? = null
}

/**
 * Pass-through processor: the phone plays exactly as before, and a copy of the decoded
 * 16-bit PCM is handed to the Cardputer hub (only when a Cardputer is connected).
 */
@UnstableApi
class PcmTapAudioProcessor : BaseAudioProcessor() {
    private var sampleRate = 0
    private var channelCount = 0

    override fun onConfigure(inputAudioFormat: AudioProcessor.AudioFormat): AudioProcessor.AudioFormat {
        if (inputAudioFormat.encoding != C.ENCODING_PCM_16BIT) {
            throw AudioProcessor.UnhandledAudioFormatException(inputAudioFormat)
        }
        sampleRate = inputAudioFormat.sampleRate
        channelCount = inputAudioFormat.channelCount
        return inputAudioFormat
    }

    override fun queueInput(inputBuffer: ByteBuffer) {
        if (!inputBuffer.hasRemaining()) return
        val tap = CardputerAudioBus.onPcm
        if (tap != null) {
            val copy = ByteArray(inputBuffer.remaining())
            inputBuffer.duplicate().get(copy)
            tap(copy, sampleRate, channelCount)
        }
        replaceOutputBuffer(inputBuffer.remaining()).apply {
            put(inputBuffer)
            flip()
        }
    }

    override fun onFlush(streamMetadata: AudioProcessor.StreamMetadata) {
        CardputerAudioBus.onFlush?.invoke()
    }

    override fun onReset() {
        sampleRate = 0
        channelCount = 0
    }
}
