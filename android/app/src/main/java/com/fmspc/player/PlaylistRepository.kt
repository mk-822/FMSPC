package com.fmspc.player

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import androidx.documentfile.provider.DocumentFile

data class PlaylistItem(
    val uri: Uri,
    val displayName: String,
    val stem: String,
    val isSpc: Boolean,
    val parentTreeUri: Uri? = null,
    val relativeFolder: String = "",
    val memberIndex: Int = -1
) {
    val isArchive: Boolean get() = memberIndex < 0 && displayName.endsWith(".rsn", true)
}

class PlaylistRepository(private val context: Context) {
    private val prefs = context.getSharedPreferences("fmspc_prefs", Context.MODE_PRIVATE)

    fun saveLastFolderUri(uri: Uri) {
        prefs.edit().putString(KEY_LAST_FOLDER, uri.toString()).apply()
    }

    fun getLastFolderUri(): Uri? {
        val str = prefs.getString(KEY_LAST_FOLDER, null) ?: return null
        return Uri.parse(str)
    }

    fun scanFolderTree(treeUri: Uri): List<PlaylistItem> {
        val root = DocumentFile.fromTreeUri(context, treeUri) ?: return emptyList()
        val items = mutableListOf<PlaylistItem>()
        collectPlayableFiles(root, treeUri, "", items, maxDepth = 4)
        items.sortWith(compareBy({ it.relativeFolder.lowercase() }, { it.displayName.lowercase() }))
        return items
    }

    private fun collectPlayableFiles(
        dir: DocumentFile,
        treeUri: Uri,
        relPath: String,
        out: MutableList<PlaylistItem>,
        maxDepth: Int
    ) {
        if (maxDepth < 0) return
        val children = dir.listFiles()
        for (child in children) {
            val name = child.name ?: continue
            if (child.isDirectory) {
                val nextRel = if (relPath.isEmpty()) name else "$relPath/$name"
                collectPlayableFiles(child, treeUri, nextRel, out, maxDepth - 1)
            } else if (child.isFile) {
                val lower = name.lowercase()
                if (lower.endsWith(".spc") || lower.endsWith(".mdx") || lower.endsWith(".rsn")) {
                    out.add(
                        PlaylistItem(
                            uri = child.uri,
                            displayName = name,
                            stem = name.substringBeforeLast('.'),
                            isSpc = !lower.endsWith(".mdx"),
                            parentTreeUri = dir.uri,
                            relativeFolder = relPath
                        )
                    )
                }
            }
        }
    }

    fun buildItemFromSingleUri(uri: Uri): PlaylistItem? {
        val doc = DocumentFile.fromSingleUri(context, uri)
        val name = doc?.name ?: uri.lastPathSegment?.substringAfterLast('/') ?: "track.spc"
        val lower = name.lowercase()
        val isSpc = !lower.endsWith(".mdx")
        return PlaylistItem(
            uri = uri,
            displayName = name,
            stem = name.substringBeforeLast('.'),
            isSpc = isSpc,
            parentTreeUri = null,
            relativeFolder = ""
        )
    }

    // Keep only the most recently played album. Playlist rows do not own PCM data.
    private var albumUri: Uri? = null
    private var album: List<RsnTrack> = emptyList()

    @Synchronized
    internal fun openAlbum(uri: Uri, refresh: Boolean): List<RsnTrack> {
        if (refresh || albumUri != uri) {
            albumUri = null
            album = emptyList()
            album = Rsn.decode(readBytes(uri, Rsn.MAX_BYTES))
            albumUri = uri
        }
        return album
    }

    fun readBytes(uri: Uri, maxBytes: Int = 16 * 1024 * 1024): ByteArray {
        val input = context.contentResolver.openInputStream(uri)
            ?: throw IllegalStateException("Cannot open file")
        input.use { stream ->
            val data = java.io.ByteArrayOutputStream()
            val block = ByteArray(32768)
            while (true) {
                val n = stream.read(block)
                if (n < 0) break
                check(data.size() + n <= maxBytes) { "File too large" }
                data.write(block, 0, n)
            }
            check(data.size() > 0) { "Empty file" }
            return data.toByteArray()
        }
    }

    fun tryReadSiblingPdx(item: PlaylistItem, pdxName: String): ByteArray? {
        val parentUri = item.parentTreeUri ?: return null
        val dir = DocumentFile.fromTreeUri(context, parentUri) ?: return null
        val targetLower = pdxName.lowercase()
        val match = dir.listFiles().firstOrNull {
            it.isFile && it.name?.lowercase() == targetLower
        } ?: return null
        return try {
            readBytes(match.uri, 32 * 1024 * 1024)
        } catch (_: Exception) {
            null
        }
    }

    fun getFolderDisplayName(treeUri: Uri): String {
        val doc = DocumentFile.fromTreeUri(context, treeUri)
        return doc?.name ?: DocumentsContract.getTreeDocumentId(treeUri)
    }

    companion object {
        private const val KEY_LAST_FOLDER = "last_folder_uri"
    }
}
