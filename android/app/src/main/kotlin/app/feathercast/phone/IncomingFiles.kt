package app.feathercast.phone

import android.Manifest
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.media.MediaScannerConnection
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import android.webkit.MimeTypeMap
import androidx.core.app.NotificationCompat
import androidx.core.app.NotificationManagerCompat
import java.io.File
import java.io.IOException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

/** Saves files sent from the PC to Download/FeatherCast and announces them. */
object IncomingFiles {
    const val CHANNEL_ID = "files"
    private const val FOLDER = "FeatherCast"
    private val nextNotificationId = AtomicInteger(1000)

    data class PendingDownload(
        val name: String,
        val uri: Uri,
        val output: java.io.OutputStream,
    )

    /** Before Android 10 writing to Download needs the storage permission. */
    fun needsPermission(context: Context): Boolean =
        Build.VERSION.SDK_INT < 29 &&
            context.checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) != PackageManager.PERMISSION_GRANTED

    fun createChannel(context: Context) {
        val channel = NotificationChannel(CHANNEL_ID, context.getString(R.string.channel_files), NotificationManager.IMPORTANCE_DEFAULT).apply {
            description = context.getString(R.string.channel_files_description)
        }
        context.getSystemService(NotificationManager::class.java).createNotificationChannel(channel)
    }

    /** Returns null on success, or a readable error. */
    fun save(context: Context, rawName: String, bytes: ByteArray): String? =
        bytes.inputStream().use { saveStream(context, rawName, it) }

    fun saveStream(context: Context, rawName: String, input: java.io.InputStream, cancelled: () -> Boolean = { false }): String? {
        val name = sanitize(rawName)
        val uri = try {
            if (Build.VERSION.SDK_INT >= 29) saveToMediaStore(context, name, input, cancelled) else saveLegacy(context, name, input, cancelled)
        } catch (error: IOException) {
            return error.message ?: "Could not save $name."
        } catch (_: SecurityException) {
            return "FeatherCast may not save files on this phone."
        }
        announce(context, name, uri)
        return null
    }

    private fun sanitize(name: String): String {
        val clean = name.substringAfterLast('/').substringAfterLast('\\')
            // Control characters (including DEL) and format characters such as the U+202E
            // right-to-left override could disguise the real file name and extension.
            .filter { !it.isISOControl() && Character.getType(it) != Character.FORMAT.toInt() && it !in "<>:\"|?*" }
            .trimStart('.')
        return shorten(clean, 120).ifEmpty { "file-from-pc" }
    }

    /** Cuts [name] to [limit] UTF-16 units, keeping a short extension and never splitting a surrogate pair. */
    private fun shorten(name: String, limit: Int): String {
        if (name.length <= limit) return name
        val dot = name.lastIndexOf('.')
        val extension = if (dot > 0 && name.length - dot <= 16) name.substring(dot) else ""
        var end = limit - extension.length
        if (Character.isHighSurrogate(name[end - 1])) end--
        return name.substring(0, end) + extension
    }

    private fun mimeType(name: String): String =
        MimeTypeMap.getSingleton().getMimeTypeFromExtension(name.substringAfterLast('.', "").lowercase())
            ?: "application/octet-stream"

    private fun copy(input: java.io.InputStream, output: java.io.OutputStream, cancelled: () -> Boolean) {
        val buffer = ByteArray(app.feathercast.protocol.FILE_CHUNK_BYTES)
        while (true) {
            if (cancelled()) throw IOException("File transfer cancelled.")
            val count = input.read(buffer)
            if (count < 0) break
            output.write(buffer, 0, count)
        }
        if (cancelled()) throw IOException("File transfer cancelled.")
    }

    @androidx.annotation.RequiresApi(29)
    fun openPendingDownload(context: Context, rawName: String): PendingDownload {
        val name = sanitize(rawName)
        val resolver = context.contentResolver
        val values = ContentValues().apply {
            put(MediaStore.Downloads.DISPLAY_NAME, name)
            put(MediaStore.Downloads.MIME_TYPE, mimeType(name))
            put(MediaStore.Downloads.RELATIVE_PATH, "${Environment.DIRECTORY_DOWNLOADS}/$FOLDER")
            put(MediaStore.Downloads.IS_PENDING, 1)
        }
        val uri = try {
            resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values)
        } catch (_: SecurityException) {
            throw IOException("FeatherCast may not save files on this phone.")
        } ?: throw IOException("Could not create $name in Downloads.")
        val output = try {
            resolver.openOutputStream(uri)
        } catch (error: Exception) {
            runCatching { resolver.delete(uri, null, null) }
            throw error as? IOException ?: IOException("Could not write $name.")
        } ?: run {
            runCatching { resolver.delete(uri, null, null) }
            throw IOException("Could not write $name.")
        }
        return PendingDownload(name, uri, output)
    }

    @androidx.annotation.RequiresApi(29)
    fun publishPendingDownload(context: Context, pending: PendingDownload) {
        try {
            pending.output.close()
            val updated = context.contentResolver.update(
                pending.uri,
                ContentValues().apply { put(MediaStore.Downloads.IS_PENDING, 0) },
                null,
                null,
            )
            if (updated <= 0) throw IOException("Could not save ${pending.name}.")
        } catch (error: Exception) {
            runCatching { context.contentResolver.delete(pending.uri, null, null) }
            throw error as? IOException ?: IOException("Could not save ${pending.name}.")
        }
        announce(context, pending.name, pending.uri)
    }

    @androidx.annotation.RequiresApi(29)
    fun abortPendingDownload(context: Context, pending: PendingDownload) {
        runCatching { pending.output.close() }
        runCatching { context.contentResolver.delete(pending.uri, null, null) }
    }

    @androidx.annotation.RequiresApi(29)
    private fun saveToMediaStore(context: Context, name: String, input: java.io.InputStream, cancelled: () -> Boolean): Uri {
        val resolver = context.contentResolver
        val values = ContentValues().apply {
            put(MediaStore.Downloads.DISPLAY_NAME, name)
            put(MediaStore.Downloads.MIME_TYPE, mimeType(name))
            put(MediaStore.Downloads.RELATIVE_PATH, "${Environment.DIRECTORY_DOWNLOADS}/$FOLDER")
            put(MediaStore.Downloads.IS_PENDING, 1)
        }
        val uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values)
            ?: throw IOException("Could not create $name in Downloads.")
        try {
            resolver.openOutputStream(uri)?.use { copy(input, it, cancelled) } ?: throw IOException("Could not write $name.")
            resolver.update(uri, ContentValues().apply { put(MediaStore.Downloads.IS_PENDING, 0) }, null, null)
        } catch (error: Exception) {
            resolver.delete(uri, null, null)
            throw error as? IOException ?: IOException("Could not write $name.")
        }
        return uri
    }

    @Suppress("DEPRECATION")
    private fun saveLegacy(context: Context, name: String, input: java.io.InputStream, cancelled: () -> Boolean): Uri? {
        if (needsPermission(context)) throw IOException("Allow storage access in the FeatherCast app to receive files.")
        val dir = File(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS), FOLDER)
        if (!dir.isDirectory && !dir.mkdirs()) throw IOException("Could not create Download/$FOLDER.")
        var target = File(dir, name)
        var counter = 2
        while (target.exists() && counter < 1000) {
            target = File(dir, "${name.substringBeforeLast('.', name)} ($counter)" +
                name.substringAfterLast('.', "").let { if (it.isEmpty() || !name.contains('.')) "" else ".$it" })
            counter++
        }
        try {
            java.nio.file.Files.newOutputStream(target.toPath(), java.nio.file.StandardOpenOption.CREATE_NEW,
                java.nio.file.StandardOpenOption.WRITE).use { copy(input, it, cancelled) }
        } catch (error: Exception) {
            // CREATE_NEW prevents a race from overwriting an existing download.
            if (error !is java.nio.file.FileAlreadyExistsException) target.delete()
            throw error
        }
        // The scanner hands back a content:// URI that other apps may open.
        val latch = CountDownLatch(1)
        var scanned: Uri? = null
        MediaScannerConnection.scanFile(context, arrayOf(target.absolutePath), arrayOf(mimeType(name))) { _, uri ->
            scanned = uri
            latch.countDown()
        }
        latch.await(3, TimeUnit.SECONDS)
        return scanned
    }

    private fun announce(context: Context, name: String, uri: Uri?) {
        val manager = NotificationManagerCompat.from(context)
        if (!manager.areNotificationsEnabled()) return
        val builder = NotificationCompat.Builder(context, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_stat_feathercast)
            .setContentTitle("Received $name")
            .setContentText("Saved to Download/$FOLDER")
            .setAutoCancel(true)
        val notificationId = nextNotificationId.getAndIncrement()
        if (uri != null) {
            val open = Intent(Intent.ACTION_VIEW)
                .setDataAndType(uri, mimeType(name))
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
            builder.setContentIntent(
                PendingIntent.getActivity(
                    context, notificationId,
                    Intent.createChooser(open, "Open $name").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
                    PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
                ),
            )
        }
        try {
            manager.notify(notificationId, builder.build())
        } catch (_: SecurityException) {
        }
    }
}
