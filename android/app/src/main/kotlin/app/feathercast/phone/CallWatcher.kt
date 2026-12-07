package app.feathercast.phone

import android.Manifest
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.media.AudioManager
import android.os.Build
import android.telecom.TelecomManager
import android.telephony.TelephonyManager
import android.util.Log
import app.feathercast.protocol.CallState
import app.feathercast.protocol.PhoneMessages
import kotlinx.coroutines.CoroutineExceptionHandler
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.launch

/** Tells the PC about incoming calls; the PC can reject or silence them. */
object CallWatcher {
    /**
     * READ_PHONE_STATE is required. The call log and ANSWER_PHONE_CALLS (reject or silence from
     * the PC) and READ_CONTACTS (the caller's name) are used for the matching call features;
     * the user is told so before the permissions are requested.
     */
    val permissions = buildList {
        add(Manifest.permission.READ_PHONE_STATE)
        add(Manifest.permission.READ_CALL_LOG)
        add(Manifest.permission.READ_CONTACTS)
        if (Build.VERSION.SDK_INT >= 28) add(Manifest.permission.ANSWER_PHONE_CALLS)
    }.toTypedArray()

    private val worker = CoroutineScope(
        SupervisorJob() + Dispatchers.IO.limitedParallelism(1) +
            CoroutineExceptionHandler { _, error -> Log.w("FeatherCast", "Call worker failed", error) },
    )
    private var state = CallState.Idle
    private var number = ""
    private var dispatchSeq = 0L

    fun hasPermission(context: Context): Boolean =
        context.checkSelfPermission(Manifest.permission.READ_PHONE_STATE) == PackageManager.PERMISSION_GRANTED

    val active: Boolean
        get() = PhoneApp.instance.store.callAlerts && hasPermission(PhoneApp.instance)

    fun onPhoneState(context: Context, extraState: String?, extraNumber: String?) {
        val dispatch = synchronized(this) {
            val next = when (extraState) {
                TelephonyManager.EXTRA_STATE_RINGING -> CallState.Ringing
                TelephonyManager.EXTRA_STATE_OFFHOOK -> CallState.Active
                else -> CallState.Idle
            }
            // Android sends the broadcast twice when the app may read the number.
            val nextNumber = extraNumber?.takeIf { it.isNotEmpty() } ?: if (next == state) number else ""
            if (next == state && nextNumber == number) return
            state = next
            number = nextNumber
            val seq = ++dispatchSeq
            if (next != CallState.Ringing) restoreRinger(context)
            if (!active) return
            Triple(next, nextNumber, seq)
        }
        val app = context.applicationContext
        worker.launch {
            val name = SmsBridge.contactName(app, dispatch.second)
            val current = synchronized(this@CallWatcher) { dispatch.third == dispatchSeq }
            if (current) {
                LinkManager.instance.send(PhoneMessages.callState(dispatch.first, dispatch.second, name))
            }
        }
    }

    /** Resends the current call, e.g. right after connecting. */
    fun sendSnapshot() {
        val dispatch = synchronized(this) {
            if (!active || state == CallState.Idle) return
            Triple(state, number, dispatchSeq)
        }
        worker.launch {
            val name = SmsBridge.contactName(PhoneApp.instance, dispatch.second)
            val current = synchronized(this@CallWatcher) { dispatch.third == dispatchSeq }
            if (current) {
                LinkManager.instance.send(PhoneMessages.callState(dispatch.first, dispatch.second, name))
            }
        }
    }

    /**
     * Rejects the ringing call only. endCall() hangs up the call in progress when
     * nothing rings, so a request that arrives after the call was answered must not reach it.
     */
    @Synchronized
    fun reject(context: Context) {
        if (state != CallState.Ringing || ringingNow(context) == false) return
        if (Build.VERSION.SDK_INT < 28 ||
            context.checkSelfPermission(Manifest.permission.ANSWER_PHONE_CALLS) != PackageManager.PERMISSION_GRANTED
        ) {
            silence(context)
            return
        }
        try {
            @Suppress("DEPRECATION")
            context.getSystemService(TelecomManager::class.java)?.endCall()
        } catch (_: SecurityException) {
        }
    }

    /** Silences the ringing call only; a late request must not mute the next call. */
    @Synchronized
    fun silence(context: Context) {
        if (state != CallState.Ringing) return
        val store = PhoneApp.instance.store
        val audio = context.getSystemService(AudioManager::class.java) ?: return
        if (store.silencedRingerMode >= 0) return
        val mode = audio.ringerMode
        try {
            audio.adjustStreamVolume(AudioManager.STREAM_RING, AudioManager.ADJUST_MUTE, 0)
            store.silencedRingerMode = mode
        } catch (_: SecurityException) {
            // Muting may count as a Do Not Disturb change; vibrate-only is always allowed.
            try {
                audio.ringerMode = AudioManager.RINGER_MODE_VIBRATE
                store.silencedRingerMode = mode
            } catch (_: SecurityException) {
            }
        }
    }

    /** Restores a ringer that an earlier process silenced, unless a call is ringing right now. */
    @Synchronized
    fun restoreAfterRestart(context: Context) {
        if (ringingNow(context) != true) restoreRinger(context)
    }

    /** Whether a call rings right now, or null when the phone state cannot be read. */
    private fun ringingNow(context: Context): Boolean? = try {
        @Suppress("DEPRECATION")
        context.getSystemService(TelephonyManager::class.java)?.let { it.callState == TelephonyManager.CALL_STATE_RINGING }
    } catch (_: SecurityException) {
        null
    }

    private fun restoreRinger(context: Context) {
        val store = PhoneApp.instance.store
        val mode = store.silencedRingerMode.takeIf { it >= 0 } ?: return
        store.silencedRingerMode = -1
        val audio = context.getSystemService(AudioManager::class.java) ?: return
        try {
            audio.adjustStreamVolume(AudioManager.STREAM_RING, AudioManager.ADJUST_UNMUTE, 0)
            if (audio.ringerMode != mode) audio.ringerMode = mode
        } catch (_: SecurityException) {
        }
    }
}

class CallReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        if (intent.action != TelephonyManager.ACTION_PHONE_STATE_CHANGED) return
        @Suppress("DEPRECATION")
        CallWatcher.onPhoneState(
            context.applicationContext,
            intent.getStringExtra(TelephonyManager.EXTRA_STATE),
            intent.getStringExtra(TelephonyManager.EXTRA_INCOMING_NUMBER),
        )
    }
}
