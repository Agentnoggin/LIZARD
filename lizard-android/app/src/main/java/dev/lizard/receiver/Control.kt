package dev.lizard.receiver

import android.graphics.Bitmap
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.PixelCopy
import dev.lizard.ui.ControlApp
import dev.lizard.ui.HomeHost
import dev.lizard.ui.ReceiveHost
import dev.lizard.ui.SendHost
import dev.lizard.ui.Screen
import java.io.ByteArrayOutputStream
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

// ai: The phone's side of the control channel (lizard-ui Control.kt; 2026-12-29, MCP stage B): started by MainActivity
// ai: where the property debug.lizard.control asks (`adb shell setprop debug.lizard.control 1`: the default port, 47240,
// ai: or a port), never otherwise; on the loopback alone, reached from a PC by `adb forward tcp:47240 tcp:47240`. The
// ai: UI thread the activity's; the window's picture by PixelCopy (the camera's TextureView in it, the sender's
// ai: SurfaceView not). Paths are not handed in: the app reads no other app's files but through the system's pickers.
class AndroidControl(private val a: MainActivity) : ControlApp {
    override val screen get() = a.screen
    override fun go(to: Screen) = a.go(to)
    override val home: HomeHost get() = a.home
    override val send: SendHost get() = a.sendUi
    override val receive: ReceiveHost get() = a.receiveUi
    override fun ui(run: () -> Unit) = a.runOnUiThread(run)
    override fun receiveStats() = a.receive.stats?.toString().orEmpty()
    // ai: the sender's stats and the vsync present's, the last second's
    override fun sendStats() = "{\"sender\":${a.send.senderRaw.ifEmpty { "null" }},\"posted\":${a.send.postRaw.ifEmpty { "null" }}}"
    override fun shot(): ByteArray? {
        val v = a.window.decorView
        if (v.width <= 0 || v.height <= 0) return null
        val bmp = Bitmap.createBitmap(v.width, v.height, Bitmap.Config.ARGB_8888)
        val done = CountDownLatch(1)
        var result = PixelCopy.ERROR_UNKNOWN
        PixelCopy.request(a.window, bmp, { r -> result = r; done.countDown() }, Handler(Looper.getMainLooper()))
        if (!done.await(5, TimeUnit.SECONDS) || result != PixelCopy.SUCCESS) { Log.w(TAG, "control: window picture failed ($result)"); return null }
        return ByteArrayOutputStream().also { bmp.compress(Bitmap.CompressFormat.PNG, 100, it) }.toByteArray()
    }
}
