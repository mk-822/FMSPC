package com.fmspc.player

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.VolumeOff
import androidx.compose.material.icons.automirrored.filled.VolumeUp
import androidx.compose.material.icons.filled.AudioFile
import androidx.compose.material.icons.filled.Clear
import androidx.compose.material.icons.filled.DeleteSweep
import androidx.compose.material.icons.filled.FolderOpen
import androidx.compose.material.icons.filled.Pause
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.filled.SkipNext
import androidx.compose.material.icons.filled.SkipPrevious
import androidx.compose.material.icons.filled.Stop
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilterChip
import androidx.compose.material3.FilterChipDefaults
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.delay

private val BgDark = Color(0xFF0B0F17)
private val PanelBg = Color(0xFF131B2B)
private val PanelBorder = Color(0xFF1F2D45)
private val AccentCyan = Color(0xFF00E5FF)
private val AccentAmber = Color(0xFFFFB300)
private val AccentGreen = Color(0xFF00E676)
private val TextPrimary = Color(0xFFEAF2FF)
private val TextSecondary = Color(0xFF8CA0C2)

@Composable
fun PlayerScreen(
    uiState: PlayerUiState,
    onPickFolder: () -> Unit,
    onPickFile: () -> Unit,
    onPlayIndex: (Int) -> Unit,
    onTogglePause: () -> Unit,
    onStop: () -> Unit,
    onNext: () -> Unit,
    onPrev: () -> Unit,
    onSeekMs: (Long) -> Unit,
    onCyclePcmMode: () -> Unit,
    onCycleLoopMode: () -> Unit,
    onToggleMute: () -> Unit,
    onClearCache: () -> Unit
) {
    var snapshot by remember { mutableStateOf(VisualSnapshot()) }
    var searchQuery by remember { mutableStateOf("") }
    var isDraggingSeek by remember { mutableStateOf(false) }
    var dragSeekFraction by remember { mutableFloatStateOf(0f) }

    // Poll native visualizer snapshot at ~30 FPS while playing/paused
    LaunchedEffect(uiState.status) {
        if (uiState.status == PlayStatus.PLAYING || uiState.status == PlayStatus.PAUSED) {
            while (true) {
                snapshot = NativeBridge.readSnapshot()
                delay(33L)
            }
        } else {
            snapshot = VisualSnapshot()
        }
    }

    val filteredPlaylist = remember(uiState.playlist, searchQuery) {
        if (searchQuery.isBlank()) {
            uiState.playlist.mapIndexed { idx, item -> idx to item }
        } else {
            val q = searchQuery.trim().lowercase()
            uiState.playlist.mapIndexedNotNull { idx, item ->
                if (item.displayName.lowercase().contains(q) ||
                    item.relativeFolder.lowercase().contains(q)
                ) {
                    idx to item
                } else {
                    null
                }
            }
        }
    }

    Scaffold(
        containerColor = BgDark,
        topBar = {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .background(PanelBg)
                    .statusBarsPadding()
                    .padding(horizontal = 12.dp, vertical = 8.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = "FMSPC",
                        color = AccentCyan,
                        fontSize = 18.sp,
                        fontWeight = FontWeight.Bold,
                        fontFamily = FontFamily.Monospace
                    )
                    Text(
                        text = uiState.folderName.ifEmpty { "YM2151 Jukebox" },
                        color = TextSecondary,
                        fontSize = 11.sp,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                }
                IconButton(onClick = onPickFolder) {
                    Icon(
                        imageVector = Icons.Default.FolderOpen,
                        contentDescription = "Open Folder",
                        tint = AccentCyan
                    )
                }
                IconButton(onClick = onPickFile) {
                    Icon(
                        imageVector = Icons.Default.AudioFile,
                        contentDescription = "Open Single File",
                        tint = TextPrimary
                    )
                }
                IconButton(onClick = onClearCache) {
                    Icon(
                        imageVector = Icons.Default.DeleteSweep,
                        contentDescription = "Clear Cache",
                        tint = TextSecondary
                    )
                }
            }
        }
    ) { innerPadding ->
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(innerPadding)
                .padding(horizontal = 12.dp, vertical = 8.dp)
        ) {
            // Visualizer Card
            VisualizerPanel(
                snapshot = snapshot,
                isConverting = uiState.status == PlayStatus.CONVERTING
            )

            Spacer(modifier = Modifier.height(10.dp))

            // Track Info
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = uiState.title,
                        color = TextPrimary,
                        fontSize = 16.sp,
                        fontWeight = FontWeight.SemiBold,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                    Text(
                        text = uiState.subtitle,
                        color = if (uiState.status == PlayStatus.ERROR) Color(0xFFFF6B6B) else TextSecondary,
                        fontSize = 12.sp,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                }
                if (snapshot.partCount > 1) {
                    Text(
                        text = "P${snapshot.partIndex + 1}/${snapshot.partCount}",
                        color = AccentAmber,
                        fontSize = 11.sp,
                        fontFamily = FontFamily.Monospace,
                        modifier = Modifier.padding(start = 8.dp)
                    )
                }
            }

            // Seek Bar
            val totalMs = snapshot.totalDurationMs.coerceAtLeast(1L)
            val currentFraction = if (isDraggingSeek) {
                dragSeekFraction
            } else {
                (snapshot.elapsedMs.toFloat() / totalMs.toFloat()).coerceIn(0f, 1f)
            }
            val displayedMs = if (isDraggingSeek) {
                (dragSeekFraction * totalMs).toLong()
            } else {
                snapshot.elapsedMs
            }

            Slider(
                value = currentFraction,
                onValueChange = {
                    isDraggingSeek = true
                    dragSeekFraction = it
                },
                onValueChangeFinished = {
                    val target = (dragSeekFraction * totalMs).toLong()
                    isDraggingSeek = false
                    onSeekMs(target)
                },
                enabled = uiState.status == PlayStatus.PLAYING || uiState.status == PlayStatus.PAUSED,
                colors = SliderDefaults.colors(
                    thumbColor = AccentCyan,
                    activeTrackColor = AccentCyan,
                    inactiveTrackColor = PanelBorder
                ),
                modifier = Modifier.fillMaxWidth()
            )

            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 4.dp),
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text(
                    text = formatTimeMs(displayedMs),
                    color = TextSecondary,
                    fontSize = 11.sp,
                    fontFamily = FontFamily.Monospace
                )
                Text(
                    text = if (snapshot.totalDurationMs > 0) formatTimeMs(snapshot.totalDurationMs) else "--:--",
                    color = TextSecondary,
                    fontSize = 11.sp,
                    fontFamily = FontFamily.Monospace
                )
            }

            // Transport Controls
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(vertical = 4.dp),
                horizontalArrangement = Arrangement.SpaceEvenly,
                verticalAlignment = Alignment.CenterVertically
            ) {
                IconButton(onClick = onPrev) {
                    Icon(Icons.Default.SkipPrevious, contentDescription = "Previous", tint = TextPrimary)
                }
                Box(
                    modifier = Modifier
                        .size(52.dp)
                        .clip(CircleShape)
                        .background(AccentCyan)
                        .clickable { onTogglePause() },
                    contentAlignment = Alignment.Center
                ) {
                    if (uiState.status == PlayStatus.CONVERTING) {
                        CircularProgressIndicator(
                            color = BgDark,
                            strokeWidth = 3.dp,
                            modifier = Modifier.size(26.dp)
                        )
                    } else {
                        Icon(
                            imageVector = if (uiState.status == PlayStatus.PLAYING) {
                                Icons.Default.Pause
                            } else {
                                Icons.Default.PlayArrow
                            },
                            contentDescription = "Play/Pause",
                            tint = BgDark,
                            modifier = Modifier.size(30.dp)
                        )
                    }
                }
                IconButton(onClick = onNext) {
                    Icon(Icons.Default.SkipNext, contentDescription = "Next", tint = TextPrimary)
                }
                IconButton(onClick = onStop) {
                    Icon(Icons.Default.Stop, contentDescription = "Stop", tint = TextSecondary)
                }
                IconButton(onClick = onToggleMute) {
                    Icon(
                        imageVector = if (uiState.muted) Icons.AutoMirrored.Filled.VolumeOff else Icons.AutoMirrored.Filled.VolumeUp,
                        contentDescription = "Mute",
                        tint = if (uiState.muted) AccentAmber else TextSecondary
                    )
                }
            }

            // Mode Chips
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                FilterChip(
                    selected = uiState.pcmMode != PcmMode.OFF,
                    onClick = onCyclePcmMode,
                    label = {
                        Text(
                            text = uiState.pcmMode.label,
                            fontFamily = FontFamily.Monospace,
                            fontSize = 11.sp
                        )
                    },
                    colors = FilterChipDefaults.filterChipColors(
                        selectedContainerColor = Color(0xFF16324A),
                        selectedLabelColor = AccentCyan,
                        containerColor = PanelBg,
                        labelColor = TextSecondary
                    )
                )
                FilterChip(
                    selected = uiState.loopMode != LoopMode.OFF,
                    onClick = onCycleLoopMode,
                    label = {
                        Text(
                            text = uiState.loopMode.label,
                            fontFamily = FontFamily.Monospace,
                            fontSize = 11.sp
                        )
                    },
                    colors = FilterChipDefaults.filterChipColors(
                        selectedContainerColor = Color(0xFF2B2614),
                        selectedLabelColor = AccentAmber,
                        containerColor = PanelBg,
                        labelColor = TextSecondary
                    )
                )
                Spacer(modifier = Modifier.weight(1f))
                Text(
                    text = "${filteredPlaylist.size} tracks",
                    color = TextSecondary,
                    fontSize = 11.sp,
                    fontFamily = FontFamily.Monospace
                )
            }

            Spacer(modifier = Modifier.height(6.dp))

            // Search box
            if (uiState.playlist.size > 5) {
                OutlinedTextField(
                    value = searchQuery,
                    onValueChange = { searchQuery = it },
                    placeholder = { Text("Filter tracks...", fontSize = 13.sp, color = TextSecondary) },
                    leadingIcon = {
                        Icon(Icons.Default.Search, contentDescription = null, tint = TextSecondary, modifier = Modifier.size(18.dp))
                    },
                    trailingIcon = {
                        if (searchQuery.isNotEmpty()) {
                            IconButton(onClick = { searchQuery = "" }) {
                                Icon(Icons.Default.Clear, contentDescription = "Clear", tint = TextSecondary, modifier = Modifier.size(18.dp))
                            }
                        }
                    },
                    singleLine = true,
                    colors = OutlinedTextFieldDefaults.colors(
                        focusedBorderColor = AccentCyan,
                        unfocusedBorderColor = PanelBorder,
                        focusedTextColor = TextPrimary,
                        unfocusedTextColor = TextPrimary,
                        cursorColor = AccentCyan
                    ),
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(bottom = 6.dp)
                )
            }

            // Playlist
            Surface(
                color = PanelBg,
                shape = RoundedCornerShape(10.dp),
                modifier = Modifier
                    .fillMaxWidth()
                    .weight(1f)
            ) {
                if (uiState.isScanning) {
                    Box(modifier = Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                        Column(horizontalAlignment = Alignment.CenterHorizontally) {
                            CircularProgressIndicator(color = AccentCyan)
                            Spacer(modifier = Modifier.height(8.dp))
                            Text("Scanning folder...", color = TextSecondary, fontSize = 13.sp)
                        }
                    }
                } else if (filteredPlaylist.isEmpty()) {
                    Box(modifier = Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                        Text(
                            text = if (uiState.playlist.isEmpty()) {
                                "Tap the folder icon above to open\nyour SPC / MDX collection"
                            } else {
                                "No matching tracks"
                            },
                            color = TextSecondary,
                            fontSize = 13.sp
                        )
                    }
                } else {
                    LazyColumn(
                        contentPadding = PaddingValues(vertical = 4.dp),
                        modifier = Modifier.fillMaxSize()
                    ) {
                        itemsIndexed(
                            items = filteredPlaylist,
                            key = { _, pair -> "${pair.first}:${pair.second.uri}" }
                        ) { _, (origIndex, item) ->
                            val isCurrent = origIndex == uiState.currentIndex
                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .background(if (isCurrent) Color(0xFF1A2A42) else Color.Transparent)
                                    .clickable { onPlayIndex(origIndex) }
                                    .padding(horizontal = 12.dp, vertical = 10.dp),
                                verticalAlignment = Alignment.CenterVertically
                            ) {
                                Text(
                                    text = if (item.isArchive) "RSN" else if (item.isSpc) "SPC" else "MDX",
                                    color = if (item.isSpc) AccentCyan else AccentGreen,
                                    fontSize = 10.sp,
                                    fontFamily = FontFamily.Monospace,
                                    fontWeight = FontWeight.Bold,
                                    modifier = Modifier.width(34.dp)
                                )
                                Column(modifier = Modifier.weight(1f)) {
                                    Text(
                                        text = item.stem,
                                        color = if (isCurrent) AccentCyan else TextPrimary,
                                        fontSize = 13.sp,
                                        fontWeight = if (isCurrent) FontWeight.Bold else FontWeight.Normal,
                                        maxLines = 1,
                                        overflow = TextOverflow.Ellipsis
                                    )
                                    if (item.relativeFolder.isNotEmpty()) {
                                        Text(
                                            text = item.relativeFolder,
                                            color = TextSecondary,
                                            fontSize = 10.sp,
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis
                                        )
                                    }
                                }
                            }
                            HorizontalDivider(color = Color(0xFF1B2538), thickness = 0.5.dp)
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun VisualizerPanel(
    snapshot: VisualSnapshot,
    isConverting: Boolean
) {
    Surface(
        color = PanelBg,
        shape = RoundedCornerShape(10.dp),
        modifier = Modifier
            .fillMaxWidth()
            .height(148.dp)
    ) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(8.dp)
        ) {
            // Top row: 32-band Spectrum + Oscilloscope
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .weight(1f),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                // Spectrum Analyzer
                Canvas(
                    modifier = Modifier
                        .weight(1.3f)
                        .fillMaxSize()
                        .clip(RoundedCornerShape(6.dp))
                        .background(BgDark)
                ) {
                    val bands = snapshot.spectrum.size
                    val gap = 2f
                    val barW = (size.width - gap * (bands + 1)) / bands
                    val brush = Brush.verticalGradient(
                        colors = listOf(AccentAmber, AccentCyan, Color(0xFF006688))
                    )
                    for (i in 0 until bands) {
                        val v = snapshot.spectrum[i].coerceIn(0f, 1f)
                        val pk = snapshot.specPeak[i].coerceIn(0f, 1f)
                        val x = gap + i * (barW + gap)
                        val h = v * (size.height - 6f)
                        if (h > 1f) {
                            drawRect(
                                brush = brush,
                                topLeft = Offset(x, size.height - h),
                                size = Size(barW, h)
                            )
                        }
                        if (pk > 0.02f) {
                            val py = size.height - pk * (size.height - 6f)
                            drawRect(
                                color = AccentAmber,
                                topLeft = Offset(x, (py - 2f).coerceAtLeast(0f)),
                                size = Size(barW, 2.5f)
                            )
                        }
                    }
                }

                // Oscilloscope
                Canvas(
                    modifier = Modifier
                        .weight(1f)
                        .fillMaxSize()
                        .clip(RoundedCornerShape(6.dp))
                        .background(BgDark)
                ) {
                    val midY = size.height / 2f
                    drawLine(
                        color = PanelBorder,
                        start = Offset(0f, midY),
                        end = Offset(size.width, midY),
                        strokeWidth = 1f
                    )
                    val pathL = Path()
                    val pathR = Path()
                    val n = snapshot.waveL.size
                    for (i in 0 until n) {
                        val x = size.width * i / (n - 1).coerceAtLeast(1)
                        val yL = midY - snapshot.waveL[i] * (midY * 0.85f)
                        val yR = midY - snapshot.waveR[i] * (midY * 0.85f)
                        if (i == 0) {
                            pathL.moveTo(x, yL)
                            pathR.moveTo(x, yR)
                        } else {
                            pathL.lineTo(x, yL)
                            pathR.lineTo(x, yR)
                        }
                    }
                    drawPath(pathR, color = AccentAmber.copy(alpha = 0.55f), style = Stroke(width = 1.5f))
                    drawPath(pathL, color = AccentCyan, style = Stroke(width = 1.8f))
                }
            }

            Spacer(modifier = Modifier.height(6.dp))

            // Bottom row: 16-channel YM2151 (FM 1-8) + PCM (1-8) meters
            Canvas(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(28.dp)
                    .clip(RoundedCornerShape(6.dp))
                    .background(BgDark)
            ) {
                val chCount = 16
                val gap = 3f
                val w = (size.width - gap * (chCount + 1)) / chCount
                for (ch in 0 until chCount) {
                    val x = gap + ch * (w + gap)
                    val m = snapshot.meter[ch].coerceIn(0f, 1f)
                    val isFm = ch < 8
                    val color = if (isFm) AccentCyan else AccentGreen
                    // Background slot
                    drawRect(
                        color = PanelBorder.copy(alpha = 0.45f),
                        topLeft = Offset(x, 3f),
                        size = Size(w, size.height - 6f)
                    )
                    val h = m * (size.height - 6f)
                    if (h > 1f) {
                        drawRect(
                            color = color,
                            topLeft = Offset(x, size.height - 3f - h),
                            size = Size(w, h)
                        )
                    }
                }
            }

            if (isConverting) {
                Spacer(modifier = Modifier.height(2.dp))
            }
        }
    }
}

private fun formatTimeMs(ms: Long): String {
    val totalSec = (ms.coerceAtLeast(0L) / 1000L)
    val min = totalSec / 60
    val sec = totalSec % 60
    return "%02d:%02d".format(min, sec)
}
