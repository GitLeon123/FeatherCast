package app.feathercast.phone

import android.content.Context
import android.os.Build
import app.feathercast.protocol.FileSequence
import app.feathercast.protocol.FileStart
import app.feathercast.protocol.MAX_STREAM_TRANSFERS
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.OutputStream
import java.util.concurrent.atomic.AtomicBoolean

/** Session-owned incoming transfers; cancellation and disconnect delete partial data. */
class IncomingTransfers(private val context: Context) : AutoCloseable {
    private data class Incoming(
        val start: FileStart,
        val sequence: FileSequence,
        val output: OutputStream,
        val tempFile: File? = null,
        val pendingDownload: IncomingFiles.PendingDownload? = null,
        val cancelled: AtomicBoolean = AtomicBoolean(),
        var finishing: Boolean = false,
    )
    private val files = mutableMapOf<String, Incoming>()
    // Transfers that failed or were cancelled, newest last. The PC was told (or
    // told us), so their frames still on the way need no second answer.
    private val ended = ArrayDeque<String>()

    private fun markEnded(id: String) {
        if (id.isEmpty() || id in ended) return
        ended.addLast(id)
        if (ended.size > 64) ended.removeFirst()
    }

    @Synchronized fun ended(id: String): Boolean = id in ended
    @Synchronized fun activeCount(): Int = files.size

    @Synchronized fun begin(start: FileStart) {
        if (files.size >= MAX_STREAM_TRANSFERS || start.id in files) throw IOException("Too many transfers in progress.")
        if (!PhoneApp.instance.store.receiveFiles || IncomingFiles.needsPermission(context)) {
            throw IOException("Allow receiving files in FeatherCast on your phone.")
        }
        val sequence = FileSequence(start.size)
        if (Build.VERSION.SDK_INT >= 29) {
            // Stream directly into a pending MediaStore entry (O(1) publish, 1x disk space).
            val pending = IncomingFiles.openPendingDownload(context, start.name)
            files[start.id] = Incoming(start, sequence, pending.output, pendingDownload = pending)
        } else {
            val file = File.createTempFile("fc-receive-", ".part", context.cacheDir)
            try { files[start.id] = Incoming(start, sequence, FileOutputStream(file), tempFile = file) }
            catch (error: Exception) { file.delete(); throw error }
        }
        ended.remove(start.id)
    }

    @Synchronized fun chunk(id: String, offset: Long, bytes: ByteArray): Pair<FileStart, Long> {
        val incoming = files[id] ?: throw IOException("The transfer is no longer active.")
        if (incoming.finishing) throw IOException("The transfer is already finishing.")
        if (!incoming.sequence.accept(offset, bytes.size)) {
            cancel(id)
            throw IOException("Invalid or out-of-order file chunk.")
        }
        try { incoming.output.write(bytes) }
        catch (error: Exception) { cancel(id); throw error }
        return incoming.start to incoming.sequence.received
    }

    fun finish(id: String): FileStart {
        val incoming = synchronized(this) {
            val value = files[id] ?: throw IOException("The transfer is no longer active.")
            if (value.finishing) throw IOException("The transfer is already finishing.")
            value.finishing = true
            // On API 29+, atomically detach from the cancellable map before publishing
            // IS_PENDING=0 so a concurrent cancel()/close() cannot delete a published file.
            if (value.pendingDownload != null) files.remove(id, value)
            value
        }
        var published = false
        try {
            incoming.output.close()
            if (!incoming.sequence.complete) throw IOException("The file transfer was incomplete.")
            if (incoming.cancelled.get()) throw IOException("File transfer cancelled.")
            val pending = incoming.pendingDownload
            if (pending != null && Build.VERSION.SDK_INT >= 29) {
                IncomingFiles.publishPendingDownload(context, pending)
                published = true
            } else {
                val file = incoming.tempFile ?: throw IOException("The transfer is no longer active.")
                val error = file.inputStream().use {
                    IncomingFiles.saveStream(context, incoming.start.name, it) { incoming.cancelled.get() }
                }
                if (error != null) throw IOException(error)
                published = true
            }
            return incoming.start
        } finally {
            synchronized(this) { files.remove(id, incoming) }
            if (!published) cleanup(incoming)
            else incoming.tempFile?.delete()
        }
    }

    private fun cleanup(incoming: Incoming) {
        val pending = incoming.pendingDownload
        if (pending != null && Build.VERSION.SDK_INT >= 29) {
            IncomingFiles.abortPendingDownload(context, pending)
        } else {
            try { incoming.output.close() } catch (_: IOException) { }
            incoming.tempFile?.delete()
        }
    }

    @Synchronized fun cancel(id: String = "") {
        val cancelled = if (id.isEmpty()) files.values.toList().also { files.clear() }
                        else listOfNotNull(files.remove(id))
        cancelled.forEach { incoming ->
            incoming.cancelled.set(true)
            // Legacy finishing transfers read tempFile in finish(); setting cancelled aborts
            // saveStream() and lets finish()'s finally block clean up tempFile safely.
            if (!incoming.finishing) cleanup(incoming)
            markEnded(incoming.start.id)
        }
        markEnded(id)
    }
    override fun close() = cancel()
}
