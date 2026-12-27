package com.example.testingdroidsim

import android.Manifest
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.PackageManager
import android.hardware.camera2.CameraManager
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Message
import android.os.Messenger
import android.os.Process
import android.webkit.WebView
import android.webkit.WebViewClient
import androidx.compose.material3.Button
import androidx.compose.material3.Text
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import androidx.test.uiautomator.By
import androidx.test.uiautomator.UiDevice
import androidx.test.uiautomator.Until
import com.example.testingdroidsim.probe.ProbeLog
import com.example.testingdroidsim.probe.ProbePermissionActivity
import com.example.testingdroidsim.probe.ProbeRemoteService
import com.google.android.gms.common.ConnectionResult
import com.google.android.gms.common.GoogleApiAvailability
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.regex.Pattern

/**
 * One test per droidsim limitation from the "When not to use it" list. Each asserts what a
 * real Android device does. Some need host-side setup first (pm revoke, wm size, a deep link,
 * HOME, network off, a location fix): droidcrate's bench/bench.sh limits does that and then runs one
 * method at a time with `am instrument -e class ...#method`. Run on their own they mostly
 * check the device's default state.
 */
@RunWith(AndroidJUnit4::class)
class LimitsProbeTest {
    private val instr get() = InstrumentationRegistry.getInstrumentation()
    private val ctx: Context get() = instr.targetContext
    private fun events() = ProbeLog.read(ctx)

    /** Harness helper: empties the event log before a host-driven probe. */
    @Test fun resetEvents() = ProbeLog.clear(ctx)

    @Test fun sanity() = assertEquals("com.example.testingdroidsim", ctx.packageName)

    // 1. Google Play services
    @Test fun gmsUsable() {   // asks Google's own library, as apps do: it also checks who signed them
        val gms = GoogleApiAvailability.getInstance()
        val answer = gms.isGooglePlayServicesAvailable(instr.context)
        assertEquals("Google Play services: " + gms.getErrorString(answer), ConnectionResult.SUCCESS, answer)
    }

    // 2a. Runtime permissions: harness ran `pm revoke` first
    @Test fun permissionRevoked() {
        val r = ctx.checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION)
        assertEquals("ACCESS_FINE_LOCATION still granted after pm revoke", PackageManager.PERMISSION_DENIED, r)
    }

    // 2b. Runtime permissions: the system dialog appears (permission still revoked)
    @Test fun permissionDialogShown() {   // it was a part of the package installer before Android 10
        val device = UiDevice.getInstance(instr)
        ctx.startActivity(Intent(ctx, ProbePermissionActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        val shown = device.wait(Until.hasObject(By.pkg(Pattern.compile(".*(permissioncontroller|packageinstaller).*"))), 10_000)
        device.pressBack()
        assertTrue("no permission dialog appeared (events: ${events().takeLast(3)})", shown == true)
    }

    // 3. WebView inside an instrumented test
    private var webView: WebView? = null

    @Test fun webViewInInstrumentation() {
        val latch = CountDownLatch(1)
        var result: String? = null
        var error: Throwable? = null
        instr.runOnMainSync {
            try {
                webView = WebView(ctx).apply {
                    settings.javaScriptEnabled = true
                    webViewClient = object : WebViewClient() {
                        override fun onPageFinished(view: WebView, url: String?) {
                            view.evaluateJavascript("6*7") { result = it; latch.countDown() }
                        }
                    }
                    loadData("<html><body>probe</body></html>", "text/html", "utf-8")
                }
            } catch (t: Throwable) {
                error = t; latch.countDown()
            }
        }
        latch.await(20, TimeUnit.SECONDS)
        error?.let { throw AssertionError("WebView failed: $it", it) }
        assertEquals("evaluateJavascript(6*7)", "42", result)
    }

    // 4. Cross-package UI Automator: after HOME, UI Automator must see another package's UI
    //    (launcherPackageName isn't trusted: native reports Settings' FallbackHome there)
    @Test fun uiAutomatorSeesLauncher() {
        val device = UiDevice.getInstance(instr)
        device.pressHome()
        val end = System.currentTimeMillis() + 10_000
        var seen: String? = null
        while (seen == null && System.currentTimeMillis() < end) {
            val pkg = runCatching { device.currentPackageName }.getOrNull()
            if (pkg != null && pkg != ctx.packageName && device.hasObject(By.pkg(pkg).depth(0))) seen = pkg
            else Thread.sleep(200)
        }
        assertNotNull("no other app's UI visible after pressHome (current: ${runCatching { device.currentPackageName }.getOrNull()})", seen)
    }

    // 5. Network offline: harness started the app, turned the network off, then on again
    @Test fun networkLostRecorded() {
        val ev = events()
        assertTrue("app never saw its network drop (last events: ${ev.takeLast(4)})", ev.any { it == "net lost" })
    }

    // 6. Background lifecycle: open MainActivity, then the home screen; MainActivity must reach STOPPED.
    // Checked in-process so nothing else (e.g. am instrument tearing the app down) can satisfy it.
    @Test fun activityStopsInBackground() {
        ctx.startActivity(Intent(ctx, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        assertTrue("MainActivity never resumed", waitForStage(MainActivity::class.java, Stage.RESUMED))
        val home = Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        runCatching { ctx.startActivity(home) }.onFailure { throw AssertionError("could not open the home screen: $it") }
        assertTrue(
            "MainActivity not STOPPED 10 s after the home screen opened (events: ${events().takeLast(3)})",
            waitForStage(MainActivity::class.java, Stage.STOPPED)
        )
    }

    private fun waitForStage(cls: Class<*>, stage: Stage, timeoutMs: Long = 10_000): Boolean {
        val end = System.currentTimeMillis() + timeoutMs
        while (System.currentTimeMillis() < end) {
            var found = false
            instr.runOnMainSync {
                found = ActivityLifecycleMonitorRegistry.getInstance().getActivitiesInStage(stage).any { cls.isInstance(it) }
            }
            if (found) return true
            Thread.sleep(100)
        }
        return false
    }

    // 7. Deep links: harness ran `am start -a VIEW -d droidcrateprobe://open/42`
    @Test fun deepLinkDelivered() {
        val ev = events()
        assertTrue("deep link never reached ProbeDeepLinkActivity (events: ${ev.takeLast(3)})",
            ev.any { it == "deeplink droidcrateprobe://open/42" })
    }

    // 8. Non-phone sizes: harness ran `wm size 1600x2560` and `wm density 320`
    @Test fun tabletSizeApplied() {
        val sw = ctx.resources.configuration.smallestScreenWidthDp
        assertTrue("smallestScreenWidthDp=$sw after wm size 1600x2560, density 320 (want >= 600)", sw >= 600)
    }

    // 9. Multi-process: a service in android:process=":remote"
    @Test fun remoteProcessService() {
        val latch = CountDownLatch(1)
        var remotePid = -1
        val reply = Messenger(Handler(Looper.getMainLooper()) { msg -> remotePid = msg.arg1; latch.countDown(); true })
        val conn = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName, binder: IBinder) {
                Messenger(binder).send(Message.obtain().apply { replyTo = reply })
            }
            override fun onServiceDisconnected(name: ComponentName) {}
        }
        val bound = ctx.bindService(Intent(ctx, ProbeRemoteService::class.java), conn, Context.BIND_AUTO_CREATE)
        assertTrue("bindService returned false", bound)
        latch.await(15, TimeUnit.SECONDS)
        runCatching { ctx.unbindService(conn) }
        assertTrue("no reply from the :remote service", remotePid > 0)
        assertNotEquals("service ran in the test's own process", Process.myPid(), remotePid)
    }

    // 10. Camera
    @Test fun cameraPresent() {
        val ids = runCatching { ctx.getSystemService(CameraManager::class.java).cameraIdList.toList() }
            .getOrElse { throw AssertionError("cameraIdList threw $it") }
        assertTrue("no cameras", ids.isNotEmpty())
    }

    // 11. Location: while this waits, the harness sets 52.2297, 21.0122 with the backend's own tool
    @Test fun mockLocationDelivered() {
        // Foreground-only location access: a bare instrumentation process counts as background
        // and gets no fixes, so put an activity on screen first.
        ctx.startActivity(Intent(ctx, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        waitForStage(MainActivity::class.java, Stage.RESUMED)
        val lm = ctx.getSystemService(LocationManager::class.java)
        val target = Location("target").apply { latitude = 52.2297; longitude = 21.0122 }
        val latch = CountDownLatch(1)
        var got: Location? = null
        fun offer(l: Location?) {
            if (l != null && got == null && l.distanceTo(target) < 1000) { got = l; latch.countDown() }
        }
        val listener = LocationListener { offer(it) }
        val providers = lm.getProviders(true)
        providers.forEach { offer(lm.getLastKnownLocation(it)) }
        instr.runOnMainSync {
            providers.forEach { lm.requestLocationUpdates(it, 0L, 0f, listener, Looper.getMainLooper()) }
        }
        latch.await(20, TimeUnit.SECONDS)
        instr.runOnMainSync { lm.removeUpdates(listener) }
        assertNotNull("no fix near 52.2297,21.0122 from providers $providers", got)
    }
}

/** Compose UI test with a real click (the gist saw InputManager.getInstance failures in one app). */
@RunWith(AndroidJUnit4::class)
class ComposeProbeTest {
    @get:Rule val rule = createComposeRule()

    @Test fun composeClick() {
        var clicks = 0
        rule.setContent { Button(onClick = { clicks++ }) { Text("Tap probe") } }
        rule.onNodeWithText("Tap probe").performClick()
        rule.runOnIdle { assertEquals(1, clicks) }
    }
}
