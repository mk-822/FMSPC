package com.fmspc.player

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ServiceInfo
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioTrack
import android.net.Uri
import android.os.Binder
import android.os.Build
import android.os.IBinder
import android.support.v4.media.MediaMetadataCompat
import android.support.v4.media.session.MediaSessionCompat
import android.support.v4.media.session.PlaybackStateCompat
import android.util.Log
import androidx.core.app.NotificationCompat
import androidx.media.session.MediaButtonReceiver
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

data class PlayerUiState(
    val status: PlayStatus = PlayStatus.STOPPED,
    val folderName: String = "",
    val playlist: List<PlaylistItem> = emptyList(),
    val currentIndex: Int = -1,
    val title: String = "FMSPC Player",
    val subtitle: String = "Select a folder or SPC/MDX file",
    val errorText: String = "",
    val pcmMode: PcmMode = PcmMode.AUTO,
    val loopMode: LoopMode = LoopMode.DIRECTORY,
    val volume: Int = 100,
    val muted: Boolean = false,
    val isScanning: Boolean = false
)

class FmspcPlaybackService : Service() {

    inner class LocalBinder : Binder() {
        fun getService(): FmspcPlaybackService = this@FmspcPlaybackService
    }

    private val binder = LocalBinder()
    private val serviceScope = CoroutineScope(SupervisorJob() + Dispatchers.IO)

    private lateinit var repository: PlaylistRepository
    private lateinit var cache: ConversionCache
    private lateinit var audioManager: AudioManager
    private lateinit var mediaSession: MediaSessionCompat
    private var hasAudioFocus = false
    private var currentDurationMs: Long = 0L

    private val becomingNoisyReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (intent?.action == AudioManager.ACTION_AUDIO_BECOMING_NOISY) {
                if (_uiState.value.status == PlayStatus.PLAYING) {
                    pausePlayback()
                }
            }
        }
    }

    private val audioFocusChangeListener = AudioManager.OnAudioFocusChangeListener { change ->
        when (change) {
            AudioManager.AUDIOFOCUS_LOSS,
            AudioManager.AUDIOFOCUS_LOSS_TRANSIENT -> {
                hasAudioFocus = false
                if (_uiState.value.status == PlayStatus.PLAYING) {
                    pausePlayback()
                }
            }
            AudioManager.AUDIOFOCUS_GAIN -> {
                hasAudioFocus = true
            }
        }
    }

    private val audioFocusRequest: AudioFocusRequest by lazy {
        AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
            .setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                    .build()
            )
            .setOnAudioFocusChangeListener(audioFocusChangeListener)
            .build()
    }

    private val _uiState = MutableStateFlow(PlayerUiState())
    val uiState: StateFlow<PlayerUiState> = _uiState.asStateFlow()

    private val requestId = AtomicLong(0L)
    private val scanId = AtomicLong(0L)
    private val audioRunning = AtomicBoolean(false)
    private val isPaused = AtomicBoolean(false)
    private val isPlayingTrack = AtomicBoolean(false)

    private var audioThread: Thread? = null
    private var audioTrack: AudioTrack? = null
    private var loadJob: Job? = null

    override fun onCreate() {
        super.onCreate()
        repository = PlaylistRepository(applicationContext)
        cache = ConversionCache(applicationContext)
        audioManager = getSystemService(Context.AUDIO_SERVICE) as AudioManager
        initMediaSession()
        registerReceiver(
            becomingNoisyReceiver,
            IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY)
        )
        createNotificationChannel()
        startAudioThread()

        // Try restoring last opened folder if permission is still held
        repository.getLastFolderUri()?.let { uri ->
            val hasPerm = contentResolver.persistedUriPermissions.any {
                it.uri == uri && it.isReadPermission
            }
            if (hasPerm) {
                loadFolder(uri, autoPlayFirst = false)
            }
        }
    }

    override fun onBind(intent: Intent?): IBinder = binder

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent != null) {
            MediaButtonReceiver.handleIntent(mediaSession, intent)
        }
        when (intent?.action) {
            ACTION_TOGGLE_PAUSE -> togglePause()
            ACTION_NEXT -> playNext(wrap = true)
            ACTION_PREV -> playPrev()
            ACTION_STOP -> {
                stopPlayback()
                stopForeground(STOP_FOREGROUND_REMOVE)
                stopSelf()
            }
        }
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        requestId.incrementAndGet()
        loadJob?.cancel()
        audioRunning.set(false)
        audioThread?.interrupt()
        try {
            audioThread?.join(1000)
        } catch (_: InterruptedException) {
        }
        try {
            unregisterReceiver(becomingNoisyReceiver)
        } catch (_: Exception) {
        }
        if (::mediaSession.isInitialized) {
            mediaSession.isActive = false
            mediaSession.release()
        }
        releaseAudioTrack()
        abandonAudioFocus()
        NativeBridge.nativeClose()
        serviceScope.cancel()
        super.onDestroy()
    }

    fun loadFolder(treeUri: Uri, autoPlayFirst: Boolean = false) {
        val scan = scanId.incrementAndGet()
        serviceScope.launch {
            _uiState.update { it.copy(isScanning = true, errorText = "") }
            try {
                repository.saveLastFolderUri(treeUri)
                val folderName = repository.getFolderDisplayName(treeUri)
                val items = repository.scanFolderTree(treeUri)
                if (scanId.get() != scan) return@launch
                _uiState.update {
                    it.copy(
                        folderName = folderName,
                        playlist = items,
                        currentIndex = if (items.isEmpty()) -1 else it.currentIndex.coerceIn(-1, items.lastIndex),
                        isScanning = false,
                        subtitle = if (items.isEmpty()) {
                            "No .spc or .mdx files found in $folderName"
                        } else {
                            "${items.size} tracks in $folderName"
                        }
                    )
                }
                if (autoPlayFirst && items.isNotEmpty()) {
                    playIndex(0)
                }
            } catch (e: Exception) {
                if (scanId.get() != scan) return@launch
                _uiState.update {
                    it.copy(
                        isScanning = false,
                        errorText = e.message ?: "Failed to scan folder"
                    )
                }
            }
        }
    }

    fun openSingleFile(uri: Uri) {
        scanId.incrementAndGet()
        val item = repository.buildItemFromSingleUri(uri) ?: return
        _uiState.update {
            it.copy(
                isScanning = false,
                folderName = "Single File",
                playlist = listOf(item),
                currentIndex = 0
            )
        }
        playIndex(0)
    }

    fun playIndex(index: Int) {
        val list = _uiState.value.playlist
        if (index !in list.indices) return
        val selected = list[index]
        val pcmMode = _uiState.value.pcmMode
        val req = requestId.incrementAndGet()

        isPlayingTrack.set(false)
        isPaused.set(false)
        loadJob?.cancel()

        _uiState.update {
            it.copy(
                currentIndex = index,
                status = PlayStatus.CONVERTING,
                title = selected.stem,
                subtitle = if (selected.isArchive) "Opening RSN..." else if (selected.isSpc) "Converting SPC -> YM2151 MDX..." else "Loading MDX...",
                errorText = ""
            )
        }
        updateMediaMetadata(selected.stem, if (selected.isSpc) "Converting SPC..." else "Loading MDX...", 0L)
        updateMediaSessionState(PlaybackStateCompat.STATE_BUFFERING, 0L)
        startOrUpdateForeground()

        loadJob = serviceScope.launch {
            try {
                var item = selected
                val bytes = if (selected.isArchive || selected.memberIndex >= 0) {
                    val tracks = repository.openAlbum(selected.uri, selected.isArchive)
                    if (requestId.get() != req) return@launch
                    if (selected.isArchive) {
                        val folder = listOf(selected.relativeFolder, selected.displayName)
                            .filter(String::isNotEmpty).joinToString("/")
                        val members = tracks.mapIndexed { i, track ->
                            val name = track.name.replace('\\', '/')
                            selected.copy(displayName = name, stem = name.substringBeforeLast('.'),
                                memberIndex = i, relativeFolder = folder)
                        }
                        item = members.first()
                        val expanded = list.take(index) + members + list.drop(index + 1)
                        _uiState.update { state ->
                            if (state.playlist !== list || requestId.get() != req) state
                            else state.copy(playlist = expanded, title = item.stem,
                                folderName = if (list.size == 1) selected.displayName else state.folderName)
                        }
                        if (_uiState.value.playlist !== expanded) return@launch
                    }
                    tracks[item.memberIndex].bytes
                } else repository.readBytes(item.uri)
                if (requestId.get() != req) return@launch

                if (item.isSpc) {
                    val cached = cache.load(bytes, pcmMode)
                    if (cached != null) {
                        val loaded = NativeBridge.nativeLoadCachedParts(
                            cached.parts,
                            cached.partStartMs,
                            cached.pdx,
                            cached.rawTitleBytes,
                            cached.subtitle,
                            cached.totalDurationMs,
                            true
                        )
                        if (requestId.get() != req) return@launch
                        if (loaded) {
                            val title = NativeBridge.decodeRawTitle(cached.rawTitleBytes).ifEmpty { item.stem }
                            onTrackReady(title, "${cached.subtitle} (cached)", cached.totalDurationMs)
                            return@launch
                        }
                    }

                    val res = NativeBridge.nativeConvertAndLoadSpc(bytes, pcmMode.nativeValue, 180000)
                    if (requestId.get() != req) return@launch
                    if (!res.ok) {
                        onTrackError(res.errorMessage.ifEmpty { "Conversion failed" })
                        return@launch
                    }
                    cache.save(bytes, pcmMode, res)
                    val title = NativeBridge.decodeRawTitle(res.rawTitleBytes).ifEmpty { item.stem }
                    onTrackReady(title, res.subtitle, res.totalDurationMs)
                } else {
                    val pdxName = NativeBridge.nativeExtractPdxName(bytes)
                    val pdxBytes = if (!pdxName.isNullOrEmpty()) {
                        repository.tryReadSiblingPdx(item, pdxName)
                    } else {
                        null
                    }
                    if (requestId.get() != req) return@launch
                    val res = NativeBridge.nativeLoadMdx(bytes, pdxBytes)
                    if (requestId.get() != req) return@launch
                    if (!res.ok) {
                        onTrackError(res.errorMessage.ifEmpty { "Failed to load MDX" })
                        return@launch
                    }
                    val title = NativeBridge.decodeRawTitle(res.rawTitleBytes).ifEmpty { item.stem }
                    onTrackReady(title, res.subtitle, res.totalDurationMs)
                }
            } catch (e: Exception) {
                if (requestId.get() != req) return@launch
                onTrackError(e.message ?: "Failed to load file")
            }
        }
    }

    private fun onTrackReady(title: String, subtitle: String, durationMs: Long) {
        currentDurationMs = durationMs.coerceAtLeast(0L)
        requestAudioFocus()
        isPaused.set(false)
        isPlayingTrack.set(true)
        _uiState.update {
            it.copy(
                status = PlayStatus.PLAYING,
                title = title,
                subtitle = subtitle,
                errorText = ""
            )
        }
        updateMediaMetadata(title, subtitle, currentDurationMs)
        updateMediaSessionState(PlaybackStateCompat.STATE_PLAYING, 0L)
        startOrUpdateForeground()
    }

    private fun onTrackError(message: String) {
        isPlayingTrack.set(false)
        _uiState.update {
            it.copy(
                status = PlayStatus.ERROR,
                errorText = message,
                subtitle = "Error: $message"
            )
        }
        updateMediaSessionState(PlaybackStateCompat.STATE_ERROR, 0L)
        startOrUpdateForeground()
    }

    fun pausePlayback() {
        if (_uiState.value.status != PlayStatus.PLAYING) return
        isPaused.set(true)
        _uiState.update { it.copy(status = PlayStatus.PAUSED) }
        val pos = NativeBridge.readSnapshot().elapsedMs
        updateMediaSessionState(PlaybackStateCompat.STATE_PAUSED, pos)
        startOrUpdateForeground()
    }

    fun resumePlayback() {
        when (_uiState.value.status) {
            PlayStatus.PAUSED -> {
                requestAudioFocus()
                isPaused.set(false)
                _uiState.update { it.copy(status = PlayStatus.PLAYING) }
                val pos = NativeBridge.readSnapshot().elapsedMs
                updateMediaSessionState(PlaybackStateCompat.STATE_PLAYING, pos)
                startOrUpdateForeground()
            }
            PlayStatus.STOPPED, PlayStatus.ERROR -> {
                val idx = _uiState.value.currentIndex
                if (idx >= 0) {
                    playIndex(idx)
                } else if (_uiState.value.playlist.isNotEmpty()) {
                    playIndex(0)
                }
            }
            else -> Unit
        }
    }

    fun togglePause() {
        when (_uiState.value.status) {
            PlayStatus.PLAYING -> pausePlayback()
            PlayStatus.PAUSED, PlayStatus.STOPPED, PlayStatus.ERROR -> resumePlayback()
            else -> Unit
        }
    }

    fun stopPlayback() {
        requestId.incrementAndGet()
        loadJob?.cancel()
        isPlayingTrack.set(false)
        isPaused.set(false)
        NativeBridge.nativeClose()
        abandonAudioFocus()
        _uiState.update {
            it.copy(status = PlayStatus.STOPPED)
        }
        updateMediaSessionState(PlaybackStateCompat.STATE_STOPPED, 0L)
        updateNotificationOnly()
    }

    fun playNext(wrap: Boolean = true) {
        val state = _uiState.value
        val n = state.playlist.size
        if (n == 0) return
        val next = state.currentIndex + 1
        if (next < n) {
            playIndex(next)
        } else if (wrap) {
            playIndex(0)
        } else {
            stopPlayback()
        }
    }

    fun playPrev() {
        val state = _uiState.value
        val n = state.playlist.size
        if (n == 0) return
        val prev = if (state.currentIndex > 0) state.currentIndex - 1 else n - 1
        playIndex(prev)
    }

    fun seekToMs(targetMs: Long) {
        val st = _uiState.value.status
        if (st != PlayStatus.PLAYING && st != PlayStatus.PAUSED) return
        serviceScope.launch {
            NativeBridge.nativeSeekMs(targetMs)
            val state = if (_uiState.value.status == PlayStatus.PLAYING) {
                PlaybackStateCompat.STATE_PLAYING
            } else {
                PlaybackStateCompat.STATE_PAUSED
            }
            updateMediaSessionState(state, targetMs)
        }
    }

    fun cyclePcmMode() {
        val next = _uiState.value.pcmMode.next()
        _uiState.update { it.copy(pcmMode = next) }
        // Re-convert current SPC track if playing/paused
        val st = _uiState.value
        if (st.currentIndex in st.playlist.indices &&
            st.playlist[st.currentIndex].isSpc &&
            (st.status == PlayStatus.PLAYING || st.status == PlayStatus.PAUSED)
        ) {
            playIndex(st.currentIndex)
        }
    }

    fun cycleLoopMode() {
        val next = _uiState.value.loopMode.next()
        _uiState.update { it.copy(loopMode = next) }
    }

    fun setVolume(vol0to100: Int) {
        val v = vol0to100.coerceIn(0, 100)
        NativeBridge.nativeSetVolume(v)
        if (v > 0 && _uiState.value.muted) {
            NativeBridge.nativeSetMuted(false)
            _uiState.update { it.copy(volume = v, muted = false) }
        } else {
            _uiState.update { it.copy(volume = v) }
        }
    }

    fun toggleMute() {
        val next = !_uiState.value.muted
        NativeBridge.nativeSetMuted(next)
        _uiState.update { it.copy(muted = next) }
    }

    fun clearCache() {
        serviceScope.launch {
            cache.clearAll()
        }
    }

    private fun startAudioThread() {
        audioRunning.set(true)
        val thread = Thread({
            val framesPerChunk = 1024
            val pcmBuf = ShortArray(framesPerChunk * 2)

            val minBufBytes = AudioTrack.getMinBufferSize(
                SAMPLE_RATE,
                AudioFormat.CHANNEL_OUT_STEREO,
                AudioFormat.ENCODING_PCM_16BIT
            )
            val bufBytes = maxOf(minBufBytes, framesPerChunk * 4 * 4)

            val track = AudioTrack.Builder()
                .setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build()
                )
                .setAudioFormat(
                    AudioFormat.Builder()
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .setSampleRate(SAMPLE_RATE)
                        .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                        .build()
                )
                .setBufferSizeInBytes(bufBytes)
                .setTransferMode(AudioTrack.MODE_STREAM)
                .build()

            audioTrack = track
            track.play()

            while (audioRunning.get()) {
                if (!isPlayingTrack.get() || isPaused.get()) {
                    try {
                        Thread.sleep(20)
                    } catch (_: InterruptedException) {
                        break
                    }
                    continue
                }

                val status = NativeBridge.nativeRenderAudio(pcmBuf, framesPerChunk)
                if (status >= 0) {
                    track.write(pcmBuf, 0, framesPerChunk * 2)
                }
                if (status == 0) {
                    handleTrackFinished()
                } else if (status < 0) {
                    try {
                        Thread.sleep(20)
                    } catch (_: InterruptedException) {
                        break
                    }
                }
            }
        }, "FMSPC-AudioThread")
        thread.priority = Thread.MAX_PRIORITY
        thread.start()
        audioThread = thread
    }

    private fun handleTrackFinished() {
        if (!isPlayingTrack.get()) return
        when (_uiState.value.loopMode) {
            LoopMode.SINGLE -> {
                NativeBridge.nativeSeekMs(0L)
                updateMediaSessionState(PlaybackStateCompat.STATE_PLAYING, 0L)
            }
            LoopMode.DIRECTORY -> {
                isPlayingTrack.set(false)
                playNext(wrap = true)
            }
            LoopMode.OFF -> {
                isPlayingTrack.set(false)
                playNext(wrap = false)
            }
        }
    }

    private fun releaseAudioTrack() {
        audioTrack?.let { t ->
            try {
                t.pause()
                t.flush()
                t.release()
            } catch (_: Exception) {
            }
        }
        audioTrack = null
    }

    private fun requestAudioFocus() {
        if (hasAudioFocus) return
        val res = audioManager.requestAudioFocus(audioFocusRequest)
        hasAudioFocus = (res == AudioManager.AUDIOFOCUS_REQUEST_GRANTED)
        Log.i(TAG, "requestAudioFocus result=$res")
    }

    private fun abandonAudioFocus() {
        if (!hasAudioFocus) return
        audioManager.abandonAudioFocusRequest(audioFocusRequest)
        hasAudioFocus = false
    }

    private fun initMediaSession() {
        val mediaButtonIntent = Intent(Intent.ACTION_MEDIA_BUTTON).apply {
            setClass(applicationContext, MediaButtonReceiver::class.java)
        }
        val mediaButtonPi = PendingIntent.getBroadcast(
            applicationContext,
            0,
            mediaButtonIntent,
            PendingIntent.FLAG_IMMUTABLE
        )

        mediaSession = MediaSessionCompat(this, "FMSPCMediaSession", null, mediaButtonPi).apply {
            setCallback(object : MediaSessionCompat.Callback() {
                override fun onPlay() {
                    Log.i(TAG, "MediaSession onPlay")
                    resumePlayback()
                }

                override fun onPause() {
                    Log.i(TAG, "MediaSession onPause")
                    pausePlayback()
                }

                override fun onStop() {
                    Log.i(TAG, "MediaSession onStop")
                    stopPlayback()
                }

                override fun onSkipToNext() {
                    Log.i(TAG, "MediaSession onSkipToNext")
                    playNext(wrap = true)
                }

                override fun onSkipToPrevious() {
                    Log.i(TAG, "MediaSession onSkipToPrevious")
                    playPrev()
                }

                override fun onSeekTo(pos: Long) {
                    Log.i(TAG, "MediaSession onSeekTo: $pos")
                    seekToMs(pos)
                }
            })
            isActive = true
        }
        updateMediaSessionState(PlaybackStateCompat.STATE_STOPPED, 0L)
    }

    private fun updateMediaMetadata(title: String, subtitle: String, durationMs: Long) {
        if (!::mediaSession.isInitialized) return
        val builder = MediaMetadataCompat.Builder()
            .putString(MediaMetadataCompat.METADATA_KEY_TITLE, title)
            .putString(MediaMetadataCompat.METADATA_KEY_ARTIST, subtitle)
            .putString(MediaMetadataCompat.METADATA_KEY_ALBUM, _uiState.value.folderName.ifEmpty { "FMSPC" })
        if (durationMs > 0L) {
            builder.putLong(MediaMetadataCompat.METADATA_KEY_DURATION, durationMs)
        }
        mediaSession.setMetadata(builder.build())
    }

    private fun updateMediaSessionState(state: Int, positionMs: Long) {
        if (!::mediaSession.isInitialized) return
        val actions = PlaybackStateCompat.ACTION_PLAY or
            PlaybackStateCompat.ACTION_PAUSE or
            PlaybackStateCompat.ACTION_PLAY_PAUSE or
            PlaybackStateCompat.ACTION_STOP or
            PlaybackStateCompat.ACTION_SKIP_TO_NEXT or
            PlaybackStateCompat.ACTION_SKIP_TO_PREVIOUS or
            PlaybackStateCompat.ACTION_SEEK_TO

        val speed = if (state == PlaybackStateCompat.STATE_PLAYING) 1.0f else 0.0f
        val playbackState = PlaybackStateCompat.Builder()
            .setActions(actions)
            .setState(state, positionMs.coerceAtLeast(0L), speed)
            .build()
        mediaSession.setPlaybackState(playbackState)
    }

    private fun createNotificationChannel() {
        val channel = NotificationChannel(
            CHANNEL_ID,
            "FMSPC Playback",
            NotificationManager.IMPORTANCE_LOW
        ).apply {
            description = "FMSPC YM2151 background playback controls"
            setShowBadge(false)
        }
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(channel)
    }

    private fun buildNotification(): Notification {
        val state = _uiState.value
        val openIntent = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP
        }
        val contentPi = PendingIntent.getActivity(
            this, 0, openIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )

        fun actionPi(action: String, code: Int): PendingIntent {
            val i = Intent(this, FmspcPlaybackService::class.java).setAction(action)
            return PendingIntent.getService(
                this, code, i,
                PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
            )
        }

        val isPlaying = state.status == PlayStatus.PLAYING
        return NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(android.R.drawable.ic_media_play)
            .setContentTitle(state.title)
            .setContentText(state.subtitle)
            .setContentIntent(contentPi)
            .setOngoing(isPlaying || state.status == PlayStatus.CONVERTING)
            .setOnlyAlertOnce(true)
            .addAction(android.R.drawable.ic_media_previous, "Prev", actionPi(ACTION_PREV, 1))
            .addAction(
                if (isPlaying) android.R.drawable.ic_media_pause else android.R.drawable.ic_media_play,
                if (isPlaying) "Pause" else "Play",
                actionPi(ACTION_TOGGLE_PAUSE, 2)
            )
            .addAction(android.R.drawable.ic_media_next, "Next", actionPi(ACTION_NEXT, 3))
            .addAction(android.R.drawable.ic_menu_close_clear_cancel, "Stop", actionPi(ACTION_STOP, 4))
            .setStyle(
                androidx.media.app.NotificationCompat.MediaStyle()
                    .setMediaSession(mediaSession.sessionToken)
                    .setShowActionsInCompactView(0, 1, 2)
            )
            .build()
    }

    private fun startOrUpdateForeground() {
        val notification = buildNotification()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(
                NOTIFICATION_ID,
                notification,
                ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK
            )
        } else {
            startForeground(NOTIFICATION_ID, notification)
        }
    }

    private fun updateNotificationOnly() {
        val nm = getSystemService(NotificationManager::class.java)
        nm.notify(NOTIFICATION_ID, buildNotification())
    }

    companion object {
        private const val TAG = "FMSPCService"
        private const val SAMPLE_RATE = 44100
        private const val CHANNEL_ID = "fmspc_playback"
        private const val NOTIFICATION_ID = 1001

        const val ACTION_TOGGLE_PAUSE = "com.fmspc.player.ACTION_TOGGLE_PAUSE"
        const val ACTION_NEXT = "com.fmspc.player.ACTION_NEXT"
        const val ACTION_PREV = "com.fmspc.player.ACTION_PREV"
        const val ACTION_STOP = "com.fmspc.player.ACTION_STOP"
    }
}
