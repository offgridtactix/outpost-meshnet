package com.offgridtactix.outpost

/** OVL1 wire-format codec + app data models. See docs/PROTOCOL.md. */
object Overland {
    const val MAGIC = "OVL1:"

    data class MeshNode(val id: Long, var name: String, var shortName: String,
                        var lat: Double?, var lon: Double?, var snr: Float?,
                        var lastSeen: Long = System.currentTimeMillis(),
                        var alt: Int? = null, var battery: Int? = null,
                        /** User.hw_model enum — which device this node runs on. */
                        var hwModel: Int? = null,
                        /** NodeInfo.hops_away — relay hops between us and it. */
                        var hopsAway: Int? = null,
                        /** Telemetry reply extras (0.9.4): battery voltage and
                         *  environment metrics, filled by Request telemetry. */
                        var voltage: Double? = null,
                        var envTempC: Double? = null,
                        var envHumidity: Double? = null,
                        /** Firmware identity (0.9.10): the version string
                         *  from DeviceMetadata — today only ever known for
                         *  the CONNECTED radio (FromRadio.metadata is a
                         *  self report). Outpost firmware stamps it
                         *  "<base>-outpost.<ver>". */
                        var fwVersion: String? = null,
                        /** Outpost firmware version reported in the
                         *  node's PROFILE (wire `v=`, 0.9.62): the
                         *  firmware injects its OUTPOST_VERSION into
                         *  every profile it serves/announces
                         *  (OverlandModule injectVersion), so a remote
                         *  node's version arrives with its card.
                         *  Display provenance only — [fwVersion] stays
                         *  the radio's own DeviceMetadata report. */
                        var profFwVersion: String? = null,
                        /** NodeInfo.is_ignored: the connected radio
                         *  drops this node's traffic (radio-level). */
                        var ignored: Boolean = false,
                        /** User.is_unmessagable (0.9.10): the node
                         *  advertises itself unmessageable (unattended /
                         *  infrastructure). */
                        var unmessagable: Boolean = false,
                        /** Position.precision_bits of the node's last
                         *  position report (0.9.10): < 32 = fuzzed. */
                        var precisionBits: Int? = null,
                        /** DeviceMetrics extras (0.9.10): channel
                         *  utilization %, TX airtime %, uptime seconds —
                         *  surfaced by the persistent notification. */
                        var chUtil: Float? = null,
                        var airTx: Float? = null,
                        var uptimeSec: Long? = null,
                        /** User.role (0.9.10): the node's device role —
                         *  the Device Role read-back derives Scout /
                         *  Sentinel / Drifter / Rover from it. */
                        var role: Int? = null,
                        /** Node security state (0.9.14), from NodeInfo:
                         *  the node's public key as hex (User.public_key,
                         *  first key ever seen wins — a later DIFFERENT
                         *  key sets [keyMismatch] instead of replacing
                         *  it, mirroring the firmware), whether the radio
                         *  reports the key manually verified
                         *  (NodeInfo.is_key_manually_verified), whether
                         *  the node was last heard via MQTT
                         *  (NodeInfo.via_mqtt), and the channel it was
                         *  last heard on (NodeInfo.channel). */
                        var publicKeyHex: String? = null,
                        var keyVerified: Boolean = false,
                        var keyMismatch: Boolean = false,
                        var viaMqtt: Boolean = false,
                        var channel: Int? = null,
                        /** RSSI of the last packet heard from this node
                         *  (0.9.14) — NodeInfo carries no RSSI, so the
                         *  packet path records it for the card. */
                        var lastRssi: Int? = null,
                        /** Receipt time (wall ms) of the last position
                         *  filed on this record (0.9.51) — the geo-fence
                         *  evaluator's staleness clock (GEOFENCING-SPEC
                         *  §3). Stamped by the POSITION_APP decode path
                         *  and NodeInfo filing, nowhere else. */
                        var lastPosAt: Long = 0) {
        fun idHex() = "!%08x".format(id.toInt())
        fun displayName() = name.ifBlank { idHex() }
    }

    /**
     * Chat row. Delivery tracking (receipts): uid identifies our tracked sends;
     * packetId = the id currently on the air; attempts counts transmissions;
     * state: 0 = untracked/in-flight, 1 = heard (✓ relay rebroadcast),
     * 2 = failed after all attempts (✗, tap to retry).
     * Threading (merged Chat surface): dmPeer == 0 ⇒ a channel message living
     * in the "ch:<channel>" thread; dmPeer != 0 ⇒ a direct message in the
     * "dm:<dmPeer>" thread. DM receipts reuse state: 1 = ✓ delivered (routing
     * ACK from the peer), 2 = no ACK / NAK (tap to resend).
     */
    data class ChatMsg(val from: String, val text: String, val time: Long, val mine: Boolean,
                       var uid: Long = 0, var packetId: Long = 0,
                       var attempts: Int = 0, var state: Int = 0,
                       /** Sender node number (incoming) — reactor identity. */
                       var senderId: Long = 0,
                       /** Channel the message lives on; reactions go back on it. */
                       var channel: Int = 0,
                       /** Every packet id this message has used (own sends get a
                        *  fresh id per attempt) — receipts/reactions may cite any. */
                       var ids: MutableList<Long> = mutableListOf(),
                       /** emoji -> reactor node numbers (set dedupes echoes). */
                       var reactions: MutableMap<String, MutableSet<Long>> = mutableMapOf(),
                       /** DM peer node number; 0 = channel (room/public) message. */
                       var dmPeer: Long = 0,
                       /** System entry filed by THIS client into a DM
                        *  thread — never a message the peer sent
                        *  (0.9.32). "profreq" = a profile request the
                        *  profile audience left unanswered, surfaced
                        *  with Share Profile / Dismiss (console
                        *  0.9.78 Part D parity). [sysState] is
                        *  "pending" | "shared"; [sysAud] is the
                        *  audience word the entry names ("ASK" /
                        *  "CONVOY"). [text] carries a preview line
                        *  for thread lists, never the bubble body —
                        *  sys entries render from these fields. */
                       var sys: String = "",
                       var sysState: String = "",
                       var sysAud: String = "",
                       /** Envelope metadata (0.9.9): rx_time from the radio
                        *  (epoch ms; 0 = the radio didn't stamp it — `time`
                        *  carries local receipt time then), plus the SNR /
                        *  RSSI / relay hops of the copy we received. */
                       var rxSnr: Float? = null,
                       var rxRssi: Int? = null,
                       var hopsAway: Int? = null)
    data class Waypoint(val name: String, val lat: Double, val lon: Double,
                        val from: String, val time: Long, val cat: String = "GEN")
    data class Crumb(val lat: Double, val lon: Double, val time: Long)
    data class SosAlert(val fromId: Long, val from: String, val lat: Double?,
                        val lon: Double?, val time: Long,
                        var profileCard: String? = null)
    /** Shared hazard pin with client-side expiry. */
    data class Hazard(val lat: Double, val lon: Double, val sev: Int, val type: String,
                      val note: String, val from: String, val fromId: Long,
                      val expiresAt: Long, val time: Long = System.currentTimeMillis()) {
        fun expired(now: Long = System.currentTimeMillis()) = now >= expiresAt
    }
    /** Non-emergency help request (trail assist tier). */
    data class AssistAlert(val fromId: Long, val from: String, val kind: String,
                           val note: String, val lat: Double?, val lon: Double?,
                           val time: Long)
    /** Someone missed their return time + grace. */
    data class OverdueAlert(val fromId: Long, val from: String, val handle: String,
                            val party: String, val desc: String,
                            val lat: Double?, val lon: Double?, val time: Long,
                            /** 0.9.10: movement state + last-check-in
                             *  epoch seconds from the OVERDUE packet. */
                            val moveState: String = "",
                            val lastSeenSec: Long = 0)

    sealed class Ovl {
        data class Sos(val lat: Double?, val lon: Double?) : Ovl()
        object SosCancel : Ovl()
        data class WaypointMsg(val lat: Double, val lon: Double, val name: String,
                               val cat: String = "GEN") : Ovl()
        data class CrumbMsg(val lat: Double, val lon: Double) : Ovl()
        /** Check-in. [auto] = sent by the device's auto check-in budget
         *  (0.9.10), not by a human tap — rendered distinctly. */
        data class Ok(val auto: Boolean = false) : Ovl()
        data class Msg(val text: String) : Ovl()
        data class ProfRequest(val targetHex: String) : Ovl()
        data class Prof(val fromHex: String, val body: String) : Ovl()
        data class ProfHash(val hash: String) : Ovl()
        data class SosProf(val desc: String, val party: String, val medical: String) : Ovl()
        data class Assist(val kind: String, val note: String) : Ovl()
        object AssistCancel : Ovl()
        data class HazardMsg(val lat: Double, val lon: Double, val sev: Int,
                             val type: String, val expH: Int, val note: String) : Ovl()
        data class OverdueMsg(val handle: String, val party: String, val desc: String,
                              val lat: Double?, val lon: Double?,
                              /** Movement state (0.9.10): "moving",
                               *  "still:<epoch seconds of last move>", or
                               *  "" when unknown. Movement is REPORTED,
                               *  never a veto. */
                              val move: String = "",
                              /** "Has not checked in since" epoch seconds
                               *  (0.9.10, wire key `ls`); 0 = not carried. */
                              val lastSeenSec: Long = 0) : Ovl()
        /** Room life events (0.9.10): best-effort courtesy announces on
         *  a room channel — heard only by whoever is in range. */
        data class Join(val room: String) : Ovl()
        data class Leave(val room: String) : Ovl()
        /** Group poll. pollId = 6 lowercase hex; options 2-4. */
        data class Poll(val pollId: String, val question: String,
                       val options: List<String>) : Ovl()
        /** Vote on a poll: 0-based option index. */
        data class Vote(val pollId: String, val idx: Int) : Ovl()
        /** Poll expiry companion (firmware 0.9.3): sent immediately after
         *  its POLL by the creator. minutes 1..10080; receivers anchor
         *  the deadline at the POLL's arrival time + minutes. */
        data class PollX(val pollId: String, val minutes: Int) : Ovl()
        /** Camp bulletin posted in a room (channel carried by the packet). */
        data class Bull(val text: String) : Ovl()
        /** Room admin update (0.9.15): the FULL new admin list for the
         *  room on [channel] (rooms are keyed by channel index, exactly
         *  like bulletins). [admins] = node numbers. Receivers accept an
         *  update only from a current admin — or, for an open room
         *  (no admins yet), as a first claim. An empty list is never a
         *  valid update: the wire cannot un-admin a room. */
        data class Radm(val channel: Int, val admins: List<Long>) : Ovl()
        /** Rig health beacon from a solar/rig node: battery %, charging,
         *  solar watts in, uptime hours. */
        data class Rly(val batt: Int, val charging: Boolean,
                       val solarW: Double, val uptimeH: Int) : Ovl()
        /** Friend verbs (0.9.4) — ADDRESSED PRIVATE_APP packets only. */
        object FrndReq : Ovl()
        object FrndAcc : Ovl()
        object FrndDel : Ovl()
        /** Our friend set echoed to our own radio so Outpost firmware can
         *  enforce the FRIENDS audience: comma-separated 8hex, max 20. */
        data class FrndSet(val csv: String) : Ovl()
        /** Friends-list sharing (0.9.45, batch item 7): an addressed
         *  request for the peer's friends list (names only), and the
         *  answer — "mut=<0|1>;<short>=<long>;…" where mut is the
         *  answerer's permission to reveal which entries are mutual. */
        object FrndListReq : Ovl()
        data class FrndList(val body: String) : Ovl()
        /** The radio's firmware confirming it stored our profile (0.9.4):
         *  hash8 of the stored profile, compared against Profile.hash(). */
        data class ProfAck(val hash: String) : Ovl()
        /** Geo-fence crossing alert (0.9.51, GEOFENCING-SPEC §5.1):
         *  the WATCHED node that crossed, the direction on the wire
         *  ("E" entered / "L" left), and the fence NAME — the wire
         *  carries no coordinates by design. Strict shape only;
         *  anything malformed parses as [Unknown]. */
        data class Fence(val node: Long, val dir: String, val name: String) : Ovl()
        /** A shared fence definition (0.9.89): the owner's full
         *  fence, carried on a tied room's channel. The room tie
         *  itself is the arrival channel — never transmitted. */
        data class FenceDef(val id: String, val owner: Long,
            val lat: Double, val lon: Double, val radiusM: Int,
            val sound: Boolean, val enabled: Boolean,
            val watch: List<Long>, val name: String) : Ovl()
        /** The owner deleted (or untied) a shared fence (0.9.89). */
        data class FenceDel(val id: String, val owner: Long) : Ovl()
        object Unknown : Ovl()
    }

    /** Waypoint categories (4th WP field). GEN = generic (default). */
    val WP_CATS = setOf("CAMP", "WATER", "FUEL", "VIEW", "HAZ", "GEN")

    fun parse(payload: ByteArray): Ovl {
        val s = try { String(payload, Charsets.UTF_8) } catch (_: Exception) { return Ovl.Unknown }
        if (!s.startsWith(MAGIC)) return Ovl.Unknown
        val body = s.removePrefix(MAGIC)
        return when {
            body.startsWith("SOS:") -> {
                val p = body.removePrefix("SOS:").split(",")
                val lat = p.getOrNull(0)?.toDoubleOrNull()
                val lon = p.getOrNull(1)?.toDoubleOrNull()
                Ovl.Sos(lat.takeIf { it != 0.0 }, lon.takeIf { it != 0.0 })
            }
            body == "SOS_CANCEL" -> Ovl.SosCancel
            body.startsWith("WP:") -> {
                val p = body.removePrefix("WP:").split(",", limit = 4)
                val lat = p.getOrNull(0)?.toDoubleOrNull()
                val lon = p.getOrNull(1)?.toDoubleOrNull()
                val name = p.getOrNull(2)?.take(24) ?: "Pin"
                val cat = p.getOrNull(3)?.take(5)?.uppercase()?.takeIf { it in WP_CATS } ?: "GEN"
                if (lat != null && lon != null) Ovl.WaypointMsg(lat, lon, name, cat) else Ovl.Unknown
            }
            body.startsWith("CRUMB:") -> {
                val p = body.removePrefix("CRUMB:").split(",")
                val lat = p.getOrNull(0)?.toDoubleOrNull()
                val lon = p.getOrNull(1)?.toDoubleOrNull()
                if (lat != null && lon != null) Ovl.CrumbMsg(lat, lon) else Ovl.Unknown
            }
            body == "OK" -> Ovl.Ok(auto = false)
            body == "OK:AUTO" -> Ovl.Ok(auto = true)
            body.startsWith("JOIN:") -> Ovl.Join(body.removePrefix("JOIN:").take(24))
            body.startsWith("LEAVE:") -> Ovl.Leave(body.removePrefix("LEAVE:").take(24))
            body.startsWith("MSG:") -> Ovl.Msg(body.removePrefix("MSG:"))
            body.startsWith("PROF?") -> {
                val hex = body.removePrefix("PROF?").removePrefix("<!").removeSuffix(">")
                Ovl.ProfRequest(hex.take(8))
            }
            body.startsWith("PROF:") -> {
                val rest = body.removePrefix("PROF:")
                val i = rest.indexOf(':')
                if (i < 0) Ovl.Unknown
                else Ovl.Prof(rest.substring(0, i).removePrefix("<!").removeSuffix(">").take(8),
                              rest.substring(i + 1))
            }
            body.startsWith("PROFH:") -> Ovl.ProfHash(body.removePrefix("PROFH:").take(8))
            body.startsWith("PROFACK:") -> Ovl.ProfAck(body.removePrefix("PROFACK:").take(8))
            body == "FRND:REQ" -> Ovl.FrndReq
            body == "FRND:ACC" -> Ovl.FrndAcc
            body == "FRND:DEL" -> Ovl.FrndDel
            body.startsWith("FRNDSET:") -> Ovl.FrndSet(body.removePrefix("FRNDSET:").take(200))
            body == "FRNDLIST?" -> Ovl.FrndListReq
            body.startsWith("FRNDLIST:") -> Ovl.FrndList(body.removePrefix("FRNDLIST:").take(400))
            body.startsWith("SOSPROF:") -> {
                val kv = kvPairs(body.removePrefix("SOSPROF:"))
                Ovl.SosProf(kv["d"] ?: "", kv["p"] ?: "", kv["m"] ?: "")
            }
            body.startsWith("ASSIST:") -> {
                val p = body.removePrefix("ASSIST:").split(":", limit = 2)
                Ovl.Assist(p.getOrNull(0)?.take(8)?.uppercase() ?: "OTHER",
                           p.getOrNull(1)?.take(60) ?: "")
            }
            body == "ASSIST_CANCEL" -> Ovl.AssistCancel
            body.startsWith("HAZ:") -> {
                val p = body.removePrefix("HAZ:").split(",", limit = 6)
                val lat = p.getOrNull(0)?.toDoubleOrNull()
                val lon = p.getOrNull(1)?.toDoubleOrNull()
                val sev = p.getOrNull(2)?.toIntOrNull()?.coerceIn(1, 3) ?: 2
                val type = p.getOrNull(3)?.take(8)?.uppercase() ?: "OTHER"
                val expH = p.getOrNull(4)?.toIntOrNull()?.coerceIn(1, 72) ?: 24
                val note = p.getOrNull(5)?.take(40) ?: ""
                if (lat != null && lon != null) Ovl.HazardMsg(lat, lon, sev, type, expH, note)
                else Ovl.Unknown
            }
            body.startsWith("OVERDUE:") -> {
                val kv = kvPairs(body.removePrefix("OVERDUE:"))
                Ovl.OverdueMsg(
                    kv["h"] ?: "", kv["p"] ?: "", kv["d"] ?: "",
                    kv["la"]?.toDoubleOrNull()?.takeIf { it != 0.0 },
                    kv["lo"]?.toDoubleOrNull()?.takeIf { it != 0.0 },
                    kv["mv"] ?: "",
                    kv["ls"]?.toLongOrNull() ?: 0L)
            }
            body.startsWith("POLL:") -> {
                val p = body.removePrefix("POLL:").split(":", limit = 3)
                val id = p.getOrNull(0)?.take(6) ?: ""
                val q = p.getOrNull(1)?.take(60) ?: ""
                val opts = p.getOrNull(2)?.split("|")
                    ?.map { it.take(20) }?.filter { it.isNotEmpty() } ?: emptyList()
                val idOk = id.length == 6 && id.all { c -> c in '0'..'9' || c in 'a'..'f' }
                if (idOk && q.isNotEmpty() && opts.size in 2..4) Ovl.Poll(id, q, opts)
                else Ovl.Unknown
            }
            body.startsWith("POLLX:") -> {
                val p = body.removePrefix("POLLX:").split(":", limit = 2)
                val id = p.getOrNull(0)?.take(6) ?: ""
                val mins = p.getOrNull(1)?.toIntOrNull()
                val idOk = id.length == 6 && id.all { c -> c in '0'..'9' || c in 'a'..'f' }
                if (idOk && mins != null && mins in 1..10080) Ovl.PollX(id, mins)
                else Ovl.Unknown
            }
            body.startsWith("VOTE:") -> {
                val p = body.removePrefix("VOTE:").split(":", limit = 2)
                val id = p.getOrNull(0)?.take(6) ?: ""
                val idx = p.getOrNull(1)?.toIntOrNull()
                val idOk = id.length == 6 && id.all { c -> c in '0'..'9' || c in 'a'..'f' }
                if (idOk && idx != null && idx >= 0) Ovl.Vote(id, idx) else Ovl.Unknown
            }
            body.startsWith("BULL:") -> {
                val t = body.removePrefix("BULL:").take(180)
                if (t.isNotBlank()) Ovl.Bull(t) else Ovl.Unknown
            }
            body.startsWith("RADM:") -> {
                // OVL1:RADM:<channel>:<csv of 8-hex node ids> — strict:
                // any malformed entry fails the whole update.
                val p = body.removePrefix("RADM:").split(":", limit = 2)
                val ch = p.getOrNull(0)?.toIntOrNull()
                val csv = p.getOrNull(1) ?: ""
                val ids = mutableListOf<Long>()
                var ok = ch != null && ch in 0..7 && csv.isNotEmpty()
                if (ok) for (e in csv.split(",")) {
                    val t = e.trim().lowercase()
                    val v = if (t.length == 8 &&
                        t.all { c -> c in '0'..'9' || c in 'a'..'f' })
                        t.toLongOrNull(16) else null
                    if (v == null) { ok = false; break }
                    if (v !in ids) ids.add(v)
                }
                if (ok && ids.size in 1..16) Ovl.Radm(ch!!, ids) else Ovl.Unknown
            }
            body.startsWith("FENCE:") -> {
                // OVL1:FENCE:<node8hex>:<E|L>:<name> — strict shape
                // (console 0.9.97 parseFenceText): exactly 3 fields
                // after the verb, 8 lowercase hex, dir E or L, name
                // non-empty and <= 40 chars (names are sanitized at
                // creation, so a ':' in the name is malformed here).
                val p = body.removePrefix("FENCE:").split(":")
                val nodeHex = p.getOrNull(0) ?: ""
                val dir = p.getOrNull(1) ?: ""
                val name = p.getOrNull(2) ?: ""
                val nodeOk = nodeHex.length == 8 &&
                    nodeHex.all { c -> c in '0'..'9' || c in 'a'..'f' }
                if (p.size == 3 && nodeOk && (dir == "E" || dir == "L") &&
                    name.isNotEmpty() && name.length <= 40)
                    Ovl.Fence(nodeHex.toLong(16), dir, name)
                else Ovl.Unknown
            }
            body.startsWith("FDEF:") -> {
                // OVL1:FDEF:<id>:<owner8>:<latE6>:<lonE6>:<radius>:
                // <snd>:<en>:<watchCsv|->:<nameB64> — strict shape.
                val p = body.removePrefix("FDEF:").split(":")
                val id = p.getOrNull(0) ?: ""
                val ownerHex = p.getOrNull(1) ?: ""
                val ownerOk = ownerHex.length == 8 && ownerHex.all {
                    c -> c in '0'..'9' || c in 'a'..'f' }
                val latE6 = p.getOrNull(2)?.toIntOrNull()
                val lonE6 = p.getOrNull(3)?.toIntOrNull()
                val radius = p.getOrNull(4)?.toIntOrNull()
                val snd = p.getOrNull(5)
                val en = p.getOrNull(6)
                val watchCsv = p.getOrNull(7) ?: ""
                val name = try {
                    String(java.util.Base64.getUrlDecoder()
                        .decode(p.getOrNull(8) ?: ""),
                        Charsets.UTF_8)
                } catch (e: Exception) { "" }
                val watch = mutableListOf<Long>()
                var watchOk = true
                if (watchCsv != "-") {
                    for (t in watchCsv.split(",")) {
                        val v = if (t.length == 8 && t.all {
                            c -> c in '0'..'9' || c in 'a'..'f' })
                            t.toLongOrNull(16) else null
                        if (v == null) { watchOk = false; break }
                        watch.add(v)
                    }
                }
                if (p.size == 9 && id.length == 8 && id.all {
                        c -> c in '0'..'9' || c in 'a'..'f' } &&
                    ownerOk && latE6 != null &&
                    latE6 in -90000000..90000000 && lonE6 != null &&
                    lonE6 in -180000000..180000000 && radius != null &&
                    radius in 25..5000 && (snd == "0" || snd == "1") &&
                    (en == "0" || en == "1") && watchOk &&
                    watch.size <= 32 && name.isNotEmpty() &&
                    name.length <= 40)
                    Ovl.FenceDef(id, ownerHex.toLong(16),
                        latE6 / 1e6, lonE6 / 1e6, radius,
                        snd == "1", en == "1", watch, name)
                else Ovl.Unknown
            }
            body.startsWith("FDEL:") -> {
                // OVL1:FDEL:<id>:<owner8>
                val p = body.removePrefix("FDEL:").split(":")
                val id = p.getOrNull(0) ?: ""
                val ownerHex = p.getOrNull(1) ?: ""
                val ownerOk = ownerHex.length == 8 && ownerHex.all {
                    c -> c in '0'..'9' || c in 'a'..'f' }
                if (p.size == 2 && id.length == 8 && id.all {
                        c -> c in '0'..'9' || c in 'a'..'f' } && ownerOk)
                    Ovl.FenceDel(id, ownerHex.toLong(16))
                else Ovl.Unknown
            }
            body.startsWith("RLY:") -> {
                val p = body.removePrefix("RLY:").split(":")
                val batt = p.getOrNull(0)?.toIntOrNull()?.coerceIn(0, 100)
                val chg = p.getOrNull(1)?.toIntOrNull()
                val sol = p.getOrNull(2)?.toDoubleOrNull()
                val up = p.getOrNull(3)?.toIntOrNull()
                if (batt != null && chg != null && sol != null && up != null)
                    Ovl.Rly(batt, chg != 0, sol, up) else Ovl.Unknown
            }
            else -> Ovl.Unknown
        }
    }

    private fun kvPairs(s: String): Map<String, String> =
        s.split(";").mapNotNull { part ->
            val i = part.indexOf('=')
            if (i < 0) null else part.substring(0, i) to part.substring(i + 1)
        }.toMap()

    fun buildSos(lat: Double?, lon: Double?): ByteArray =
        "$MAGIC${"SOS"}:${fmt(lat)},${fmt(lon)}".toByteArray()
    fun buildSosCancel(): ByteArray = "${MAGIC}SOS_CANCEL".toByteArray()
    fun buildCrumbCtl(on: Boolean): ByteArray = "${MAGIC}CRUMB_${if (on) "ON" else "OFF"}".toByteArray()
    fun buildWaypoint(lat: Double, lon: Double, name: String, cat: String = "GEN"): ByteArray {
        val c = cat.take(5).uppercase().takeIf { it in WP_CATS } ?: "GEN"
        return "$MAGIC${"WP"}:${fmt(lat)},${fmt(lon)},${name.take(24).replace(",", " ")},$c".toByteArray()
    }
    /** Manual check-in: plain OVL1:OK. Auto check-in (sent by the
     *  budget, not a human): OVL1:OK:AUTO — labeled on the wire so
     *  every client renders it distinctly (0.9.10). */
    fun buildOk(auto: Boolean = false): ByteArray =
        "${MAGIC}OK${if (auto) ":AUTO" else ""}".toByteArray()

    /** Best-effort room life announces (0.9.10). */
    fun buildJoin(room: String): ByteArray =
        "${MAGIC}JOIN:${room.replace(":", " ").replace(";", " ").take(24)}".toByteArray()
    fun buildLeave(room: String): ByteArray =
        "${MAGIC}LEAVE:${room.replace(":", " ").replace(";", " ").take(24)}".toByteArray()
    fun buildMsg(text: String): ByteArray = "${MAGIC}MSG:${text.take(140)}".toByteArray()

    // ---------- Phase 2: polls ----------

    /** Create a group poll. pollId = 6 lowercase hex chars, random per poll. */
    fun buildPoll(question: String, options: List<String>): ByteArray =
        buildPollWithId(question, options).second

    /** Same as [buildPoll] but also returns the minted poll id — the
     *  creator's client needs it to anchor the expiry (POLLX) locally. */
    fun buildPollWithId(question: String, options: List<String>): Pair<String, ByteArray> {
        val rnd = java.security.SecureRandom()
        val id = "%06x".format(rnd.nextInt(0x1000000))
        fun c(s: String) = s.replace(':', ' ').replace('|', ' ').trim()
        val q = c(question).take(60)
        val opts = options.map { c(it).take(20) }.filter { it.isNotEmpty() }.take(4)
        require(opts.size >= 2) { "need 2+ options" }
        var body = "${MAGIC}POLL:$id:$q:${opts.joinToString("|")}"
        // hard cap ~200 bytes: trim the question first
        while (body.toByteArray(Charsets.UTF_8).size > 200 && q.length > 10) {
            body = "${MAGIC}POLL:$id:${q.take(q.length - 10)}:${opts.joinToString("|")}"
        }
        return id to body.toByteArray(Charsets.UTF_8)
    }

    /** Poll expiry companion — sent right after its POLL (firmware
     *  0.9.3 semantics): OVL1:POLLX:<pollId>:<minutes>. */
    fun buildPollX(pollId: String, minutes: Int): ByteArray =
        "${MAGIC}POLLX:${pollId.take(6)}:${minutes.coerceIn(1, 10080)}".toByteArray()

    /** Vote on a poll: 0-based option index. */
    fun buildVote(pollId: String, idx: Int): ByteArray =
        "${MAGIC}VOTE:${pollId.take(6)}:${idx.coerceAtLeast(0)}".toByteArray()

    /** Camp bulletin for a room (≤180 chars, single line). */
    fun buildBull(text: String): ByteArray =
        "${MAGIC}BULL:${text.replace("\n", " ").take(180)}".toByteArray()

    /** Geo-fence crossing alert (0.9.51): OVL1:FENCE:<node8hex>:
     *  <E|L>:<name> — [nodeHex] is the WATCHED node (the subject, not
     *  the reporter); the name is the reporter's fence name, already
     *  sanitized, capped at 40 chars. Carries no coordinates. */
    fun buildFence(nodeHex: String, dir: String, name: String): ByteArray =
        "${MAGIC}FENCE:${nodeHex.take(8)}:${if (dir == "L") "L" else "E"}:${name.take(40)}"
            .toByteArray()

    /** Shared fence definition (0.9.89): OVL1:FDEF:<id>:<owner8>:
     *  <latE6>:<lonE6>:<radiusM>:<snd>:<en>:<watchCsv|->:<nameB64>.
     *  Sent on each tied room's channel when the owner saves the
     *  fence; receiving phones file it tied to the arrival channel. */
    fun buildFenceDef(id: String, owner: Long, lat: Double,
        lon: Double, radiusM: Int, sound: Boolean, enabled: Boolean,
        watch: List<Long>, name: String): ByteArray {
        val nameB64 = java.util.Base64.getUrlEncoder()
            .withoutPadding()
            .encodeToString(name.take(40).toByteArray(Charsets.UTF_8))
        val watchCsv = if (watch.isEmpty()) "-" else
            watch.joinToString(",") { "%08x".format(it.toInt()) }
        return ("${MAGIC}FDEF:${id}:${"%08x".format(owner.toInt())}:" +
            "${(lat * 1e6).toInt()}:${(lon * 1e6).toInt()}:" +
            "${radiusM.coerceIn(25, 5000)}:${if (sound) 1 else 0}:" +
            "${if (enabled) 1 else 0}:${watchCsv}:${nameB64}")
            .toByteArray()
    }

    /** Shared fence delete (0.9.89): OVL1:FDEL:<id>:<owner8>. */
    fun buildFenceDel(id: String, owner: Long): ByteArray =
        "${MAGIC}FDEL:${id}:${"%08x".format(owner.toInt())}"
            .toByteArray()

    /** Room admin update (0.9.15): OVL1:RADM:<channel>:<csv of 8-hex
     *  node ids> — the room's FULL new admin list (first entry is
     *  conventionally the creator). Broadcast on the room channel
     *  after any admin change or admin claim. */
    fun buildRadm(channel: Int, admins: List<Long>): ByteArray =
        "${MAGIC}RADM:${channel.coerceIn(0, 7)}:${admins.take(16)
            .joinToString(",") { "%08x".format(it.toInt()) }}".toByteArray()

    // NOTE: OVL1:RLY beacons are parse-only here — sending is a future
    // firmware job (the rig node reports its own solar/battery state).

    // ---------- Phase 1: profiles, assist tier, hazards, overdue ----------

    /** Targeted profile request. targetHex = 8-hex node id without '!'. */
    fun buildProfRequest(targetHex: String): ByteArray =
        "$MAGIC${"PROF?"}<!${targetHex.take(8)}>".toByteArray()

    fun buildProfHash(hash: String): ByteArray =
        "${MAGIC}PROFH:${hash.take(8)}".toByteArray()

    // ---------- 0.9.4: friends + profile-on-radio ----------

    /** Friend verbs — always sent ADDRESSED on PRIVATE_APP. */
    fun buildFrndReq(): ByteArray = "${MAGIC}FRND:REQ".toByteArray()
    fun buildFrndAcc(): ByteArray = "${MAGIC}FRND:ACC".toByteArray()
    fun buildFrndDel(): ByteArray = "${MAGIC}FRND:DEL".toByteArray()

    /** Friend set pushed to our own radio (dest = myNodeNum) so Outpost
     *  firmware can enforce the FRIENDS audience. csv = comma-separated
     *  8hex node numbers, max 20 entries. */
    fun buildFrndSet(csv: String): ByteArray =
        "${MAGIC}FRNDSET:${csv.take(200)}".toByteArray()

    /** Store our profile on the connected radio (dest = myNodeNum);
     *  [wire] = Profile.encode(includeMedical = true). */
    fun buildProfSet(wire: String): ByteArray =
        "${MAGIC}PROFSET:$wire".toByteArray(Charsets.UTF_8)

    /** Friends-list sharing verbs (0.9.45) — addressed, like the
     *  other friend verbs. The answer body is names only:
     *  "mut=<0|1>;<short>=<long>;…" (see Ovl.FrndList). */
    fun buildFrndListReq(): ByteArray = "${MAGIC}FRNDLIST?".toByteArray()
    fun buildFrndList(body: String): ByteArray =
        "${MAGIC}FRNDLIST:${body.take(400)}".toByteArray(Charsets.UTF_8)

    /** Audience config paired with PROFSET: aud/med tiers PUBLIC|ROOM|ASK|OFF.
     *  0.9.45: the pick-list tiers append their chosen sets —
     *  fr= comma-separated 8hex friends (FRIENDS_PICK), rm=
     *  comma-separated channel indexes (ROOMS_PICK) — omitted when
     *  the tier carries no set. */
    fun buildProfCfg(aud: String, med: String, fr: String = "", rm: String = ""): ByteArray =
        ("${MAGIC}PROFCFG:aud=$aud,med=$med" +
            (if (fr.isNotEmpty()) ",fr=$fr" else "") +
            (if (rm.isNotEmpty()) ",rm=$rm" else "")).toByteArray()

    /** Profile response (broadcast; privacy enforced by channel). wire = Profile.encode(). */
    fun buildProf(fromHex: String, wire: String): ByteArray =
        "${MAGIC}PROF:<!${fromHex.take(8)}>:$wire".toByteArray()

    /** Profile card attached to every SOS (emergency override for medical). */
    fun buildSosProf(desc: String, party: String, medical: String): ByteArray {
        fun c(s: String) = s.replace(';', ' ').replace('=', ' ').trim()
        return "${MAGIC}SOSPROF:d=${c(desc).take(40)};p=${c(party).take(24)};m=${c(medical).take(60)}".toByteArray()
    }

    /** Non-emergency help. kind = TUG | JUMP | TOOLS | OTHER. */
    fun buildAssist(kind: String, note: String): ByteArray =
        "${MAGIC}ASSIST:${kind.take(8).uppercase()}:${note.take(60).replace(":", " ")}".toByteArray()
    fun buildAssistCancel(): ByteArray = "${MAGIC}ASSIST_CANCEL".toByteArray()

    /** Hazard pin. type = WASHOUT|TREE|WATER|ROCK|MUD|SNOW|OTHER. expH = hours until expiry. */
    fun buildHazard(lat: Double, lon: Double, sev: Int, type: String, expH: Int, note: String): ByteArray =
        ("${MAGIC}HAZ:${fmt(lat)},${fmt(lon)},${sev.coerceIn(1, 3)}," +
            "${type.take(8).uppercase()},${expH.coerceIn(1, 72)}," +
            note.take(40).replace(",", " ")).toByteArray()

    /** Overdue escalation broadcast. 0.9.10: [moveState] rides as
     *  `mv` ("moving" / "still:<epoch s>") and [lastCheckinSec] as
     *  `ls` — "has not checked in since" — when known. */
    fun buildOverdue(p: Profile, lat: Double?, lon: Double?,
                     moveState: String = "", lastCheckinSec: Long = 0): ByteArray {
        fun c(s: String) = s.replace(';', ' ').replace('=', ' ').trim()
        var body = "${MAGIC}OVERDUE:h=${c(p.handle).take(16)};p=${c(p.partySize).take(24)};" +
            "d=${c(p.descriptor()).take(40)};la=${fmt(lat)};lo=${fmt(lon)}"
        if (moveState.isNotBlank()) body += ";mv=${c(moveState).take(20)}"
        if (lastCheckinSec > 0) body += ";ls=$lastCheckinSec"
        return body.toByteArray()
    }

    private fun fmt(v: Double?): String =
        if (v == null) "0" else "%.6f".format(v)
}
