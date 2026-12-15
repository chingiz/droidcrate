package com.example.testingdroidsim.probe

import android.Manifest
import android.app.Activity
import android.app.Application
import android.app.Service
import android.content.ContentProvider
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.database.Cursor
import android.net.ConnectivityManager
import android.net.Network
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Message
import android.os.Messenger
import android.os.Process
import java.io.File

/** Append-only event log in the app's files dir, read back by LimitsProbeTest. */
object ProbeLog {
    private const val NAME = "probe-events.log"
    private fun file(ctx: Context) = File(ctx.applicationContext.filesDir, NAME)

    @Synchronized
    fun append(ctx: Context, line: String) = file(ctx).appendText(line + "\n")

    @Synchronized
    fun read(ctx: Context): List<String> =
        file(ctx).takeIf { it.exists() }?.readLines()?.filter { it.isNotBlank() } ?: emptyList()

    @Synchronized
    fun clear(ctx: Context) {
        file(ctx).delete()
    }
}

/** Starts with the app process: records activity lifecycle and default-network changes. */
class ProbeInitProvider : ContentProvider() {
    override fun onCreate(): Boolean {
        val app = context!!.applicationContext as Application
        ProbeLog.append(app, "process start ${Process.myPid()}")
        app.registerActivityLifecycleCallbacks(object : Application.ActivityLifecycleCallbacks {
            fun rec(a: Activity, e: String) = ProbeLog.append(app, "${a.javaClass.simpleName} $e")
            override fun onActivityCreated(a: Activity, b: Bundle?) = rec(a, "onCreate")
            override fun onActivityStarted(a: Activity) = rec(a, "onStart")
            override fun onActivityResumed(a: Activity) = rec(a, "onResume")
            override fun onActivityPaused(a: Activity) = rec(a, "onPause")
            override fun onActivityStopped(a: Activity) = rec(a, "onStop")
            override fun onActivitySaveInstanceState(a: Activity, b: Bundle) {}
            override fun onActivityDestroyed(a: Activity) = rec(a, "onDestroy")
        })
        runCatching {
            app.getSystemService(ConnectivityManager::class.java)
                .registerDefaultNetworkCallback(object : ConnectivityManager.NetworkCallback() {
                    override fun onAvailable(network: Network) = ProbeLog.append(app, "net available")
                    override fun onLost(network: Network) = ProbeLog.append(app, "net lost")
                })
        }.onFailure { ProbeLog.append(app, "net callback failed: $it") }
        return true
    }

    override fun query(u: Uri, p: Array<out String>?, s: String?, a: Array<out String>?, o: String?): Cursor? = null
    override fun getType(u: Uri): String? = null
    override fun insert(u: Uri, v: ContentValues?): Uri? = null
    override fun delete(u: Uri, s: String?, a: Array<out String>?) = 0
    override fun update(u: Uri, v: ContentValues?, s: String?, a: Array<out String>?) = 0
}

/** Target of droidcrateprobe://open/... deep links. */
class ProbeDeepLinkActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        ProbeLog.append(this, "deeplink ${intent?.data}")
        finish()
    }
}

/** Asks for location at runtime, so a real device shows the permission dialog. */
class ProbePermissionActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        ProbeLog.append(this, "permission request")
        requestPermissions(
            arrayOf(Manifest.permission.ACCESS_FINE_LOCATION, Manifest.permission.ACCESS_COARSE_LOCATION), 1
        )
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        ProbeLog.append(this, "permission result ${grantResults.joinToString()}")
        finish()
    }
}

/** Runs in the :remote process and answers each message with its own pid. */
class ProbeRemoteService : Service() {
    private val messenger = Messenger(Handler(Looper.getMainLooper()) { msg ->
        msg.replyTo?.send(Message.obtain().apply { arg1 = Process.myPid() })
        true
    })

    override fun onBind(intent: Intent): IBinder = messenger.binder
}
