package app.feathercast.phone

import android.app.Notification
import android.app.PendingIntent
import android.app.RemoteInput
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.Canvas
import android.os.Bundle
import android.service.notification.NotificationListenerService
import android.service.notification.StatusBarNotification
import android.util.Log
import android.util.LruCache
import androidx.core.app.NotificationManagerCompat
import app.feathercast.protocol.ActionInfo
import app.feathercast.protocol.PhoneMessages
import app.feathercast.protocol.message
import kotlinx.coroutines.CoroutineExceptionHandler
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.launch
import kotlinx.serialization.json.put
import java.io.ByteArrayOutputStream
import java.util.concurrent.ConcurrentHashMap

/** Forwards phone notifications (messages, mail, …) to the PC. */
class NotifyListener : NotificationListenerService() {
    private val iconCache = LruCache<String, ByteArray>(48)
    private val labelCache = LruCache<String, String>(128)
    private val actions = ConcurrentHashMap<String, Array<Notification.Action>>()
    // Post time of each notification sent to the PC, by key. Only the worker uses
    // these two, so the PC alerts once per post, also across reconnects.
    private val forwarded = HashMap<String, Long>()
    private var snapshotSent = false

    override fun onListenerConnected() {
        active = this
        sendSnapshot()
        if (LinkManager.instance.isConnected) MediaWatcher.start(applicationContext)
        LinkManager.instance.refreshStatus()  // notification actions work again
    }

    override fun onListenerDisconnected() {
        if (active === this) active = null
        LinkManager.instance.refreshStatus()
        // The system unbinds listeners after app updates or under memory
        // pressure; ask to be bound again while access is still granted.
        if (hasAccess(this)) {
            try {
                NotificationListenerService.requestRebind(component(this))
            } catch (_: Exception) {
            }
        }
    }

    override fun onDestroy() {
        if (active === this) active = null
        super.onDestroy()
    }

    override fun onNotificationPosted(sbn: StatusBarNotification) {
        if (!forwardingEnabled() || !shouldForward(sbn)) return
        worker.launch {
            // An update the app posts as "only alert once" stays quiet on the PC too.
            val quietUpdate = sbn.key in forwarded &&
                (sbn.notification.flags and Notification.FLAG_ONLY_ALERT_ONCE) != 0
            post(sbn, alert = !quietUpdate)
        }
    }

    override fun onNotificationRemoved(sbn: StatusBarNotification) {
        // Always clean up on the same serialized worker as post(), even when offline
        // or when extras changed, so PendingIntents never leak and PC ghosts are cleared.
        val key = sbn.key
        worker.launch {
            actions.remove(key)
            val wasForwarded = forwarded.remove(key) != null
            if (wasForwarded && forwardingEnabled()) {
                LinkManager.instance.send(message("notification.removed") { put("key", key) })
            }
        }
    }

    private fun forwardingEnabled(): Boolean =
        PhoneApp.instance.store.sendNotifications && LinkManager.instance.isConnected

    private fun shouldForward(sbn: StatusBarNotification): Boolean {
        val notification = sbn.notification
        if (sbn.packageName == packageName) return false
        if (sbn.isOngoing) return false
        if (notification.flags and Notification.FLAG_GROUP_SUMMARY != 0) return false
        val extras = notification.extras
        val title = extras.getCharSequence(Notification.EXTRA_TITLE)
        val text = extras.getCharSequence(Notification.EXTRA_TEXT)
        return !title.isNullOrBlank() || !text.isNullOrBlank()
    }

    private fun post(sbn: StatusBarNotification, alert: Boolean) {
        if (!forwardingEnabled()) return
        val extras = sbn.notification.extras
        val title = extras.getCharSequence(Notification.EXTRA_TITLE)?.toString().orEmpty()
        val text = (extras.getCharSequence(Notification.EXTRA_BIG_TEXT)
            ?: extras.getCharSequence(Notification.EXTRA_TEXT))?.toString().orEmpty()
        val list: Array<Notification.Action> = sbn.notification.actions?.filterNotNull()?.toTypedArray() ?: emptyArray()
        if (list.isEmpty()) actions.remove(sbn.key) else actions[sbn.key] = list
        val infos = list.mapIndexedNotNull { index, action ->
            val label = action.title?.toString().orEmpty()
            val inputs = action.remoteInputs.orEmpty()
            val hasFreeForm = inputs.any { it.allowFreeFormInput }
            if (label.isBlank() || action.actionIntent == null || (inputs.isNotEmpty() && !hasFreeForm)) null
            else ActionInfo(index, label.safeTake(40), hasFreeForm)
        }
        val sent = LinkManager.instance.send(
            PhoneMessages.notificationPosted(
                sbn.key, sbn.packageName, appLabel(sbn.packageName), title.safeTake(200), text.safeTake(1000), sbn.postTime, infos,
                alert,
            ),
            appIcon(sbn.packageName),
        )
        if (sent) forwarded[sbn.key] = sbn.postTime
    }

    /** Runs a notification button; [text] fills its reply field, if any. */
    fun runAction(key: String, index: Int, text: String) {
        val action = actions[key]?.getOrNull(index) ?: return
        val intent = action.actionIntent ?: return
        val fillIn = Intent()
        val inputs = action.remoteInputs.orEmpty()
        if (inputs.isNotEmpty()) {
            val freeForm = inputs.filter { it.allowFreeFormInput }.toTypedArray()
            if (freeForm.isEmpty() || text.isEmpty()) return
            val results = Bundle()
            freeForm.forEach { results.putCharSequence(it.resultKey, text) }
            RemoteInput.addResultsToIntent(freeForm, fillIn, results)
        }
        try {
            intent.send(this, 0, fillIn)
        } catch (_: PendingIntent.CanceledException) {
        }
    }

    private fun String.safeTake(limit: Int): String {
        if (length <= limit) return this
        var end = limit
        if (end > 0 && Character.isHighSurrogate(this[end - 1])) end--
        return substring(0, end)
    }

    private fun appLabel(pkg: String): String {
        labelCache.get(pkg)?.let { return it }
        val resolved = try {
            packageManager.getApplicationLabel(packageManager.getApplicationInfo(pkg, 0)).toString()
        } catch (_: Exception) {
            pkg
        }
        labelCache.put(pkg, resolved)
        return resolved
    }

    private fun appIcon(pkg: String): ByteArray {
        iconCache.get(pkg)?.let { return it }
        val encoded = try {
            val drawable = packageManager.getApplicationIcon(pkg)
            val size = 64
            val bitmap = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888)
            try {
                val canvas = Canvas(bitmap)
                drawable.setBounds(0, 0, size, size)
                drawable.draw(canvas)
                ByteArrayOutputStream().also { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }.toByteArray()
            } finally {
                bitmap.recycle()
            }
        } catch (_: Exception) {
            ByteArray(0)
        }
        iconCache.put(pkg, encoded)
        return encoded
    }

    private fun snapshot() {
        if (!forwardingEnabled()) return
        actions.clear()
        LinkManager.instance.send(message("notifications.reset"))
        val current = try {
            activeNotifications ?: emptyArray()
        } catch (_: Exception) {
            emptyArray()
        }
        // Only posts the PC was not sent yet (they arrived while the link was down)
        // alert. The first snapshot of this listener cannot tell, so it is quiet.
        val shown = HashMap(forwarded)
        val announce = snapshotSent
        snapshotSent = true
        forwarded.clear()
        current.filter(::shouldForward).sortedBy { it.postTime }.takeLast(50).forEach {
            post(it, alert = announce && shown[it.key] != it.postTime)
        }
    }

    fun dismissKey(key: String) {
        try {
            cancelNotification(key)
        } catch (_: Exception) {
        }
    }

    companion object {
        @Volatile private var active: NotifyListener? = null
        private val worker = CoroutineScope(
            SupervisorJob() + Dispatchers.IO.limitedParallelism(1) +
                CoroutineExceptionHandler { _, error -> Log.w("FeatherCast", "Notification worker failed", error) },
        )

        fun hasAccess(context: Context): Boolean =
            NotificationManagerCompat.getEnabledListenerPackages(context).contains(context.packageName)

        fun component(context: Context) = ComponentName(context, NotifyListener::class.java)

        /** True while the system has the listener bound, so dismissing and actions work. */
        fun connected(): Boolean = active != null

        /** Resends all current notifications, e.g. right after connecting. */
        fun sendSnapshot() {
            val listener = active ?: return
            if (!listener.forwardingEnabled()) return
            worker.launch { listener.snapshot() }
        }

        fun clearOnPc() {
            worker.launch { LinkManager.instance.send(message("notifications.reset")) }
        }

        fun dismiss(key: String) {
            if (key.isNotEmpty() && PhoneApp.instance.store.sendNotifications) active?.dismissKey(key)
        }

        fun performAction(key: String, index: Int, text: String) {
            val listener = active ?: return
            if (key.isEmpty() || index < 0 || !PhoneApp.instance.store.sendNotifications) return
            worker.launch { listener.runAction(key, index, text) }
        }
    }
}
