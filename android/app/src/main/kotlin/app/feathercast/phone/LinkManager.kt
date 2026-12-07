package app.feathercast.phone

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.net.Uri
import android.net.wifi.WifiManager
import android.os.BatteryManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.OpenableColumns
import android.provider.Settings
import android.util.Log
import androidx.annotation.StringRes
import android.widget.Toast
import app.feathercast.protocol.BEACON_PORT
import app.feathercast.protocol.Beacon
import app.feathercast.protocol.Features
import app.feathercast.protocol.FileStart
import app.feathercast.protocol.FILE_CHUNK_BYTES
import app.feathercast.protocol.MAX_STREAM_BYTES
import app.feathercast.protocol.LinkException
import app.feathercast.protocol.LinkSession
import app.feathercast.protocol.MAX_FRAME_BYTES
import app.feathercast.protocol.Pairing
import app.feathercast.protocol.PairingInvite
import app.feathercast.protocol.Payload
import app.feathercast.protocol.PcMessage
import app.feathercast.protocol.PhoneMessages
import app.feathercast.protocol.message
import app.feathercast.protocol.readAtMost
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineExceptionHandler
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import kotlinx.serialization.json.addJsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.longOrNull
import kotlinx.serialization.json.put
import kotlinx.serialization.json.putJsonArray
import java.io.IOException
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.Inet4Address
import java.net.InetSocketAddress
import java.net.NetworkInterface
import java.net.SocketTimeoutException
import java.util.Locale
import java.util.concurrent.atomic.AtomicBoolean

enum class LinkStatus { Unpaired, Connecting, Connected, Offline }

data class PcClip(val text: String, val time: Long)

data class LinkState(
    val status: LinkStatus = LinkStatus.Unpaired,
    val pcName: String = "",
    val host: String = "",
    val detail: String = "",
    /** True from a lost connection until the first failed retry or a new connection. */
    val reconnecting: Boolean = false,
    val pcClipboard: List<PcClip> = emptyList(),
    val transferStatus: String = "",
    val transferActive: Boolean = false,
)

/**
 * Owns the connection to the paired PC: reconnects with backoff, finds the PC
 * again through its UDP beacon when its address changes, and dispatches
 * messages in both directions.
 */
class LinkManager(private val context: Context, private val store: LinkStore) {
    // A failing background handler must not take the whole app down: without a
    // handler an uncaught exception in any child coroutine crashes the process.
    private val scope = CoroutineScope(
        SupervisorJob() + Dispatchers.IO +
            CoroutineExceptionHandler { _, error -> Log.w("FeatherCast", "Link task failed", error) },
    )
    private val main = Handler(Looper.getMainLooper())
    private val wake = Channel<Unit>(Channel.CONFLATED)
    private val _state = MutableStateFlow(initialState())
    val state: StateFlow<LinkState> = _state.asStateFlow()

    // Changes whenever a sharing switch or permission may have changed, so the
    // foreground notification can list what is shared.
    private val _sharingRevision = MutableStateFlow(0)
    val sharingRevision: StateFlow<Int> = _sharingRevision.asStateFlow()

    private data class StatusSnapshot(
        val battery: Int,
        val charging: Boolean,
        val name: String,
        val features: List<String>,
    )

    @Volatile private var session: LinkSession? = null
    @Volatile private var incomingTransfers: IncomingTransfers? = null
    @Volatile private var lastStatusSnapshot: StatusSnapshot? = null
    private val cleanedPartials = AtomicBoolean(false)
    private val transferEpoch = java.util.concurrent.atomic.AtomicLong()
    private val transferAcks = java.util.concurrent.ConcurrentHashMap<String, CompletableDeferred<String?>>()
    private val cancelledTransfers = java.util.concurrent.ConcurrentHashMap.newKeySet<String>()
    private var loop: Job? = null

    // Bulk work runs off the receive loop, so control messages such as ring, media and
    // screen stay responsive, and each kind has its own lane, so a long transfer never
    // holds up the rest: replies (photo lists, SMS scans, folder listings) run one at a
    // time, received chunks are written in order, and requested files stream side by side,
    // two at a time, which leaves room for files the user shares within the PC's limit of four.
    private val bulk = Dispatchers.IO.limitedParallelism(1)
    private val incomingWrites = Dispatchers.IO.limitedParallelism(1)
    private val outgoingStreams = Dispatchers.IO.limitedParallelism(2)

    private fun s(@StringRes id: Int, vararg args: Any): String = context.getString(id, *args)

    val deviceName: String
        get() = Settings.Global.getString(context.contentResolver, Settings.Global.DEVICE_NAME)
            ?.takeIf { it.isNotBlank() } ?: "${Build.MANUFACTURER} ${Build.MODEL}".trim()

    private fun initialState(): LinkState {
        val pc = store.load() ?: return LinkState()
        return LinkState(LinkStatus.Offline, pc.pcName, pc.host)
    }

    val isConnected: Boolean get() = session != null
    fun ownsSession(connection: LinkSession): Boolean = session === connection

    /** Starts the reconnect loop; called by [LinkService]. */
    @Synchronized
    fun start() {
        if (cleanedPartials.compareAndSet(false, true)) {
            scope.launch { cleanAbandonedPartials() }
        }
        if (!LocalNetworkAccess.allowed(context)) {
            _state.update { it.copy(status = LinkStatus.Offline, detail = s(R.string.local_network_detail)) }
            return
        }
        if (loop?.isActive == true) {
            wake.trySend(Unit)
            return
        }
        val previous = loop
        loop = scope.launch {
            previous?.join()
            runLoop()
        }
    }

    private fun cleanAbandonedPartials() {
        if (hasActiveTransfers()) return
        try {
            context.cacheDir.listFiles { _, name ->
                (name.startsWith("fc-send-") || name.startsWith("fc-receive-")) && name.endsWith(".part")
            }?.forEach { file ->
                if (System.currentTimeMillis() - file.lastModified() > 60_000L) file.delete()
            }
        } catch (_: Exception) {
        }
    }

    private fun hasActiveTransfers(excludingOutgoingId: String? = null): Boolean {
        val outgoing = synchronized(transferAcks) {
            if (excludingOutgoingId != null) transferAcks.keys.any { it != excludingOutgoingId }
            else transferAcks.isNotEmpty()
        }
        return outgoing || (incomingTransfers?.activeCount() ?: 0) > 0
    }

    @Synchronized
    fun stop() {
        val job = loop ?: return
        job.cancel()
        session?.close()
        val pc = store.load()
        // Keep the reason when the PC ended the pairing, so the connect screen can show it.
        _state.update { if (pc == null) it.copy(status = LinkStatus.Unpaired) else it.copy(status = LinkStatus.Offline, detail = "", reconnecting = false) }
    }

    /** Wakes the loop immediately, for example after the network changed. */
    fun nudge() {
        wake.trySend(Unit)
    }

    suspend fun pair(uri: String): Result<String> = withContext(Dispatchers.IO) {
        if (!LocalNetworkAccess.allowed(context)) return@withContext Result.failure(IOException(s(R.string.pair_local_network)))
        val invite = PairingInvite.parse(uri.trim())
            ?: return@withContext Result.failure(IOException(s(R.string.pair_not_code)))
        try {
            val result = Pairing.pair(invite, store.deviceId, deviceName)
            stop()
            store.save(PairedPc(result.pcId, result.pcName, result.host, invite.port, result.linkKey))
            _state.value = LinkState(LinkStatus.Connecting, result.pcName, result.host)
            LinkService.start(context)
            Result.success(result.pcName)
        } catch (error: LinkException) {
            Result.failure(IOException(pairingMessage(error.code, error.message)))
        } catch (error: IOException) {
            Result.failure(IOException(s(R.string.pair_unreachable, invite.pcName)))
        } catch (_: java.security.GeneralSecurityException) {
            // The Keystore could not seal the link key on this device.
            Result.failure(IOException(s(R.string.pair_failed)))
        } catch (_: java.security.ProviderException) {
            Result.failure(IOException(s(R.string.pair_failed)))
        }
    }

    private fun pairingMessage(code: String, fallback: String?): String = when (code) {
        "expired" -> s(R.string.pair_expired)
        "bad-proof" -> s(R.string.pair_bad_proof)
        else -> fallback ?: s(R.string.pair_failed)
    }

    fun unpair() {
        stop()
        store.clear()
        _state.value = LinkState()
        LinkService.stop(context)
    }

    // ---- Outgoing -------------------------------------------------------------

    /** Sends a message if connected; returns false when offline. */
    fun send(json: String, binary: ByteArray = ByteArray(0)): Boolean {
        val active = session ?: return false
        return sendToSession(active, json, binary)
    }

    private fun sendToSession(active: LinkSession, json: String, binary: ByteArray = ByteArray(0), binarySize: Int = binary.size): Boolean {
        if (session !== active) return false
        return try {
            active.send(json, binary, binarySize)
            true
        } catch (_: IOException) {
            active.close()
            false
        }
    }

    fun sendAsync(json: String, binary: ByteArray = ByteArray(0)) {
        val active = session ?: return
        scope.launch { sendToSession(active, json, binary) }
    }

    /** Runs short background work on the link's supervised IO scope. */
    fun runIo(work: () -> Unit) {
        scope.launch { work() }
    }

    fun sendClipboardText(text: String): Boolean {
        if (text.isEmpty()) return false
        return send(message("clipboard.set") { put("text", text) })
    }

    /**
     * Sends shared or picked files in the app's own scope, so leaving the screen that
     * started the upload cancels nothing. A read grant that came with an activity's
     * intent or result ends with that activity, so the app holds its own grant until
     * the upload is done. [summary] words the outcome for a toast.
     */
    fun sendUrisInBackground(uris: List<Uri>, summary: (sent: Int, error: String?) -> String) {
        val read = Intent.FLAG_GRANT_READ_URI_PERMISSION
        val granted = uris.filter { uri ->
            try {
                context.grantUriPermission(context.packageName, uri, read)
                true
            } catch (_: Exception) {
                false  // the activity's own grant still covers the upload while it lasts
            }
        }
        scope.launch {
            var sent = 0
            var error: String? = null
            try {
                awaitConnection()
                for (uri in uris) sendUri(uri).onSuccess { sent++ }.onFailure { error = it.message }
            } finally {
                granted.forEach { uri -> runCatching { context.revokeUriPermission(context.packageName, uri, read) } }
            }
            toast(summary(sent, error))
        }
    }

    /** Copies shared text to the PC clipboard; [summary] words the outcome for a toast. */
    fun sendTextInBackground(text: String, summary: (sent: Boolean) -> String) {
        scope.launch {
            awaitConnection()
            toast(summary(sendClipboardText(text)))
        }
    }

    /** Gives a freshly started service a moment to connect. */
    suspend fun awaitConnection() {
        withTimeoutOrNull(3_000) { while (!isConnected) delay(100) }
    }

    private fun toast(text: String) {
        main.post { Toast.makeText(context, text, Toast.LENGTH_SHORT).show() }
    }

    /** Sends a shared file or picture; the PC saves it to Downloads\FeatherCast. */
    suspend fun sendUri(uri: Uri): Result<String> = withContext(Dispatchers.IO) {
        val active = session ?: return@withContext Result.failure(IOException(s(R.string.not_connected_pc)))
        val resolver = context.contentResolver
        var name = "shared-file"
        var size = -1L
        try {
            resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)?.use {
                if (it.moveToFirst()) {
                    it.getString(0)?.let { value -> name = value }
                    if (!it.isNull(1)) size = it.getLong(1)
                }
            }
        } catch (error: Exception) {
            // The sharing app's provider may refuse or fail the lookup; name and size are optional.
            Log.w("FeatherCast", "Could not look up the shared file", error)
        }
        if (active.fileStreamSupported) {
            val preparationEpoch = transferEpoch.get()
            var staged: java.io.File? = null
            try {
                if (size < 0) {
                    val preparation = java.io.File.createTempFile("fc-send-", ".part", context.cacheDir)
                    staged = preparation
                    _state.update { it.copy(transferStatus = s(R.string.transfer_preparing, name), transferActive = true) }
                    var count = 0L
                    resolver.openInputStream(uri)?.use { input ->
                        preparation.outputStream().use { output ->
                            val buffer = ByteArray(FILE_CHUNK_BYTES)
                            while (true) {
                                currentCoroutineContext().ensureActive()
                                if (transferEpoch.get() != preparationEpoch || session !== active) throw IOException(s(R.string.transfer_cancelled))
                                val read = input.read(buffer)
                                if (read < 0) break
                                count += read
                                if (count > MAX_STREAM_BYTES) throw IOException(s(R.string.file_too_big_stream))
                                output.write(buffer, 0, read)
                            }
                        }
                    } ?: throw IOException(s(R.string.file_could_not_read, name))
                    size = count
                }
                if (transferEpoch.get() != preparationEpoch || session !== active) throw IOException(s(R.string.transfer_cancelled))
                val input = staged?.inputStream() ?: resolver.openInputStream(uri) ?: throw IOException(s(R.string.file_could_not_read, name))
                input.use { sendStream(active, name, size, "file", "", it) }
                return@withContext Result.success(name)
            } catch (error: Exception) {
                if (error is kotlinx.coroutines.CancellationException) throw error
                _state.update { it.copy(transferStatus = error.message ?: s(R.string.transfer_failed), transferActive = hasActiveTransfers()) }
                return@withContext Result.failure(error)
            } finally { staged?.delete() }
        }
        if (size > MAX_SEND_BYTES) {
            return@withContext Result.failure(IOException(s(R.string.file_too_large, name)))
        }
        val bytes = try {
            resolver.openInputStream(uri)?.use { it.readAtMost(MAX_SEND_BYTES.toInt(), sizeHint = size) }
        } catch (_: Exception) {
            null  // providers also throw IllegalArgumentException, IllegalStateException, ...
        } ?: return@withContext Result.failure(IOException(s(R.string.file_could_not_read, name)))
        if (bytes.size > MAX_SEND_BYTES) {
            return@withContext Result.failure(IOException(s(R.string.file_too_large, name)))
        }
        currentCoroutineContext().ensureActive()
        if (sendToSession(active, message("file.send") { put("name", name) }, bytes)) {
            Result.success(name)
        } else {
            Result.failure(IOException(s(R.string.not_connected_pc)))
        }
    }

    /** Sends the newest photo list now, e.g. right after the permission was granted. */
    fun sharePhotosNow() {
        val active = session ?: return
        scope.launch(bulk) { if (store.sendPhotos && session === active) sendPhotoList(active, 60) }
    }

    fun clearPhotosOnPc() {
        sendAsync(message("photos.list") { putJsonArray("items") {} })
    }

    fun requestPcClipboard() {
        sendAsync(message("clipboard.history.request"))
    }

    // ---- Connection loop ------------------------------------------------------

    @Suppress("DEPRECATION")
    private fun hasLocalNetworkTransport(): Boolean {
        val connectivity = context.getSystemService(ConnectivityManager::class.java) ?: return true
        val active = connectivity.activeNetwork?.let { connectivity.getNetworkCapabilities(it) }
        if (active != null && (active.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) ||
                active.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET))) {
            return true
        }
        if (connectivity.allNetworks.any { network ->
                val caps = connectivity.getNetworkCapabilities(network) ?: return@any false
                caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) ||
                    caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)
            }) {
            return true
        }
        // Also allow PC connections over this phone's Wi-Fi hotspot or USB/Bluetooth tethering,
        // without waking up on carrier-NAT cellular interfaces (rmnet*/ccmni*/clat*).
        return hasLocalTetherInterface()
    }

    private fun hasLocalTetherInterface(): Boolean {
        return try {
            val interfaces = NetworkInterface.getNetworkInterfaces() ?: return false
            while (interfaces.hasMoreElements()) {
                val iface = interfaces.nextElement()
                if (!iface.isUp || iface.isLoopback) continue
                val name = iface.name.orEmpty().lowercase(Locale.ROOT)
                val isLocalTether = name.startsWith("wlan") || name.startsWith("ap") ||
                    name.startsWith("swlan") || name.startsWith("softap") ||
                    name.startsWith("rndis") || name.startsWith("usb") ||
                    name.startsWith("ncm") || name.startsWith("eth") ||
                    name.startsWith("bt-pan") || name.startsWith("bnep")
                if (!isLocalTether) continue
                val addresses = iface.inetAddresses
                while (addresses.hasMoreElements()) {
                    val addr = addresses.nextElement()
                    if (addr is Inet4Address && !addr.isLoopbackAddress &&
                        (addr.isSiteLocalAddress || addr.isLinkLocalAddress)) {
                        return true
                    }
                }
            }
            false
        } catch (_: Exception) {
            false
        }
    }

    private suspend fun runLoop() {
        var backoff = 2_000L
        // An address from a beacon is only a candidate until a session authenticates there.
        var candidate: Pair<String, Int>? = null
        while (currentCoroutineContext().isActive) {
            if (!LocalNetworkAccess.allowed(context)) {
                _state.update { it.copy(status = LinkStatus.Offline, detail = s(R.string.local_network_detail)) }
                return
            }
            val pc = store.load() ?: run {
                _state.value = LinkState()
                return
            }
            if (!hasLocalNetworkTransport()) {
                // On cellular or offline: sleep with zero sockets and zero MulticastLock until Wi-Fi/Ethernet returns.
                backoff = 2_000L
                candidate = null
                _state.update {
                    it.copy(
                        status = LinkStatus.Offline,
                        pcName = pc.pcName,
                        host = pc.host,
                        detail = s(R.string.status_hint_default),
                        reconnecting = false,
                    )
                }
                wake.receive()
                continue
            }
            val target = candidate ?: (pc.host to pc.port)
            val fromBeacon = candidate != null
            candidate = null
            _state.update { it.copy(status = LinkStatus.Connecting, pcName = pc.pcName, host = target.first, detail = "") }
            val connected = try {
                connect(target.first, target.second, pc.linkKey)
            } catch (error: LinkException) {
                currentCoroutineContext().ensureActive()
                // The plaintext refusal is unauthenticated, so never wipe the pairing because of it.
                // Only the last authenticated address may report it, and the user decides what to do.
                if (error.code == "unpaired" && !fromBeacon && store.load()?.linkKey?.contentEquals(pc.linkKey) == true) {
                    _state.update {
                        it.copy(status = LinkStatus.Offline, detail = s(R.string.detail_unpaired), reconnecting = false)
                    }
                    // Retry when the app opens again or the network changes.
                    wake.receive()
                    continue
                }
                null
            } catch (_: IOException) {
                null
            }
            if (connected != null) {
                backoff = 2_000L
                try {
                    currentCoroutineContext().ensureActive()
                    // The PC authenticated at the beacon address, so it becomes the stored address.
                    if (fromBeacon && store.load()?.linkKey?.contentEquals(pc.linkKey) == true) {
                        store.updateAddress(target.first, target.second)
                    }
                    runSession(connected)
                } finally {
                    ScreenBridge.disconnected(context, connected)
                    connected.close()
                    if (session === connected) session = null
                }
                currentCoroutineContext().ensureActive()
                _state.update { it.copy(status = LinkStatus.Offline, detail = s(R.string.detail_connection_lost), reconnecting = true) }
                delay(1_000)
                continue
            }
            // A blocking connect outlives cancellation; do not overwrite the state an unpair set.
            currentCoroutineContext().ensureActive()
            _state.update { it.copy(status = LinkStatus.Offline, detail = s(R.string.detail_looking_for, pc.pcName), reconnecting = false) }
            // Listen briefly for a PC beacon (releasing MulticastLock after 5s), then sleep the rest of the backoff.
            val scanMs = minOf(backoff, BEACON_BURST_MS)
            val found = withTimeoutOrNull(scanMs) { awaitBeaconOrWake(pc.pcId) }
            if (found != null) {
                if (found.first.isNotEmpty()) {
                    candidate = found
                } else {
                    backoff = 2_000L
                }
                continue
            }
            val remaining = backoff - scanMs
            if (remaining > 0L) {
                val nudged = withTimeoutOrNull(remaining) {
                    wake.receive()
                    true
                } != null
                if (nudged) {
                    backoff = 2_000L
                    continue
                }
            }
            backoff = (backoff * 2).coerceAtMost(MAX_RECONNECT_BACKOFF_MS)
        }
    }

    private fun connect(host: String, port: Int, linkKey: ByteArray): LinkSession? {
        if (host.isEmpty() || port == 0) return null
        return LinkSession.connect(host, port, store.deviceId, linkKey)
    }

    /** Returns (host, port) of the PC's beacon, or ("", 0) when woken by [nudge]. */
    private suspend fun awaitBeaconOrWake(pcId: String): Pair<String, Int> = coroutineScope {
        val result = Channel<Pair<String, Int>>(1)
        val listener = launch {
            listenForBeacon(pcId)?.let { result.trySend(it) }
        }
        val waker = launch {
            wake.receive()
            result.trySend("" to 0)
        }
        try {
            result.receive()
        } finally {
            listener.cancel()
            waker.cancel()
        }
    }

    private suspend fun listenForBeacon(pcId: String): Pair<String, Int>? {
        val wifi = context.applicationContext.getSystemService(WifiManager::class.java)
        val lock = wifi?.createMulticastLock("feathercast-beacon")?.apply {
            setReferenceCounted(false)
            acquire()
        }
        val socket = try {
            DatagramSocket(null).apply {
                reuseAddress = true
                broadcast = true
                soTimeout = BEACON_BURST_MS.toInt()
                bind(InetSocketAddress(BEACON_PORT))
            }
        } catch (_: IOException) {
            lock?.release()
            return null
        }
        val onCancel = currentCoroutineContext()[Job]?.invokeOnCompletion {
            try { socket.close() } catch (_: Exception) { }
        }
        try {
            val buffer = ByteArray(256)
            while (currentCoroutineContext().isActive) {
                val packet = DatagramPacket(buffer, buffer.size)
                try {
                    socket.receive(packet)
                } catch (_: SocketTimeoutException) {
                    kotlinx.coroutines.yield()
                    continue
                }
                val beacon = Beacon.parse(String(packet.data, 0, packet.length, Charsets.UTF_8)) ?: continue
                if (beacon.pcId == pcId) {
                    return packet.address.hostAddress.orEmpty() to beacon.port
                }
            }
            return null
        } catch (_: IOException) {
            return null
        } finally {
            onCancel?.dispose()
            socket.close()
            lock?.release()
        }
    }

    private suspend fun runSession(active: LinkSession) = coroutineScope {
        val bulkJobs = SupervisorJob()
        val incoming = IncomingTransfers(context)
        incomingTransfers = incoming
        session = active
        store.updatePcName(active.pcName)
        _state.update {
            it.copy(status = LinkStatus.Connected, pcName = active.pcName.ifEmpty { it.pcName }, host = active.host, detail = "", reconnecting = false)
        }
        lastStatusSnapshot = null
        sendStatus(active, force = true)
        NotifyListener.sendSnapshot()
        MediaWatcher.sendSnapshot()
        CallWatcher.sendSnapshot()
        send(message("clipboard.history.request"))
        val pinger = launch {
            var nextWait = PING_INTERVAL_MS
            while (isActive) {
                delay(nextWait)
                if (!LocalNetworkAccess.allowed(context)) { active.close(); break }
                val idle = active.idleSinceReceiveMillis()
                if (idle >= PING_INTERVAL_MS - 1_000L) {
                    if (!sendToSession(active, message("ping"))) break
                    sendStatus(active, force = false)
                    nextWait = PING_INTERVAL_MS
                } else {
                    sendStatus(active, force = false)
                    nextWait = (PING_INTERVAL_MS - idle).coerceAtLeast(1_000L)
                }
            }
        }
        try {
            active.setReadTimeout(READ_TIMEOUT_MS)
            while (currentCoroutineContext().isActive) {
                val payload = try {
                    active.receive()
                } catch (_: SocketTimeoutException) {
                    break
                } catch (_: IOException) {
                    break
                }
                handle(payload, active, bulkJobs, incoming)
            }
        } finally {
            pinger.cancel()
            bulkJobs.cancel()
            active.close()
            incoming.close()
            if (incomingTransfers === incoming) incomingTransfers = null
            lastStatusSnapshot = null
            transferEpoch.incrementAndGet()
            synchronized(transferAcks) {
                transferAcks.values.forEach { it.complete(s(R.string.transfer_lost)) }
            }
            _state.update { it.copy(transferStatus = "", transferActive = false) }
            MediaWatcher.stop()
            Ringer.stop(context)
            ScreenBridge.disconnected(context, active)
        }
    }

    private fun sendStatus(active: LinkSession? = session, force: Boolean = false) {
        val target = active ?: return
        val battery = context.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        val level = battery?.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) ?: -1
        val scale = battery?.getIntExtra(BatteryManager.EXTRA_SCALE, 100) ?: 100
        val pct = if (level < 0 || scale <= 0) -1 else level * 100 / scale
        val plugged = (battery?.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) ?: 0) != 0
        val snapshot = StatusSnapshot(pct, plugged, deviceName, features())
        if (!force && snapshot == lastStatusSnapshot) return
        if (sendToSession(target, PhoneMessages.status(snapshot.battery, snapshot.charging, snapshot.name, snapshot.features))) {
            lastStatusSnapshot = snapshot
        }
    }

    // ---- Incoming -------------------------------------------------------------

    private suspend fun handle(payload: Payload, active: LinkSession, bulkJobs: Job, incoming: IncomingTransfers) {
        // Runs [work] on the serialized bulk worker while [active] is still the current session.
        fun inBackground(work: () -> Unit) {
            scope.launch(bulk + bulkJobs) { if (session === active) work() }
        }
        val transferJson = runCatching {
            kotlinx.serialization.json.Json.parseToJsonElement(payload.json) as? kotlinx.serialization.json.JsonObject
        }.getOrNull() ?: return
        fun text(key: String) = (transferJson[key] as? JsonPrimitive)?.content.orEmpty()
        val type = text("type")
        val transferId = text("id")
        if (type == "file.received") {
            transferAcks[transferId]?.complete(if (text("ok") == "true") null else text("error").ifEmpty { s(R.string.transfer_pc_could_not_save) })
            return
        }
        if (type == "file.cancel") {
            if (transferId.isEmpty()) {
                transferEpoch.incrementAndGet()
                synchronized(transferAcks) {
                    transferAcks.values.forEach { it.complete(s(R.string.transfer_cancelled)) }
                }
            } else {
                synchronized(transferAcks) {
                    if (transferAcks.containsKey(transferId)) cancelledTransfers.add(transferId)
                    transferAcks[transferId]?.complete(s(R.string.transfer_cancelled))
                }
            }
            incoming.cancel(transferId)
            _state.update { it.copy(transferStatus = s(R.string.transfer_cancelled), transferActive = hasActiveTransfers()) }
            return
        }
        if (type == "file.begin" || type == "file.chunk" || type == "file.end") {
            // Frames of a transfer that already failed here, or was cancelled,
            // were answered once; the PC stops sending on that answer.
            if (type != "file.begin" && incoming.ended(transferId)) return
            try {
                // Backpressure: at most one received chunk is awaiting a disk write.
                withContext(incomingWrites + bulkJobs) {
                    when (type) {
                        "file.begin" -> {
                            val start = FileStart.parse(transferJson) ?: throw IOException(s(R.string.transfer_invalid))
                            incoming.begin(start)
                            _state.update { it.copy(transferStatus = s(R.string.transfer_receiving, start.name), transferActive = true) }
                        }
                        "file.chunk" -> {
                            if (!store.receiveFiles) throw IOException(s(R.string.receive_off))
                            val offset = (transferJson["offset"] as? JsonPrimitive)?.longOrNull ?: -1
                            val (start, received) = incoming.chunk(transferId, offset, payload.binary)
                            val percent = if (start.size == 0L) 100 else received * 100 / start.size
                            _state.update { it.copy(transferStatus = s(R.string.transfer_receiving_percent, start.name, percent), transferActive = true) }
                        }
                        else -> {
                            if (Build.VERSION.SDK_INT >= 29) {
                                // API 29+ flips IS_PENDING=0 in O(1); no file copy.
                                val start = incoming.finish(transferId)
                                sendToSession(active, PhoneMessages.fileReceived(transferId, start.name, true, ""))
                                _state.update {
                                    it.copy(
                                        transferStatus = s(R.string.transfer_saved_here, start.name),
                                        transferActive = hasActiveTransfers(),
                                    )
                                }
                            } else {
                                // API 26-28 copies temp file into Downloads; offload so the receive loop stays live.
                                scope.launch(Dispatchers.IO + bulkJobs) {
                                    try {
                                        val start = incoming.finish(transferId)
                                        sendToSession(active, PhoneMessages.fileReceived(transferId, start.name, true, ""))
                                        _state.update {
                                            it.copy(
                                                transferStatus = s(R.string.transfer_saved_here, start.name),
                                                transferActive = hasActiveTransfers(),
                                            )
                                        }
                                    } catch (error: Exception) {
                                        incoming.cancel(transferId)
                                        if (error is CancellationException) throw error
                                        sendToSession(active, PhoneMessages.fileReceived(transferId, "", false, error.message.orEmpty()))
                                        sendToSession(active, message("file.cancel") { put("id", transferId) })
                                        _state.update {
                                            it.copy(
                                                transferStatus = error.message ?: s(R.string.transfer_failed),
                                                transferActive = hasActiveTransfers(),
                                            )
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            } catch (error: Exception) {
                incoming.cancel(transferId)
                if (error is kotlinx.coroutines.CancellationException) throw error
                sendToSession(active, PhoneMessages.fileReceived(transferId, "", false, error.message.orEmpty()))
                sendToSession(active, message("file.cancel") { put("id", transferId) })
                _state.update { it.copy(transferStatus = error.message ?: s(R.string.transfer_failed), transferActive = hasActiveTransfers()) }
            }
            return
        }
        when (val msg = PcMessage.parse(payload.json) ?: return) {
            is PcMessage.Clipboard -> onPcClipboard(msg.text, msg.time)
            is PcMessage.ClipboardHistory -> onPcHistory(msg.items)
            is PcMessage.PhotosRequest -> if (store.sendPhotos) inBackground { sendPhotoList(active, msg.limit) }
            is PcMessage.PhotoRequest -> if (store.sendPhotos) {
                if (active.fileStreamSupported) {
                    scope.launch(outgoingStreams + bulkJobs) {
                        if (session === active) sendFullPhotoStream(active, msg.id)
                    }
                } else {
                    inBackground { sendFullPhoto(active, msg.id) }
                }
            } else {
                sendPhotoError(active, msg.id, "Allow sending photos in FeatherCast on your phone.")
            }
            is PcMessage.NotificationDismiss -> NotifyListener.dismiss(msg.key)
            is PcMessage.NotificationAction -> NotifyListener.performAction(msg.key, msg.index, msg.text)
            is PcMessage.FileSend -> inBackground { onFileFromPc(active, msg.id, msg.name, payload.binary) }
            is PcMessage.Ring -> when {
                !msg.start -> Ringer.stop(context)
                store.allowRing -> Ringer.start(context)
            }
            is PcMessage.MediaCommand -> if (store.mediaControl) MediaWatcher.command(msg.command, msg.position)
            is PcMessage.MediaVolume -> if (store.mediaControl) MediaWatcher.setVolume(msg.volume)
            PcMessage.SmsThreadsRequest -> inBackground {
                sendToSession(active, PhoneMessages.smsThreads(if (SmsBridge.active) SmsBridge.threads(context) else emptyList()))
            }
            is PcMessage.SmsMessagesRequest -> if (SmsBridge.active) inBackground {
                sendToSession(active, PhoneMessages.smsMessages(msg.thread, SmsBridge.messages(context, msg.thread, msg.limit)))
            }
            is PcMessage.SmsSend -> SmsBridge.send(context, msg.ref, msg.address, msg.body)
            PcMessage.CallReject -> if (CallWatcher.active) CallWatcher.reject(context)
            PcMessage.CallSilence -> if (CallWatcher.active) CallWatcher.silence(context)
            is PcMessage.FilesListRequest -> inBackground { sendToSession(active, StorageBridge.list(msg.path)) }
            is PcMessage.FileRequest -> if (active.fileStreamSupported) {
                scope.launch(outgoingStreams + bulkJobs) {
                    if (session !== active) return@launch
                    var streamBegan = false
                    try {
                        val file = StorageBridge.streamFile(msg.path) ?: throw IOException(s(R.string.storage_unavailable))
                        file.inputStream().use {
                            sendStream(active, file.name, file.length(), "storage", msg.path, it) { streamBegan = true }
                        }
                    } catch (error: Exception) {
                        if (error is kotlinx.coroutines.CancellationException) throw error
                        if (!streamBegan) {
                            sendToSession(active, PhoneMessages.fileData(msg.path, "", error.message ?: s(R.string.file_could_not_read_generic)))
                        }
                    }
                }
            } else inBackground { StorageBridge.read(msg.path).let { (json, bytes) -> sendToSession(active, json, bytes) } }
            PcMessage.Ping -> sendToSession(active, message("pong"))
            PcMessage.Pong -> Unit
            is PcMessage.ScreenStart -> ScreenBridge.request(context, msg.request, active)
            is PcMessage.ScreenStop -> ScreenBridge.stop(context, id = msg.sessionId)
        }
    }

    private suspend fun sendStream(
        active: LinkSession,
        name: String,
        size: Long,
        purpose: String,
        reference: String,
        input: java.io.InputStream,
        onBegin: () -> Unit = {},
    ) {
        if (size !in 0..MAX_STREAM_BYTES) throw IOException(s(R.string.file_too_big_stream))
        val id = java.util.UUID.randomUUID().toString()
        val epoch = transferEpoch.get()
        val acknowledgment = CompletableDeferred<String?>()
        synchronized(transferAcks) {
            if (transferAcks.size >= app.feathercast.protocol.MAX_STREAM_TRANSFERS) throw IOException(s(R.string.transfer_max_four))
            transferAcks[id] = acknowledgment
        }
        fun sendChecked(json: String, bytes: ByteArray = ByteArray(0), binarySize: Int = bytes.size) {
            if (session !== active || transferEpoch.get() != epoch || id in cancelledTransfers || !sendToSession(active, json, bytes, binarySize)) {
                throw IOException(s(R.string.transfer_cancelled_or_lost))
            }
        }
        var began = false
        try {
            sendChecked(FileStart(id, name, size, purpose, reference).message())
            began = true
            onBegin()
            val buffer = ByteArray(FILE_CHUNK_BYTES)
            var offset = 0L
            var lastPercent = -1L
            while (offset < size) {
                currentCoroutineContext().ensureActive()
                val read = input.read(buffer, 0, minOf(buffer.size.toLong(), size - offset).toInt())
                if (read < 0) throw IOException(s(R.string.file_changed))
                if (read == 0) continue
                // Sending is synchronous and packPayload owns the used prefix
                // before the next read reuses this buffer.
                sendChecked(message("file.chunk") { put("id", id); put("offset", offset) }, buffer, read)
                offset += read
                val percent = if (size == 0L) 100 else offset * 100 / size
                if (percent != lastPercent) {
                    lastPercent = percent
                    _state.update { it.copy(transferStatus = s(R.string.transfer_sending_percent, name, percent), transferActive = true) }
                }
            }
            sendChecked(message("file.end") { put("id", id) })
            val result = withTimeoutOrNull(30_000) { acknowledgment.await() to true }
                ?: throw IOException(s(R.string.transfer_pc_not_confirmed))
            result.first?.let { throw IOException(it) }
            _state.update { it.copy(transferStatus = s(R.string.transfer_saved_on_pc, name), transferActive = hasActiveTransfers(excludingOutgoingId = id)) }
        } catch (error: CancellationException) {
            // The link or the user ended the transfer; that is not a failure to show.
            _state.update { it.copy(transferActive = hasActiveTransfers(excludingOutgoingId = id)) }
            throw error
        } catch (error: Exception) {
            if (began) sendToSession(active, message("file.cancel") { put("id", id) })
            _state.update { it.copy(transferStatus = error.message ?: s(R.string.transfer_failed), transferActive = hasActiveTransfers(excludingOutgoingId = id)) }
            throw error
        } finally {
            synchronized(transferAcks) {
                transferAcks.remove(id)
                cancelledTransfers.remove(id)
            }
        }
    }

    fun cancelTransfers() {
        transferEpoch.incrementAndGet()
        // Disk cleanup stays off the UI thread; publication checks the cancellation flag.
        val receiver = incomingTransfers
        scope.launch { receiver?.cancel() }
        sendAsync(message("file.cancel") { put("id", "") })
        transferAcks.values.forEach { it.complete(s(R.string.transfer_cancelled)) }
        _state.update { it.copy(transferStatus = s(R.string.transfers_cancelled), transferActive = false) }
    }

    private fun onFileFromPc(active: LinkSession, id: String, name: String, bytes: ByteArray) {
        val error = when {
            !store.receiveFiles -> s(R.string.receive_off_phone)
            IncomingFiles.needsPermission(context) -> s(R.string.receive_needs_permission)
            else -> IncomingFiles.save(context, name, bytes)
        }
        sendToSession(active, PhoneMessages.fileReceived(id, name, error == null, error.orEmpty()))
    }

    /** The features this phone can serve right now, so the PC hides the rest. */
    private fun features(): List<String> = buildList {
        add("file.stream.v1")
        // Dismissing and actions need the bound listener, not only the permission.
        if (NotifyListener.hasAccess(context) && NotifyListener.connected()) add(Features.NOTIFICATION_ACTIONS)
        if (store.receiveFiles && !IncomingFiles.needsPermission(context)) add(Features.RECEIVE_FILES)
        if (store.allowRing) add(Features.RING)
        if (store.mediaControl && NotifyListener.hasAccess(context)) add(Features.MEDIA)
        if (SmsBridge.active) add(Features.SMS)
        if (CallWatcher.active) add(Features.CALLS)
        if (StorageBridge.active) add(Features.STORAGE)
        if (store.screenSharing) add(Features.SCREEN)
        if (store.remoteControl && RemoteControlService.instance != null) add(Features.SCREEN_CONTROL)
        if (store.remoteControl && PcKeyboardService.selected(context)) add(Features.SCREEN_KEYBOARD)
        if (Build.VERSION.SDK_INT >= 29) add(Features.SCREEN_AUDIO)
    }

    /** Resends status (e.g. after a switch changed) so the PC updates its actions. */
    fun refreshStatus() {
        _sharingRevision.update { it + 1 }
        if (session != null) {
            scope.launch { sendStatus() }
            MediaWatcher.start(context)
        }
    }

    private fun onPcClipboard(text: String, time: Long) {
        if (text.isEmpty()) return
        _state.update { current ->
            val rest = current.pcClipboard.filterNot { it.text == text }
            current.copy(pcClipboard = (listOf(PcClip(text, time)) + rest).take(MAX_CLIPS))
        }
        if (!store.clipboardSync) return
        main.post { copyToPhone(text, announce = false) }
    }

    private fun onPcHistory(history: List<Pair<String, Long>>) {
        // The PC shortens long entries, so two of them can arrive with the same text;
        // the list shows each text once, as it does for single updates.
        val items = history.map { (text, time) -> PcClip(text, time) }.distinctBy { it.text }
        _state.update { it.copy(pcClipboard = items.take(MAX_CLIPS)) }
    }

    /** Copies text to the phone clipboard (used for PC clipboard entries). */
    fun copyToPhone(text: String, announce: Boolean = true) {
        val clipboard = context.getSystemService(ClipboardManager::class.java) ?: return
        clipboard.setPrimaryClip(ClipData.newPlainText(if (announce) "FeatherCast" else "From PC", text))
    }

    private fun sendPhotoList(active: LinkSession, limit: Int) {
        val access = PhotoSource.access(context)
        val photos = if (access != PhotoAccess.Denied) PhotoSource.latest(context, limit.coerceIn(1, 120)) else emptyList()
        sendToSession(active, message("photos.list") {
            put("access", access.name.lowercase())
            if (access == PhotoAccess.Denied) put("error", s(R.string.photos_allow_in_app))
            putJsonArray("items") {
                for (photo in photos) {
                    addJsonObject {
                        put("id", photo.id.toString())
                        put("name", photo.name)
                        put("time", photo.time)
                        put("w", photo.width)
                        put("h", photo.height)
                    }
                }
            }
        })
        for (photo in photos) {
            if (session !== active) return
            val thumb = PhotoSource.thumbnail(context, photo) ?: continue
            sendToSession(active, message("photo.thumb") { put("id", photo.id.toString()) }, thumb)
        }
    }

    private suspend fun sendFullPhotoStream(active: LinkSession, id: String) {
        val photo = id.toLongOrNull()?.let { PhotoSource.find(context, it) }
            ?: return sendPhotoError(active, id, "The photo is no longer on your phone.")
        val size = if (photo.size > 0L) photo.size else try {
            context.contentResolver.openAssetFileDescriptor(photo.uri, "r")?.use { it.length } ?: -1L
        } catch (_: Exception) {
            -1L
        }
        if (size < 0L) {
            sendFullPhoto(active, id)
            return
        }
        var streamBegan = false
        try {
            val input = context.contentResolver.openInputStream(photo.uri)
                ?: throw IOException("The photo could not be read.")
            input.use {
                sendStream(active, photo.name, size, "photo", id, it) { streamBegan = true }
            }
        } catch (error: Exception) {
            if (error is CancellationException) throw error
            if (!streamBegan) {
                sendPhotoError(active, id, error.message ?: "The photo could not be read.")
            }
        }
    }

    private fun sendFullPhoto(active: LinkSession, id: String) {
        val photo = id.toLongOrNull()?.let { PhotoSource.find(context, it) }
            ?: return sendPhotoError(active, id, "The photo is no longer on your phone.")
        val bytes = PhotoSource.fullBytes(context, photo, MAX_SEND_BYTES)
            ?: return sendPhotoError(active, id, "The photo is too large or could not be read.")
        sendToSession(active, message("photo.full") {
            put("id", id)
            put("name", photo.name)
        }, bytes)
    }

    /** Tells the PC at once why a photo is not coming, instead of letting its request time out. */
    private fun sendPhotoError(active: LinkSession, id: String, error: String) {
        if (active.photoErrorsSupported) sendToSession(active, PhoneMessages.photoError(id, error))
    }

    companion object {
        const val PING_INTERVAL_MS = 45_000L
        const val READ_TIMEOUT_MS = 90_000
        private const val BEACON_BURST_MS = 5_000L
        private const val MAX_RECONNECT_BACKOFF_MS = 300_000L
        const val MAX_CLIPS = 30
        val MAX_SEND_BYTES = (MAX_FRAME_BYTES - 1024 * 1024).toLong().coerceAtMost(40L * 1024 * 1024)

        val instance: LinkManager get() = PhoneApp.instance.link
    }
}
