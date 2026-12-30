package dev.lizard.desktop

import dev.lizard.ui.ControlApp
import dev.lizard.ui.Screen
import java.awt.EventQueue
import java.io.File

// ai: The desktop's side of the control channel (lizard-ui Control.kt; 2026-12-29, MCP stage B): started by Main.kt where
// ai: LIZARD_CONTROL asks (1 the default port, 47240, or a port), never otherwise. The UI thread is AWT's, Compose
// ai: Desktop's; paths handed in go as the app's own ways in take them: to Send as a broadcast (App.handIn), to Receive
// ai: as its File camera's picks (ReceiveState.openReplays, before Receive is entered, so no other camera starts). No
// ai: window picture: a grab of the screen could take what is not the app's.
class DesktopControl(private val app: App) : ControlApp {
    override val screen get() = app.screen
    override fun go(to: Screen) = app.go(to)
    override val home get() = app.home
    override val send get() = app.sendUi
    override val receive get() = app.receive
    override fun ui(run: () -> Unit) = EventQueue.invokeLater(run)
    override fun receiveStats() = app.recv.raw
    // ai: the sender's stats and the presenter's, the last second's as the native side wrote them
    override fun sendStats() = "{\"sender\":${app.send.senderRaw.ifEmpty { "null" }},\"present\":${app.send.presentRaw.ifEmpty { "null" }}}"
    override fun handIn(paths: List<String>, toSend: Boolean): String? {
        val files = paths.map { File(it).absoluteFile }
        files.firstOrNull { !it.exists() }?.let { return "no such file: ${it.path}" }
        if (files.isEmpty()) return "no paths"
        if (toSend) app.handIn(files, true) else { app.recv.openReplays(files); app.go(Screen.Receive) }
        return null
    }
}
