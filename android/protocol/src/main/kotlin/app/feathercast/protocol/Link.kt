package app.feathercast.protocol

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonObjectBuilder
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import java.io.BufferedOutputStream
import java.io.Closeable
import java.io.DataInputStream
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.net.URI
import java.net.URLDecoder

class LinkException(val code: String, message: String) : IOException(message)

/** Builds a JSON message with a `type` field. */
fun message(type: String, block: JsonObjectBuilder.() -> Unit = {}): String =
    buildJsonObject {
        put("type", type)
        block()
    }.toString()

fun parseJson(text: String): JsonObject? =
    try {
        Json.parseToJsonElement(text) as? JsonObject
    } catch (_: Exception) {
        null
    }

fun JsonObject.str(key: String): String =
    (this[key] as? JsonPrimitive)?.takeIf { it.isString }?.content ?: ""

fun JsonObject.long(key: String, fallback: Long = 0): Long =
    (this[key] as? JsonPrimitive)?.content?.toLongOrNull() ?: fallback

/** Contents of the pairing QR code shown by FeatherCast on the PC. */
data class PairingInvite(
    val pcName: String,
    val pcId: String,
    val hosts: List<String>,
    val port: Int,
    val pcPublicKey: ByteArray,
    val token: ByteArray,
) {
    companion object {
        fun parse(text: String): PairingInvite? {
            val uri = try {
                URI(text.trim())
            } catch (_: Exception) {
                return null
            }
            if (uri.scheme != "feathercast" || uri.host != "pair") return null
            val query = uri.rawQuery ?: return null
            val params = try {
                query.split('&').mapNotNull {
                    val eq = it.indexOf('=')
                    if (eq <= 0) null
                    else it.substring(0, eq) to URLDecoder.decode(it.substring(eq + 1), "UTF-8")
                }.toMap()
            } catch (_: IllegalArgumentException) {
                return null
            }
            if (params["v"] != PROTOCOL_VERSION.toString()) return null
            val key = Base64Url.decode(params["k"] ?: return null) ?: return null
            val token = Base64Url.decode(params["t"] ?: return null) ?: return null
            // Only local network addresses: a pairing link must never point the phone at the internet.
            val hosts = (params["h"] ?: "").split(',').map { it.trim() }.filter { isLocalNetworkHost(it) }
            val port = params["p"]?.toIntOrNull() ?: DEFAULT_PORT
            if (key.size != 65 || key[0] != 4.toByte() || token.size != 16 ||
                hosts.isEmpty() || port !in 1..65535) return null
            return PairingInvite(params["n"] ?: "PC", params["id"] ?: "", hosts, port, key, token)
        }
    }
}

/**
 * True for loopback, link-local and private IP literals. Host names are rejected, so this
 * never resolves DNS.
 */
fun isLocalNetworkHost(host: String): Boolean {
    ipv4Octets(host)?.let { (a, b) ->
        return a == 10 || a == 127 || (a == 172 && b in 16..31) || (a == 192 && b == 168) || (a == 169 && b == 254)
    }
    val groups = ipv6Groups(host.removeSurrounding("[", "]").substringBefore('%')) ?: return false
    return (groups.subList(0, 7).all { it == 0 } && groups[7] == 1) || // ::1
        (groups[0] and 0xffc0) == 0xfe80 || // fe80::/10 link-local
        (groups[0] and 0xfe00) == 0xfc00 // fc00::/7 unique local
}

/** The first two octets of a dotted-quad IPv4 literal without leading zeros. */
private fun ipv4Octets(host: String): Pair<Int, Int>? {
    val parts = host.split('.')
    if (parts.size != 4) return null
    val octets = parts.map { part ->
        if (part.isEmpty() || part.length > 3 || !part.all { it in '0'..'9' } || (part.length > 1 && part[0] == '0')) return null
        part.toInt().takeIf { it <= 255 } ?: return null
    }
    return octets[0] to octets[1]
}

/** The eight 16-bit groups of a hexadecimal IPv6 literal (no embedded IPv4 form). */
private fun ipv6Groups(host: String): List<Int>? {
    if (host.isEmpty() || !host.all { it == ':' || Character.digit(it, 16) >= 0 }) return null
    fun groups(text: String): List<Int>? = if (text.isEmpty()) emptyList() else text.split(':').map {
        if (it.isEmpty() || it.length > 4) return null
        it.toInt(16)
    }
    val halves = host.split("::")
    return when (halves.size) {
        1 -> groups(host)?.takeIf { it.size == 8 }
        2 -> {
            val head = groups(halves[0]) ?: return null
            val tail = groups(halves[1]) ?: return null
            if (head.size + tail.size > 7) null else head + List(8 - head.size - tail.size) { 0 } + tail
        }
        else -> null
    }
}

data class PairResult(val pcId: String, val pcName: String, val linkKey: ByteArray, val host: String)

private fun openSocket(host: String, port: Int, timeoutMs: Int): Socket {
    val socket = Socket()
    try {
        socket.tcpNoDelay = true
        socket.connect(InetSocketAddress(host, port), timeoutMs)
        socket.soTimeout = timeoutMs
        return socket
    } catch (error: Exception) {
        socket.close()
        throw error
    }
}

/** Writes `[u32 BE length][body]` without copying the body into a second buffer. */
private fun writeFrame(out: OutputStream, body: ByteArray) {
    require(body.size <= MAX_FRAME_BYTES) { "Frame too large" }
    val header = u32(body.size)
    if (body.size > 60 * 1024) {
        // Seed the buffer with header + first slice so BufferedOutputStream never flushes a 4-byte packet.
        val head = 60 * 1024
        out.write(header)
        out.write(body, 0, head)
        out.write(body, head, body.size - head)
    } else {
        out.write(header)
        out.write(body)
    }
    out.flush()
}

private fun readFrame(input: DataInputStream, maxBytes: Int = MAX_FRAME_BYTES): ByteArray {
    val length = input.readInt().toLong() and 0xffffffffL
    if (length > maxBytes) throw IOException("Frame too large")
    val body = ByteArray(length.toInt())
    input.readFully(body)
    return body
}

private fun readPlain(input: DataInputStream): JsonObject {
    val root = parseJson(String(readFrame(input, MAX_HANDSHAKE_BYTES), Charsets.UTF_8))
        ?: throw IOException("Malformed reply")
    if (root.str("type") == "error") {
        throw LinkException(root.str("code"), root.str("message").ifEmpty { "The PC refused the connection." })
    }
    return root
}

object Pairing {
    /** Pairs with the PC from a scanned invite; tries every advertised address. */
    fun pair(invite: PairingInvite, deviceId: String, deviceName: String, timeoutMs: Int = 4000): PairResult {
        var lastError: IOException = IOException("The PC could not be reached.")
        for (host in invite.hosts) {
            val socket = try {
                openSocket(host, invite.port, timeoutMs)
            } catch (error: IOException) {
                lastError = error
                continue
            }
            socket.use {
                val keys = EcdhKeyPair.generate()
                val proof = Crypto.hmacSha256(
                    invite.token, concat(Labels.PAIR_PROOF.utf8(), keys.publicKey, invite.pcPublicKey),
                )
                writeFrame(socket.getOutputStream(), message("pair") {
                    put("deviceId", deviceId)
                    put("name", deviceName)
                    put("pub", Base64Url.encode(keys.publicKey))
                    put("proof", Base64Url.encode(proof))
                }.utf8())
                val reply = readPlain(DataInputStream(socket.getInputStream()))
                if (reply.str("type") != "paired") throw IOException("Unexpected reply from the PC.")
                val shared = keys.agree(invite.pcPublicKey) ?: throw IOException("Invalid PC key.")
                val linkKey = Crypto.hkdf(shared, invite.token, Labels.LINK_KEY_INFO, 32)
                val expected = Crypto.hmacSha256(linkKey, concat(Labels.PAIRED_PROOF.utf8(), keys.publicKey))
                val confirm = Base64Url.decode(reply.str("proof")) ?: ByteArray(0)
                if (!Crypto.constantTimeEquals(expected, confirm)) {
                    throw LinkException("bad-proof", "The PC could not be verified.")
                }
                return PairResult(
                    reply.str("pcId").ifEmpty { invite.pcId },
                    reply.str("pcName").ifEmpty { invite.pcName },
                    linkKey,
                    host,
                )
            }
        }
        throw lastError
    }
}

/** An authenticated, encrypted connection to FeatherCast on the PC. */
class LinkSession private constructor(
    private val socket: Socket,
    sendKey: ByteArray,
    recvKey: ByteArray,
    val pcName: String,
    val host: String,
    val fileStreamSupported: Boolean = false,
    /** The PC understands photo.full answers that only carry an error. */
    val photoErrorsSupported: Boolean = false,
) : Closeable {
    private val input: InputStream = socket.getInputStream()
    private val dataInput = DataInputStream(input)
    private val output: OutputStream = BufferedOutputStream(socket.getOutputStream(), 64 * 1024)
    private val sendCipher = AesGcmCipher(sendKey)
    private val recvCipher = AesGcmCipher(recvKey)
    private var sendCounter = 0L
    private var recvCounter = 0L
    private val sendLock = Any()
    @Volatile private var lastReceiveNanos: Long = System.nanoTime()

    /** Milliseconds elapsed since the last frame was received on this session. */
    fun idleSinceReceiveMillis(): Long = ((System.nanoTime() - lastReceiveNanos) / 1_000_000L).coerceAtLeast(0L)

    fun send(json: String, binary: ByteArray = ByteArray(0), binarySize: Int = binary.size) {
        synchronized(sendLock) {
            val payload = packPayload(json, binary, binarySize)
            val sealed = sendCipher.encrypt(counterNonce(sendCounter++), payload)
            writeFrame(output, sealed)
        }
    }

    /** Blocks until the next message arrives; throws on disconnect or tampering. */
    fun receive(maxBytes: Int = MAX_FRAME_BYTES): Payload {
        val frame = readFrame(dataInput, maxBytes)
        val plain = recvCipher.decrypt(counterNonce(recvCounter++), frame)
            ?: throw IOException("Could not decrypt a message from the PC.")
        lastReceiveNanos = System.nanoTime()
        return unpackPayload(plain) ?: throw IOException("Malformed message from the PC.")
    }

    fun setReadTimeout(ms: Int) {
        socket.soTimeout = ms
    }

    override fun close() {
        try {
            socket.close()
        } catch (_: IOException) {
        }
    }

    companion object {
        fun connect(host: String, port: Int, deviceId: String, linkKey: ByteArray, timeoutMs: Int = 4000,
                    screenSessionId: String = ""): LinkSession {
            val socket = openSocket(host, port, timeoutMs)
            try {
                val input = DataInputStream(socket.getInputStream())
                val output = socket.getOutputStream()
                val phoneNonce = Crypto.randomBytes(16)
                writeFrame(output, message("hello") {
                    put("deviceId", deviceId)
                    put("nonce", Base64Url.encode(phoneNonce))
                    if (screenSessionId.isNotEmpty()) put("screen", screenSessionId)
                }.utf8())
                val challenge = readPlain(input)
                val pcNonce = Base64Url.decode(challenge.str("nonce"))
                if (challenge.str("type") != "challenge" || pcNonce == null || pcNonce.size != 16) {
                    throw IOException("Unexpected reply from the PC.")
                }
                val mac = Crypto.hmacSha256(linkKey, concat(Labels.PHONE_AUTH.utf8(), phoneNonce, pcNonce))
                writeFrame(output, message("auth") { put("mac", Base64Url.encode(mac)) }.utf8())
                val welcome = readPlain(input)
                val expected = Crypto.hmacSha256(linkKey, concat(Labels.PC_AUTH.utf8(), phoneNonce, pcNonce))
                val pcMac = Base64Url.decode(welcome.str("mac")) ?: ByteArray(0)
                if (welcome.str("type") != "welcome" || !Crypto.constantTimeEquals(expected, pcMac)) {
                    throw LinkException("bad-auth", "The PC could not be verified.")
                }
                val salt = concat(phoneNonce, pcNonce)
                return LinkSession(
                    socket,
                    Crypto.hkdf(linkKey, salt, Labels.PHONE_TO_PC, 32),
                    Crypto.hkdf(linkKey, salt, Labels.PC_TO_PHONE, 32),
                    welcome.str("pcName").ifEmpty { challenge.str("pcName") },
                    host,
                    (welcome["fileStream"] as? kotlinx.serialization.json.JsonPrimitive)?.content == "true",
                    (welcome["photoErrors"] as? kotlinx.serialization.json.JsonPrimitive)?.content == "true",
                )
            } catch (error: Exception) {
                socket.close()
                throw error
            }
        }
    }
}

/** Parses a UDP beacon `FCAST1 <pcId> <port>`. */
data class Beacon(val pcId: String, val port: Int) {
    companion object {
        fun parse(text: String): Beacon? {
            val parts = text.trim().split(' ')
            if (parts.size < 3 || parts[0] != BEACON_PREFIX) return null
            val port = parts[2].toIntOrNull() ?: return null
            if (port !in 1..65535 || parts[1].isEmpty()) return null
            return Beacon(parts[1], port)
        }
    }
}
