package dev.lizard.ui

import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.put
import kotlinx.serialization.json.putJsonArray
import java.io.BufferedReader
import java.io.InputStreamReader
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.util.Base64
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

// ai: The apps' control channel (2026-12-29, MCP stage B): a developer's way to drive either app as a user would, from a
// ai: program (liblizard's lizard_mcp, its app_* tools). Off unless the app is started with it asked for (the desktop's
// ai: LIZARD_CONTROL, the phone's debug.lizard.control property); bound to the loopback alone (the phone's reached over
// ai: `adb forward`). It acts through the hosts the screens draw (HomeHost, SendHost, ReceiveHost) and the settings as
// ai: data (Setting): a set calls the setting's own choose, a press the button's own action, on the UI thread, so a
// ai: command does what the tap does and the screens show it.
// ai: Protocol: one JSON object a line each way. Requests: {"op": "state"}, {"op": "go", "screen": "home|send|receive"},
// ai: {"op": "set", "title": <a setting's title>, "value": ...}, {"op": "press", "what": ...}, {"op": "stats"},
// ai: {"op": "shot"}, {"op": "files", "paths": [...], "to": "send|receive"}. Answers {"ok": true, ...} or
// ai: {"ok": false, "error": <why>}.
const val CONTROL_PORT = 47240

// ai: What an app hands the channel: its screen and hosts, its UI thread, the raw stats JSON of its receive session and
// ai: its sender ("" where none), a PNG of its window where the platform can take one, paths handed in as its own ways
// ai: in hand them (null where it has none)
interface ControlApp {
    val screen: Screen
    fun go(to: Screen)
    val home: HomeHost
    val send: SendHost
    val receive: ReceiveHost
    fun ui(run: () -> Unit)
    fun receiveStats(): String
    fun sendStats(): String
    fun shot(): ByteArray? = null
    fun handIn(paths: List<String>, toSend: Boolean): String? = "not on this platform"
}

object Control {
    @Volatile private var server: ServerSocket? = null

    // ai: the port asked: "" or unset none; "1" or "on" the default; a number that port
    fun portOf(asked: String?): Int? = when (val a = asked?.trim().orEmpty()) {
        "", "0", "off" -> null
        "1", "on" -> CONTROL_PORT
        else -> a.toIntOrNull()?.takeIf { it in 1..65535 }
    }

    // ai: the app the channel acts on: the newest one handed in (an Android activity made again replaces its old self)
    @Volatile private var current: ControlApp? = null

    // ai: starts the channel once a process on `port`, and acts on `app` from now on; a port refused said through `log`
    @Synchronized fun start(app: ControlApp, port: Int, log: (String) -> Unit) {
        current = app
        if (server != null) return
        val s = try { ServerSocket(port, 4, InetAddress.getLoopbackAddress()) } catch (e: Exception) { log("control: not started on $port: ${e.message}"); return }
        server = s
        log("control: listening on 127.0.0.1:$port")
        Thread({
            while (!s.isClosed) {
                val c = try { s.accept() } catch (_: Exception) { break }
                Thread({ serve(c) }, "lizard-control-client").apply { isDaemon = true }.start()
            }
        }, "lizard-control").apply { isDaemon = true }.start()
    }

    private fun serve(c: Socket) = c.use {
        val r = BufferedReader(InputStreamReader(c.getInputStream(), Charsets.UTF_8))
        val w = c.getOutputStream()
        while (true) {
            val line = r.readLine() ?: break
            if (line.isBlank()) continue
            val answer = try { answer(current ?: throw Bad("no app"), parse(line) ?: throw Bad("not a JSON object")) }
                catch (e: Bad) { fail(e.message ?: "refused") }
                catch (e: Exception) { fail("${e.javaClass.simpleName}: ${e.message}") }
            w.write((answer.toString() + "\n").toByteArray(Charsets.UTF_8))
            w.flush()
        }
    }

    private class Bad(why: String) : Exception(why)
    private fun fail(why: String) = buildJsonObject { put("ok", false); put("error", why) }

    // ai: the UI thread's answer to `make`, 5 s at most
    private fun <T> onUi(app: ControlApp, make: () -> T): T {
        val out = AtomicReference<Result<T>>()
        val done = CountDownLatch(1)
        app.ui { out.set(runCatching(make)); done.countDown() }
        if (!done.await(5, TimeUnit.SECONDS)) throw Bad("the UI thread did not answer in 5 s")
        return out.get().getOrThrow()
    }

    private fun answer(app: ControlApp, q: JsonObject): JsonObject = when (q.str("op")) {
        "state" -> onUi(app) { ok(state(app)) }
        "go" -> onUi(app) {
            val to = screenOf(q.str("screen"))
            app.go(to)
            ok(state(app))
        }
        "set" -> onUi(app) { set(app, q.str("title"), q["value"] ?: JsonNull); ok(state(app)) }
        "press" -> {
            val what = q.str("what")
            // ai: Exit answers before it acts: the window's close may end the process under the answer
            if (app.screen == Screen.Home && what.equals("exit", ignoreCase = true)) {
                if (app.home.exit == null) throw Bad("no Exit on this platform")
                app.ui { app.home.exit?.invoke() }
                buildJsonObject { put("ok", true); put("state", buildJsonObject { put("screen", "exiting") }) }
            } else onUi(app) { press(app, what); ok(state(app)) }
        }
        "stats" -> {
            val (rx, tx) = onUi(app) { app.receiveStats() to app.sendStats() }
            buildJsonObject { put("ok", true); put("receive", parse(rx) ?: JsonNull); put("send", parse(tx) ?: JsonNull) }
        }
        "shot" -> {
            val png = app.shot() ?: throw Bad("no window picture on this platform")
            buildJsonObject { put("ok", true); put("png", Base64.getEncoder().encodeToString(png)) }
        }
        "files" -> {
            val paths = (q["paths"] as? JsonArray)?.mapNotNull { (it as? JsonPrimitive)?.contentOrNull } ?: throw Bad("paths: a list of paths")
            val toSend = when (q.str("to")) { "send", "" -> true; "receive" -> false; else -> throw Bad("to: send or receive") }
            val why = onUi(app) { app.handIn(paths, toSend) }
            if (why != null) throw Bad(why)
            onUi(app) { ok(state(app)) }
        }
        else -> throw Bad("op: state, go, set, press, stats, shot or files")
    }

    private fun ok(state: JsonObject) = buildJsonObject { put("ok", true); put("state", state) }

    private fun screenOf(s: String) = when (s.lowercase()) {
        "home" -> Screen.Home
        "send" -> Screen.Send
        "receive" -> Screen.Receive
        else -> throw Bad("screen: home, send or receive")
    }

    // ai: What the screen shows, as data: the screen, its own state, and Send's or Receive's settings fold by fold
    private fun state(app: ControlApp): JsonObject = buildJsonObject {
        put("screen", app.screen.name.lowercase())
        when (app.screen) {
            Screen.Home -> {
                val h = app.home
                put("unfinished", buildJsonArray {
                    h.partials.forEach { p -> add(buildJsonObject { put("id", p.id); put("name", p.name); put("length", p.length); put("fraction", h.liveFraction(p) ?: p.fraction) }) }
                })
                put("files", buildJsonArray {
                    h.files.forEach { f -> add(buildJsonObject { put("name", f.name); put("size", f.size); put("bundle", f.bundle); put("files", f.files); put("at", f.at) }) }
                })
            }
            Screen.Send -> {
                val h = app.send
                put("busy", h.busy); put("on", h.on); put("can_start", h.canStart); put("error", h.error)
                put("details", h.details?.let(::detailsOf) ?: JsonNull)
                put("rail_capacity", h.railCapacity?.let { JsonPrimitive(it) } ?: JsonNull)
                tool(this, h)
            }
            Screen.Receive -> {
                val h = app.receive
                put("running", h.running); put("starting", h.starting); put("startable", h.startable); put("waiting", h.waiting)
                put("off", h.off); put("note", h.note)
                val ln = h.line
                put("line", buildJsonObject {
                    put("text", ln.text); put("tone", ln.tone.name.lowercase()); put("pct", ln.pct); put("name", ln.name ?: "")
                    put("test", ln.test); ln.frac?.let { put("frac", it) }; ln.spin?.let { put("spin", it) }
                    put("rows", rowsOf(ln.rows))
                })
                put("kept", h.kept?.let { acts -> buildJsonArray { acts.forEach { add(JsonPrimitive(it.label)) } } } ?: JsonNull)
                put("kept_name", h.keptName)
                put("access", h.access?.act?.label ?: "")
                put("rail_rate", h.railRate?.let { JsonPrimitive(it) } ?: JsonNull)
                put("rail_pct", h.railPct?.let { JsonPrimitive(it) } ?: JsonNull)
                h.upload?.let { u -> put("upload", buildJsonObject {
                    put("items", buildJsonArray { u.items.forEach { add(JsonPrimitive(it.name)) } }); put("total", u.total); put("enabled", u.enabled)
                }) }
                tool(this, h)
            }
            Screen.Files -> {}
        }
    }

    private fun tool(o: kotlinx.serialization.json.JsonObjectBuilder, h: ToolHost) {
        o.put("heat", h.heat?.text ?: "")
        o.put("fullscreen", h.alone)
        o.put("settings", buildJsonObject {
            h.kind.folds.forEach { (k, title) -> h.settings[k]?.let { put(title, settingsOf(it)) } }
            if (h.experimental.isNotEmpty()) put("Experimental", settingsOf(h.experimental))
            put("Developer Tools", settingsOf(h.tools))
        })
        h.readout?.let { o.put("readout", it.text) }
    }

    private fun detailsOf(d: Details) = buildJsonObject {
        put("name", d.name); put("test", d.test); put("end", d.end); put("spinning", d.spinning)
        d.frac?.let { put("frac", it) }
        put("rows", rowsOf(d.rows))
    }

    private fun rowsOf(rows: List<Pair<String, String>>) = buildJsonObject { rows.forEach { (k, v) -> put(k, v) } }

    private fun settingsOf(items: List<Setting>) = buildJsonArray { items.forEach { add(settingOf(it)) } }

    private fun settingOf(s: Setting): JsonObject = when (s) {
        is ChipChoice<*> -> chipsOf(s)
        is Slide -> buildJsonObject {
            put("type", "slider"); put("title", s.title); put("label", s.label); put("value", s.value)
            put("min", s.range.start); put("max", s.range.endInclusive); put("steps", s.steps); put("enabled", s.enabled)
        }
        is Typed -> buildJsonObject { put("type", "text"); put("title", s.title); put("value", s.value); put("enabled", s.enabled) }
        is Lines -> buildJsonObject {
            put("type", "lines"); put("title", s.title); put("value", s.value)
            putJsonArray("lines") { s.lines.forEach { add(JsonPrimitive(it)) } }
            s.act?.let { put("button", it.label) }
        }
        is Code -> buildJsonObject { put("type", "code"); put("text", s.text) }
        is Press -> buildJsonObject { put("type", "button"); put("label", s.act.label); put("enabled", s.enabled) }
        is Band -> buildJsonObject {
            put("type", "band"); put("version", s.version); put("enabled", s.enabled)
            s.density?.let { put("bandwidth", settingOf(it)) }
            put("fps", settingOf(s.fps))
            putJsonArray("refresh") { s.every.forEach { add(JsonPrimitive(it)) } }
            putJsonArray("rates") { REFRESH_GROUPS.forEach { add(JsonPrimitive(it)) } }
            put("shares", s.shares?.let { sh -> buildJsonArray { sh.forEach { add(JsonPrimitive(it)) } } } ?: JsonNull)
            put("shares_editable", s.enabled && s.chooseShares != null)
        }
        is Colours -> buildJsonObject { put("type", "colours"); put("title", "Colours"); put("ink", hexOf(s.ink)); put("paper", hexOf(s.paper)) }
    }

    private fun <T> chipsOf(c: ChipChoice<T>) = buildJsonObject {
        put("type", "chips"); put("title", c.title)
        put("value", c.options.firstOrNull { it.first == c.value }?.second ?: c.value.toString())
        putJsonArray("options") { c.options.forEach { add(JsonPrimitive(it.second)) } }
        putJsonArray("unavailable") { c.options.filterNot { c.enabledFor(it.first) }.forEach { add(JsonPrimitive(it.second)) } }
        put("enabled", c.enabled)
    }

    // ai: every setting the screen shows, the Band's own rows among them
    private fun all(h: ToolHost): List<Setting> {
        val flat = h.kind.folds.flatMap { (k, _) -> h.settings[k].orEmpty() } + h.experimental + h.tools
        return flat.flatMap { if (it is Band) listOfNotNull(it, it.density, it.fps) else listOf(it) }
    }

    private fun toolOf(app: ControlApp): ToolHost = when (app.screen) {
        Screen.Send -> app.send
        Screen.Receive -> app.receive
        else -> throw Bad("settings are Send's and Receive's: go there first")
    }

    private fun titleOf(s: Setting) = when (s) {
        is ChipChoice<*> -> s.title
        is Slide -> s.title
        is Typed -> s.title
        is Lines -> s.title
        is Colours -> "Colours"
        else -> ""
    }

    private fun set(app: ControlApp, title: String, v: JsonElement) {
        val items = all(toolOf(app))
        val band = items.filterIsInstance<Band>().firstOrNull()
        when (title.lowercase()) {
            "refresh" -> {
                val b = band ?: throw Bad("no Band on this screen")
                if (!b.enabled) throw Bad("Refresh is greyed")
                val every = ints(v, REFRESH_GROUPS.size, "refresh: ${REFRESH_GROUPS.size} delays, ${REFRESH_GROUPS.joinToString()}")
                every.forEachIndexed { i, d -> if (d !in 1..REFRESH_MAX) throw Bad("refresh: each 1 to $REFRESH_MAX"); if (d != b.every[i]) b.choose(i, d) }
                return
            }
            "shares" -> {
                val b = band ?: throw Bad("no Band on this screen")
                val choose = b.chooseShares?.takeIf { b.enabled } ?: throw Bad("shares are greyed")
                choose(if (v is JsonNull) null else ints(v, REFRESH_GROUPS.size, "shares: ${REFRESH_GROUPS.size} numbers as the Band's own, or null for the default"))
                return
            }
        }
        val s = items.firstOrNull { titleOf(it).equals(title, ignoreCase = true) }
            ?: throw Bad("no setting \"$title\" here; there are: ${items.map(::titleOf).filter { it.isNotEmpty() }.distinct().joinToString()}")
        when (s) {
            is ChipChoice<*> -> chooseChip(s, v)
            is Slide -> {
                if (!s.enabled) throw Bad("${s.title} is greyed")
                val x = (v as? JsonPrimitive)?.doubleOrNull?.toFloat() ?: throw Bad("${s.title}: a number from ${s.range.start} to ${s.range.endInclusive}")
                if (x < s.range.start || x > s.range.endInclusive) throw Bad("${s.title}: from ${s.range.start} to ${s.range.endInclusive}")
                s.choose(x); s.done?.invoke()
            }
            is Typed -> {
                if (!s.enabled) throw Bad("${s.title} is greyed")
                s.done((v as? JsonPrimitive)?.contentOrNull ?: throw Bad("${s.title}: a string"))
            }
            is Colours -> {
                val o = v as? JsonObject ?: throw Bad("Colours: {\"ink\": \"#RRGGBB\", \"paper\": \"#RRGGBB\"}")
                val ink = o.str("ink").let { if (it.isEmpty()) s.ink else colourOf(it) ?: throw Bad("ink: #RRGGBB") }
                val paper = o.str("paper").let { if (it.isEmpty()) s.paper else colourOf(it) ?: throw Bad("paper: #RRGGBB") }
                s.choose(ink, paper)
            }
            else -> throw Bad("\"$title\" is not set by value")
        }
    }

    private fun <T> chooseChip(c: ChipChoice<T>, v: JsonElement) {
        if (!c.enabled) throw Bad("${c.title} is greyed")
        val want = (v as? JsonPrimitive)?.contentOrNull ?: throw Bad("${c.title}: one of ${c.options.joinToString { it.second }}")
        val o = c.options.firstOrNull { it.second.equals(want, ignoreCase = true) } ?: c.options.firstOrNull { it.first.toString().equals(want, ignoreCase = true) }
            ?: throw Bad("${c.title}: one of ${c.options.joinToString { it.second }}")
        if (!c.enabledFor(o.first)) throw Bad("${c.title}: ${o.second} is not offered here")
        c.onShow()
        c.choose(o.first)
    }

    private fun ints(v: JsonElement, n: Int, what: String): IntArray {
        val a = (v as? JsonArray)?.map { (it as? JsonPrimitive)?.intOrNull ?: throw Bad(what) } ?: throw Bad(what)
        if (a.size != n) throw Bad(what)
        return a.toIntArray()
    }

    // ai: a press: start, stop, full (full screen), home, other (the swap), ok (a note's or an error's popup closed),
    // ai: access (the camera's access action), kept:<label> (a received file's action), or a button's label (a
    // ai: setting's Press, a field's button)
    private fun press(app: ControlApp, what: String) {
        val w = what.lowercase()
        when (app.screen) {
            Screen.Home -> when (w) {
                "send" -> app.home.goSend()
                "receive" -> app.home.goReceive()
                "exit" -> (app.home.exit ?: throw Bad("no Exit on this platform"))()
                else -> throw Bad("Home: send, receive or exit")
            }
            Screen.Send -> {
                val h = app.send
                when (w) {
                    "start" -> { if (h.on || h.busy) throw Bad("already sending"); if (!h.canStart) throw Bad("Start is greyed"); h.start() }
                    "stop" -> { if (!h.busy) throw Bad("not sending"); h.stop() }
                    "ok" -> h.clearError()
                    else -> pressTool(h, what)
                }
            }
            Screen.Receive -> {
                val h = app.receive
                when (w) {
                    "start" -> { if (h.running || h.starting) throw Bad("already running"); if (!h.startable) throw Bad("Start is greyed"); h.toggleCamera() }
                    "stop" -> { if (!h.running && !h.starting) throw Bad("not running"); h.toggleCamera() }
                    "ok" -> h.clearNote()
                    "access" -> (h.access ?: throw Bad("no access action now")).act.run()
                    else -> if (w.startsWith("kept:")) {
                        val label = what.substringAfter(':')
                        val acts = h.kept ?: throw Bad("no received file")
                        (acts.firstOrNull { it.label.equals(label, ignoreCase = true) } ?: throw Bad("kept: one of ${acts.joinToString { it.label }}")).run()
                    } else pressTool(h, what)
                }
            }
            Screen.Files -> throw Bad("nothing to press here")
        }
    }

    private fun pressTool(h: ToolHost, what: String) {
        when (what.lowercase()) {
            "full" -> { if (!h.fullscreen) throw Bad("no full screen here"); h.toggleFull(); return }
            "home" -> { h.goHome(); return }
            "other" -> { h.goOther(); return }
        }
        val items = all(h)
        items.filterIsInstance<Press>().firstOrNull { it.act.label.equals(what, ignoreCase = true) }?.let {
            if (!it.enabled) throw Bad("$what is greyed"); it.act.run(); return
        }
        items.filterIsInstance<Lines>().firstOrNull { it.act?.label.equals(what, ignoreCase = true) }?.let { it.act!!.run(); return }
        throw Bad("press: start, stop, ok, full, home, other, or a button's label")
    }

}
