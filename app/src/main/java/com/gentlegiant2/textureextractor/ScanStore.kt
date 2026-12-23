package com.gentlegiant2.textureextractor

import android.content.Context
import android.text.format.DateFormat
import android.text.format.DateUtils
import org.json.JSONObject
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/** Saved scans: one folder each, in the app's own storage. */
object ScanStore {
    private const val FORMAT = "yyyyMMdd-HHmmss"

    class Scan(val dir: File, val title: String, val positions: Int, val bytes: Long, val closeUp: Boolean) {
        val merged get() = MergeJob.isReady(dir)
    }

    private fun root(context: Context) = File(context.getExternalFilesDir(null) ?: context.filesDir, "scans")

    /** The folder is only created when the first shot is saved. */
    fun newDir(context: Context) = File(root(context), SimpleDateFormat(FORMAT, Locale.US).format(Date()))

    fun list(context: Context): List<Scan> =
        (root(context).listFiles { f -> f.isDirectory } ?: emptyArray()).sortedByDescending { it.name }.map { dir ->
            val shots = File(dir, "shots.jsonl")
            Scan(
                dir,
                title(context, dir),
                if (shots.exists()) shots.readLines().count { it.isNotBlank() } else 0,
                (dir.listFiles() ?: emptyArray()).sumOf { it.length() },
                closeUp(dir),
            )
        }

    /** When the scan was made, in words: "Today, 6:18 PM". */
    private fun title(context: Context, dir: File): String {
        val date = try { SimpleDateFormat(FORMAT, Locale.US).parse(dir.name) } catch (e: Exception) { null } ?: return dir.name
        val day = when {
            DateUtils.isToday(date.time) -> "Today"
            DateUtils.isToday(date.time + DateUtils.DAY_IN_MILLIS) -> "Yesterday"
            else -> SimpleDateFormat("MMM d", Locale.getDefault()).format(date)
        }
        return "$day, ${DateFormat.getTimeFormat(context).format(date)}"
    }

    private fun closeUp(dir: File) = try {
        JSONObject(File(dir, "scan.json").readText()).optString("mode") == ScanMode.CLOSE.name
    } catch (e: Exception) { false }

    fun size(bytes: Long) = if (bytes >= 1_000_000_000) "%.1f GB".format(bytes / 1e9) else "${bytes / 1_000_000} MB"
}
