package com.offgridtactix.outpost.watch

import android.Manifest
import android.app.Activity
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.VibrationEffect
import android.os.Vibrator
import android.view.Gravity
import android.view.View
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import org.json.JSONObject

/**
 * Outpost for Wear OS (v0.2.0) — ONE app, TWO connection modes, picked
 * on first run and switchable from the status screen:
 *
 *  DIRECT  — the watch is a standalone Meshtastic client: its own BLE
 *            link to the radio (MeshLink + the trimmed Proto codec).
 *            0.2.0 adds a SEND TO picker: check-ins and quick replies
 *            can ride any channel the radio carries, remembered per
 *            radio. SOS always rides the public channel (0).
 *  PHONE   — linked mode: the watch talks to the Outpost phone app's
 *            BLE relay (RelayLink); the phone executes every action
 *            over its own radio connection.
 *
 * Styling mirrors the Android app: near-black green-tinted background,
 * panel surfaces, amber primary, red SOS. Programmatic Views only —
 * zero external dependencies, sideload-friendly.
 */
class MainActivity : Activity() {

    companion object {
        const val WATCH_VERSION = "0.2.0"
        val CANNED = listOf("On my way", "At camp", "Running late",
            "Need help — not an emergency", "All good")
    }

    // Phone-app palette (AGENTS spec / console tokens).
    private val BG = Color.parseColor("#0D120C")
    private val PANEL = Color.parseColor("#12180F")
    private val LINE = Color.parseColor("#2B3524")
    private val AMBER = Color.parseColor("#FFB300")
    private val GREEN = Color.parseColor("#7CFC00")
    private val RED = Color.parseColor("#E53935")
    private val CYAN = Color.parseColor("#4DD0E1")
    private val TEXT = Color.parseColor("#E8E6D9")
    private val DIM = Color.parseColor("#9A9A8A")

    private val prefs by lazy { getSharedPreferences("outpost_watch", Context.MODE_PRIVATE) }
    private var mode: String? = null // "direct" | "phone"

    // Direct-mode state.
    private var mesh: MeshLink? = null
    private val nodes = mutableMapOf<Long, Pair<String, Int?>>() // num -> (name, battery)
    private val foundRadios = linkedMapOf<String, String>() // addr -> name
    private var myNum: Long = 0
    private var bleName: String? = null
    // 0.2.0: the radio's full channel table (index -> channel), learned
    // during the wantConfig handshake, + the SEND TO choice on top of it.
    private val channels = mutableMapOf<Int, Proto.RxChannel>()
    private var primaryChannel = 0 // learned PRIMARY (role==1) index — 0 in practice
    private var sosArmedDirect = false

    // Linked-mode state.
    private var relay: RelayLink? = null
    private var phoneStatusJson: String = ""
    private var phoneNode = ""; private var phoneBatt = -1
    private var phoneNodes = 0; private var phoneSos = false; private var phoneLast = ""

    // Shared UI state.
    private var lastMsg: String? = null
    private var screen = "mode" // mode | status | replies | devices | channels
    private var confirmSos = false
    private var lastSignature = ""
    private val uiHandler = Handler(Looper.getMainLooper())

    // ---------------- lifecycle ----------------

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        mode = prefs.getString("mode", null)
        mesh = MeshLink(applicationContext, meshCb)
        relay = RelayLink(applicationContext, relayCb)
        requestBlePerms()
        if (mode == null) {
            screen = "mode"; render()
        } else {
            screen = "status"; render()
            activateMode()
        }
    }

    override fun onDestroy() {
        super.onDestroy()
        try { mesh?.stopScan(); mesh?.disconnect() } catch (_: Exception) {}
        try { relay?.stopScan(); relay?.disconnect() } catch (_: Exception) {}
    }

    private fun requestBlePerms() {
        val need = mutableListOf<String>()
        if (Build.VERSION.SDK_INT >= 31) {
            if (checkSelfPermission(Manifest.permission.BLUETOOTH_SCAN) != PackageManager.PERMISSION_GRANTED)
                need.add(Manifest.permission.BLUETOOTH_SCAN)
            if (checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED)
                need.add(Manifest.permission.BLUETOOTH_CONNECT)
        } else {
            if (checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) != PackageManager.PERMISSION_GRANTED)
                need.add(Manifest.permission.ACCESS_FINE_LOCATION)
        }
        if (need.isNotEmpty()) requestPermissions(need.toTypedArray(), 1)
    }

    override fun onRequestPermissionsResult(rc: Int, p: Array<out String>, r: IntArray) {
        super.onRequestPermissionsResult(rc, p, r)
        if (mode != null) activateMode()
    }

    // ---------------- mode handling ----------------

    private fun activateMode() {
        when (mode) {
            "direct" -> {
                relay?.stopScan(); relay?.disconnect()
                val mac = prefs.getString("radio_mac", null)
                if (mac != null && mesh?.connected != true) {
                    try { mesh?.connect(mac) } catch (e: Exception) { toast("Radio connect failed") }
                }
            }
            "phone" -> {
                mesh?.stopScan(); mesh?.disconnect()
                if (relay?.connected != true) relay?.startScan()
            }
        }
    }

    private fun pickMode(m: String) {
        mode = m
        prefs.edit().putString("mode", m).apply()
        confirmSos = false
        screen = "status"
        render()
        activateMode()
    }

    private fun sosArmed(): Boolean =
        if (mode == "phone") phoneSos else sosArmedDirect

    // ---------------- SEND TO (direct mode, 0.2.0) ----------------

    /** Display label for a channel slot: slot 0 is the public primary;
     *  other slots use the name the radio reports (fallback "Channel n"). */
    private fun channelLabel(idx: Int): String {
        if (idx == 0) return "Public (primary)"
        val name = channels[idx]?.name?.ifBlank { null }
        return name ?: "Channel $idx"
    }

    /** The SEND TO choice persists per radio, keyed by the saved
     *  radio's MAC — a different radio gets its own choice. "none" is
     *  the pre-pairing bucket (session-only in effect: once a radio is
     *  saved, its own key takes over and defaults to primary). */
    private fun sendToKey(): String =
        "send_ch_" + (prefs.getString("radio_mac", null) ?: "none")

    /** Where CHECK-IN / QUICK REPLIES go in direct mode: the stored
     *  choice when it still exists on this radio, else the primary. */
    private fun effectiveSendChannel(): Int {
        val stored = prefs.getInt(sendToKey(), -1)
        if (stored >= 0) {
            val ch = channels[stored]
            if (channels.isEmpty() || (ch != null && ch.role != 0)) return stored
        }
        return primaryChannel
    }

    /** Once the full channel table has landed (config complete), a
     *  remembered choice whose slot vanished or was disabled falls
     *  back to the primary — and the stored choice is updated to
     *  match, so the fallback sticks. */
    private fun reconcileSendTo() {
        if (channels.isEmpty()) return
        val stored = prefs.getInt(sendToKey(), -1)
        if (stored < 0) return
        val ch = channels[stored]
        if (ch == null || ch.role == 0)
            prefs.edit().putInt(sendToKey(), primaryChannel).apply()
    }

    // ---------------- actions ----------------

    private fun buzz(ms: Long = 45) {
        try {
            val v = getSystemService(Context.VIBRATOR_SERVICE) as? Vibrator ?: return
            v.vibrate(VibrationEffect.createOneShot(ms, VibrationEffect.DEFAULT_AMPLITUDE))
        } catch (_: Exception) {}
    }

    private fun toast(msg: String) =
        runOnUiThread { Toast.makeText(this, msg, Toast.LENGTH_SHORT).show() }

    private fun doCheckIn() {
        if (mode == "phone") {
            if (relay?.sendCommand("ACT:CHECKIN") == true) { buzz(); toast("Check-in sent via phone") }
            else toast("Phone not linked")
        } else {
            if (mesh?.connected != true) { toast("Not connected"); return }
            mesh?.sendOvl(Ovl.buildOk(), effectiveSendChannel()); buzz(); toast("Check-in sent")
        }
    }

    private fun doSosArm() {
        if (mode == "phone") {
            if (relay?.sendCommand("ACT:SOS:ARM") == true) {
                buzz(120); toast("SOS sent via phone")
            } else toast("Phone not linked")
        } else {
            if (mesh?.connected != true) { toast("Not connected"); return }
            // SOS rides the public channel (0) — same default as the
            // phone app when no room override exists: strangers can help.
            mesh?.sendOvl(Ovl.buildSos(null, null), 0)
            sosArmedDirect = true; buzz(120); toast("SOS ACTIVE")
            render()
        }
    }

    private fun doSosCancel() {
        if (mode == "phone") {
            if (relay?.sendCommand("ACT:SOS:CANCEL") == true) { buzz(); toast("SOS cancelled") }
            else toast("Phone not linked")
        } else {
            if (mesh?.connected == true) mesh?.sendOvl(Ovl.buildSosCancel(), 0)
            sosArmedDirect = false; buzz(); toast("SOS cancelled")
            render()
        }
    }

    private fun doCanned(text: String) {
        if (mode == "phone") {
            if (relay?.sendCommand("ACT:MSG:$text") == true) {
                buzz(); toast("Sent via phone"); screen = "status"; render()
            } else toast("Phone not linked")
        } else {
            if (mesh?.connected != true) { toast("Not connected"); return }
            mesh?.sendOvl(Ovl.buildMsg(text), effectiveSendChannel())
            buzz(); toast("Sent"); screen = "status"; render()
        }
    }

    // ---------------- radio (direct) callbacks ----------------

    private val meshCb = object : MeshLink.Callbacks {
        override fun onDeviceFound(name: String, address: String) {
            if (foundRadios.put(address, name) == null && screen == "devices")
                runOnUiThread { render() }
        }
        override fun onConnected(deviceName: String) {
            bleName = deviceName
            runOnUiThread { if (screen == "devices") screen = "status"; render() }
        }
        override fun onDisconnected() {
            runOnUiThread { render() }
            // One quiet auto-reconnect to the remembered radio.
            val mac = prefs.getString("radio_mac", null)
            if (mode == "direct" && mac != null) {
                uiHandler.postDelayed({
                    if (mode == "direct" && mesh?.connected != true) {
                        try { mesh?.connect(mac) } catch (_: Exception) {}
                    }
                }, 3000)
            }
        }
        override fun onFromRadio(raw: ByteArray) {
            val res = Proto.decodeFromRadio(raw)
            res.myNum?.let { myNum = it; mesh?.setMyNodeNum(it) }
            res.node?.let { n ->
                val prev = nodes[n.num]
                val nm = n.name.ifBlank { prev?.first ?: "!%08x".format(n.num.toInt()) }
                nodes[n.num] = nm to (n.battery ?: prev?.second)
            }
            res.channels.forEach { ch ->
                channels[ch.index] = ch
                if (ch.role == 1) primaryChannel = ch.index
            }
            if (res.configComplete) reconcileSendTo()
            res.pkt?.let { p ->
                if (myNum == 0L || p.from != myNum) {
                    val sender = nodes[p.from]?.first ?: "!%08x".format(p.from.toInt())
                    // A message that arrived off the primary channel is
                    // prefixed with its room, so the wearer can tell
                    // where it came from ("CONVOY Priv · Alex · …").
                    val roomPrefix =
                        if (p.channel != primaryChannel) "${channelLabel(p.channel)} · " else ""
                    when (p.portnum) {
                        Proto.PORT_TEXT ->
                            lastMsg = roomPrefix + "$sender · " +
                                String(p.payload, Charsets.UTF_8).take(60)
                        Proto.PORT_PRIVATE_APP ->
                            Ovl.chatText(p.payload)?.let {
                                lastMsg = roomPrefix + "$sender · " + it.take(60)
                            }
                    }
                }
            }
            maybeRender()
        }
        override fun onError(msg: String) { toast(msg) }
    }

    // ---------------- relay (linked) callbacks ----------------

    private val relayCb = object : RelayLink.Callbacks {
        override fun onPhoneFound(name: String, address: String) {
            // First phone advertising the relay wins — it's the user's.
            if (relay?.connected != true) {
                try { relay?.connect(address) } catch (_: Exception) {}
            }
        }
        override fun onConnected() { runOnUiThread { render() } }
        override fun onDisconnected() {
            phoneStatusJson = ""
            runOnUiThread { render() }
            if (mode == "phone") uiHandler.postDelayed({
                if (mode == "phone" && relay?.connected != true) relay?.startScan()
            }, 3000)
        }
        override fun onStatus(json: String) {
            phoneStatusJson = json
            try {
                val j = JSONObject(json)
                phoneNode = j.optString("node", "")
                phoneBatt = j.optInt("batt", -1)
                phoneNodes = j.optInt("nodes", 0)
                phoneSos = j.optBoolean("sos", false)
                phoneLast = j.optString("last", "")
            } catch (_: Exception) {}
            maybeRender()
        }
        override fun onError(msg: String) { toast(msg) }
    }

    /** Re-render the status screen only when what it shows changed. */
    private fun maybeRender() {
        if (screen != "status") return
        val sig = signature()
        if (sig != lastSignature) runOnUiThread { render() }
    }

    private fun signature(): String = if (mode == "phone")
        "p|${relay?.connected}|$phoneStatusJson"
    else
        "d|${mesh?.connected}|$myNum|${nodes[myNum]}|${nodes.size}|$sosArmedDirect|$lastMsg" +
            "|${channels.size}|${effectiveSendChannel()}|${channelLabel(effectiveSendChannel())}"

    // ---------------- UI ----------------

    private fun dp(v: Float): Int = (v * resources.displayMetrics.density).toInt()

    private fun roundedBg(fill: Int, radius: Float, stroke: Boolean = false): GradientDrawable =
        GradientDrawable().apply {
            setColor(fill); cornerRadius = dp(radius).toFloat()
            if (stroke) setStroke(dp(1f), LINE)
        }

    private fun masthead(col: LinearLayout, big: Boolean = false) {
        col.addView(TextView(this).apply {
            text = "OUTPOST"; setTextColor(AMBER)
            textSize = if (big) 22f else 16f
            typeface = Typeface.DEFAULT_BOLD; letterSpacing = 0.14f
            gravity = Gravity.CENTER
        })
        col.addView(TextView(this).apply {
            text = "WATCH v$WATCH_VERSION"; setTextColor(DIM); textSize = 8f
            letterSpacing = 0.18f; gravity = Gravity.CENTER
            setPadding(0, dp(1f), 0, dp(6f))
        })
    }

    private fun actionBtn(label: String, fill: Int, txt: Int, act: () -> Unit): Button =
        Button(this).apply {
            text = label; setTextColor(txt); textSize = 13f
            typeface = Typeface.DEFAULT_BOLD
            background = roundedBg(fill, 10f, stroke = fill == PANEL)
            setPadding(dp(10f), dp(9f), dp(10f), dp(9f))
            minimumWidth = 0; minWidth = 0
            setOnClickListener { act() }
        }

    private fun rowBtn(label: String, act: () -> Unit): Button =
        actionBtn(label, PANEL, TEXT, act).apply { textSize = 11.5f }

    private fun render() {
        lastSignature = signature()
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(BG)
            setPadding(dp(16f), dp(10f), dp(16f), dp(16f))
        }
        when (screen) {
            "mode" -> buildMode(col)
            "replies" -> buildReplies(col)
            "devices" -> buildDevices(col)
            "channels" -> buildChannels(col)
            else -> buildStatus(col)
        }
        val scroll = ScrollView(this).apply {
            setBackgroundColor(BG)
            addView(col, LinearLayout.LayoutParams(-1, -2))
        }
        setContentView(scroll)
    }

    private fun buildMode(col: LinearLayout) {
        masthead(col, big = true)
        col.addView(TextView(this).apply {
            text = "HOW SHOULD THE WATCH TALK?"; setTextColor(TEXT); textSize = 12f
            typeface = Typeface.DEFAULT_BOLD; gravity = Gravity.CENTER
            setPadding(0, dp(4f), 0, dp(8f))
        })
        col.addView(actionBtn("DIRECT TO RADIO", AMBER, Color.BLACK) { pickMode("direct") },
            LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        col.addView(TextView(this).apply {
            text = "Standalone — the watch pairs with the radio itself. Works with the phone off or left at camp."
            setTextColor(DIM); textSize = 10.5f; gravity = Gravity.CENTER
            setPadding(dp(4f), 0, dp(4f), dp(10f))
        })
        col.addView(actionBtn("THROUGH PHONE", PANEL, AMBER) { pickMode("phone") },
            LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        col.addView(TextView(this).apply {
            text = "Linked — the phone app does the radio work; the watch is its remote."
            setTextColor(DIM); textSize = 10.5f; gravity = Gravity.CENTER
            setPadding(dp(4f), 0, dp(4f), 0)
        })
    }

    private fun buildStatus(col: LinearLayout) {
        masthead(col)
        val linked = mode == "phone"
        val connected = if (linked) relay?.connected == true else mesh?.connected == true
        val nodeName = when {
            !connected -> "not connected"
            linked -> phoneNode.ifBlank { "phone linked" }
            else -> nodes[myNum]?.first ?: bleName ?: "connected"
        }
        val batt = if (linked) phoneBatt else nodes[myNum]?.second ?: -1
        val count = if (linked) phoneNodes else nodes.size
        val last = if (linked) phoneLast.ifBlank { null } else lastMsg

        col.addView(TextView(this).apply {
            text = if (linked) "THROUGH PHONE" else "DIRECT TO RADIO"
            setTextColor(CYAN); textSize = 9f; letterSpacing = 0.16f
            typeface = Typeface.DEFAULT_BOLD; gravity = Gravity.CENTER
        })
        col.addView(TextView(this).apply {
            text = nodeName; setTextColor(if (connected) TEXT else DIM)
            textSize = 17f; typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER; maxLines = 1
            ellipsize = android.text.TextUtils.TruncateAt.END
            setPadding(0, dp(2f), 0, 0)
        })
        val stats = mutableListOf<String>()
        if (batt >= 0) stats.add("Batt $batt%")
        if (connected || count > 0) stats.add("$count node(s)")
        col.addView(TextView(this).apply {
            text = stats.joinToString(" · ").ifBlank { "—" }
            setTextColor(DIM); textSize = 11.5f; gravity = Gravity.CENTER
            setPadding(0, dp(1f), 0, dp(4f))
        })
        if (sosArmed()) col.addView(TextView(this).apply {
            text = "SOS ACTIVE — BEACONING"; setTextColor(RED); textSize = 12f
            typeface = Typeface.DEFAULT_BOLD; gravity = Gravity.CENTER
            setPadding(0, dp(2f), 0, dp(4f))
        })
        col.addView(TextView(this).apply {
            text = last?.let { "Last: $it" } ?: "No messages yet"
            setTextColor(DIM); textSize = 10.5f; gravity = Gravity.CENTER
            maxLines = 2; ellipsize = android.text.TextUtils.TruncateAt.END
            setPadding(dp(2f), 0, dp(2f), dp(8f))
        })

        if (!linked) {
            // SEND TO (direct mode only): in linked mode the phone app
            // sends on its own active room, so the row doesn't exist.
            col.addView(rowBtn("Send to: ${channelLabel(effectiveSendChannel())} ▾") {
                screen = "channels"; render()
            }, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        }
        col.addView(actionBtn("CHECK-IN", AMBER, Color.BLACK) { doCheckIn() },
            LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        if (sosArmed()) {
            col.addView(actionBtn("CANCEL SOS", RED, Color.WHITE) {
                confirmSos = false; doSosCancel()
            }, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        } else {
            col.addView(actionBtn(
                if (confirmSos) "TAP AGAIN TO SEND SOS" else "SOS", RED, Color.WHITE) {
                if (confirmSos) {
                    confirmSos = false; doSosArm()
                } else {
                    confirmSos = true; buzz(20); render()
                    uiHandler.postDelayed({ if (confirmSos) { confirmSos = false; render() } }, 4000)
                }
            }, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        }
        col.addView(actionBtn("QUICK REPLIES", PANEL, TEXT) { screen = "replies"; render() },
            LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        col.addView(rowBtn(if (linked) "FIND PHONE" else "RADIOS") {
            if (linked) { relay?.startScan(); toast("Looking for your phone…") }
            else { screen = "devices"; mesh?.startScan(); render() }
        }, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        col.addView(TextView(this).apply {
            text = "Mode: ${if (linked) "Through phone" else "Direct to radio"} — tap to change"
            setTextColor(DIM); textSize = 10f; gravity = Gravity.CENTER
            setPadding(0, dp(4f), 0, 0)
            setOnClickListener { screen = "mode"; render() }
        })
    }

    /** SEND TO picker (direct mode): every channel the radio carries
     *  with role != DISABLED; the current target is marked. SOS is
     *  exempt by design — the footer says so. */
    private fun buildChannels(col: LinearLayout) {
        masthead(col)
        col.addView(TextView(this).apply {
            text = "SEND TO"; setTextColor(TEXT); textSize = 13f
            typeface = Typeface.DEFAULT_BOLD; gravity = Gravity.CENTER
            setPadding(0, 0, 0, dp(4f))
        })
        col.addView(TextView(this).apply {
            text = "Check-ins and quick replies ride the picked channel."
            setTextColor(DIM); textSize = 10f; gravity = Gravity.CENTER
            setPadding(dp(4f), 0, dp(4f), dp(8f))
        })
        var entries = channels.values.filter { it.role != 0 }.sortedBy { it.index }
        if (entries.isEmpty()) {
            // Handshake hasn't delivered the table yet — offer the
            // effective target so the screen is never a dead end.
            entries = listOf(Proto.RxChannel(effectiveSendChannel(), "", 1))
            col.addView(TextView(this).apply {
                text = "Full channel list arrives from the radio on connect."
                setTextColor(DIM); textSize = 10f; gravity = Gravity.CENTER
                setPadding(dp(4f), 0, dp(4f), dp(8f))
            })
        }
        val current = effectiveSendChannel()
        entries.forEach { ch ->
            val isCurrent = ch.index == current
            val b = actionBtn(
                (if (isCurrent) "✓ " else "") + "${ch.index} · ${channelLabel(ch.index)}",
                PANEL, if (isCurrent) AMBER else TEXT) {
                prefs.edit().putInt(sendToKey(), ch.index).apply()
                buzz(20); screen = "status"; render()
            }
            col.addView(b, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        }
        col.addView(TextView(this).apply {
            text = "SOS always sends on the public channel."
            setTextColor(DIM); textSize = 10f; gravity = Gravity.CENTER
            setPadding(0, dp(2f), 0, dp(8f))
        })
        col.addView(rowBtn("‹ BACK") { screen = "status"; render() },
            LinearLayout.LayoutParams(-1, -2))
    }

    private fun buildReplies(col: LinearLayout) {
        masthead(col)
        col.addView(TextView(this).apply {
            text = "QUICK REPLIES"; setTextColor(TEXT); textSize = 13f
            typeface = Typeface.DEFAULT_BOLD; gravity = Gravity.CENTER
            setPadding(0, 0, 0, dp(8f))
        })
        CANNED.forEach { text ->
            col.addView(actionBtn(text, PANEL, TEXT) { doCanned(text) },
                LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        }
        col.addView(rowBtn("‹ BACK") { screen = "status"; render() },
            LinearLayout.LayoutParams(-1, -2))
    }

    private fun buildDevices(col: LinearLayout) {
        masthead(col)
        col.addView(TextView(this).apply {
            text = "RADIOS"; setTextColor(TEXT); textSize = 13f
            typeface = Typeface.DEFAULT_BOLD; gravity = Gravity.CENTER
            setPadding(0, 0, 0, dp(4f))
        })
        val remembered = prefs.getString("radio_mac", null)
        col.addView(TextView(this).apply {
            text = when {
                mesh?.connected == true -> "Connected"
                mesh?.scanning == true -> "Scanning…"
                else -> "Tap a radio to connect"
            }
            setTextColor(DIM); textSize = 11f; gravity = Gravity.CENTER
            setPadding(0, 0, 0, dp(8f))
        })
        if (foundRadios.isEmpty()) {
            col.addView(TextView(this).apply {
                text = "No radios found yet — make sure yours is on and in range."
                setTextColor(DIM); textSize = 10.5f; gravity = Gravity.CENTER
                setPadding(dp(4f), 0, dp(4f), dp(8f))
            })
        }
        foundRadios.forEach { (addr, name) ->
            val isRemembered = addr == remembered
            col.addView(actionBtn(
                if (isRemembered) "★ $name" else name, PANEL, TEXT) {
                prefs.edit().putString("radio_mac", addr)
                    .putString("radio_name", name).apply()
                toast("Connecting…")
                try { mesh?.connect(addr) } catch (e: Exception) { toast("Connect failed") }
            }, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        }
        if (remembered != null) {
            col.addView(rowBtn("FORGET SAVED RADIO") {
                prefs.edit().remove("radio_mac").remove("radio_name").apply()
                render()
            }, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        }
        col.addView(rowBtn("RESCAN") { foundRadios.clear(); mesh?.startScan(); render() },
            LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(6f) })
        col.addView(rowBtn("‹ BACK") { mesh?.stopScan(); screen = "status"; render() },
            LinearLayout.LayoutParams(-1, -2))
    }
}
