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
    val relativeFolder: String = ""
)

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
                if (lower.endsWith(".spc") || lower.endsWith(".mdx")) {
                    out.add(
                        PlaylistItem(
                            uri = child.uri,
                            displayName = name,
                            stem = name.substringBeforeLast('.'),
                            isSpc = lower.endsWith(".spc"),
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

    fun readBytes(uri: Uri, maxBytes: Int = 16 * 1024 * 1024): ByteArray {
        val input = context.contentResolver.openInputStream(uri)
            ?: throw IllegalStateException("Cannot open file")
        input.use { stream ->
            val data = stream.readBytes()
            if (data.isEmpty() || data.size > maxBytes) {
                throw IllegalStateException("Invalid file size (${data.size} bytes)")
            }
            return data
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
