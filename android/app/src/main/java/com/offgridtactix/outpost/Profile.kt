package com.offgridtactix.outpost

import android.content.Context
import org.json.JSONObject

/** Activity Archetype — PERSON profiles only (wire `a=`, one letter).
 *  Final taxonomy 2026-10-22 (docs/PROTOCOL.md): O/C/H/U/R + Leisure
 *  `L`. Hunter and Angler MERGED into Hunting/Fishing (0.9.13, console
 *  parity): writers emit `U`; the legacy Angler code `A` still decodes
 *  to Hunting/Fishing forever. Non-Person profiles carry no `a=` at
 *  all. Explorer / Traveler `E` added 0.9.21 (owner decision
 *  2026-10-24) — general travel and road-tripping. */
enum class Archetype(val code: String, val label: String) {
    OFFROADER("O", "Offroader / Overlander"),
    CAMPER("C", "Camper / RVer"),
    HIKER("H", "Hiker"),
    EXPLORER("E", "Explorer / Traveler"),
    HUNTER("U", "Hunting/Fishing"),
    RESPONDER("R", "First Responder"),
    LEISURE("L", "Leisure");

    companion object {
        fun fromCode(c: String?): Archetype = when (c) {
            // Legacy Angler `A` renders as the merged Hunting/Fishing.
            "A" -> HUNTER
            else -> values().firstOrNull { it.code == c } ?: OFFROADER
        }
        fun labelOf(c: String?): String? = when (c) {
            "A" -> HUNTER.label
            else -> values().firstOrNull { it.code == c }?.label
        }
    }
}
enum class ShareMode { OFF, ASK, CONVOY, PUBLIC,
    // 0.9.45 (batch item 6): audience granularity — the FRIENDS
    // tier the wire has always named, the combined Friends /
    // Private Rooms tier, and the two pick-list tiers (the chosen
    // sets live on Profile as audFriends / audRooms).
    FRIENDS, FRIENDS_ROOMS, FRIENDS_PICK, ROOMS_PICK }
/** Medical notes are NEVER public — only ask-first or convoy-only. */
enum class MedicalShare { ASK, CONVOY }
/**
 * What this profile represents — the node's device function (owner
 * taxonomy, 2026-10-21). UI labels: Person / Vehicle / Outpost /
 * Repeater / Station / Tracker.
 * PERSON = a human carrying this radio (no `k` marker — the default).
 * RIG = a vehicle-mounted node speaking for the rig; the UI calls it
 *      "Vehicle" everywhere, but the enum and wire marker STAY `RIG`
 *      (`k=RIG`) for compatibility.
 * OUTPOST = a fixed station at home / long-term camp, always on (`k=OUT`).
 *      Outpost and Basecamp MERGED into Outpost (0.9.13, console
 *      parity): writers never emit `k=BASE`; readers treat the legacy
 *      `k=BASE` as Outpost forever.
 * REPEATER = a coverage relay, mostly unattended (`k=RPT`).
 * TRACKER = a position beacon — its job is to be tracked (a tracker unit,
 *      an asset, a dropped pack); position-first, minimal profile (`k=TRK`,
 *      added 0.9.4 — the field set is handle/party only).
 * STATION = fixed unattended sensing equipment and infrastructure
 *      (`k=STA`, added 0.9.9 for taxonomy parity).
 * The three stationary kinds (OUTPOST / REPEATER / STATION)
 * carry power / antenna / services fields (wire `pw` / `ah` / `sv`) and
 * a permanence marker (wire `tp=T|P`; default: Permanent).
 */
enum class ProfileKind { PERSON, RIG, OUTPOST, REPEATER, TRACKER, STATION }

/**
 * Local user profile, shareable on the mesh via OVL1:PROF.
 * Per-archetype fields so offroaders, campers/RVers, and hikers each get
 * fields that matter to them. Stored locally; nothing leaves the phone
 * except what the share mode allows.
 */
data class Profile(
    var archetype: Archetype = Archetype.OFFROADER,
    /** PERSON (handheld) or RIG (vehicle node). Wire marker `k=RIG`; absent = person. */
    var kind: ProfileKind = ProfileKind.PERSON,
    /** Person profiles only: 8-hex node number of my rig node (wire `rig=`).
     *  Like `v=`, envelope metadata — EXCLUDED from the PROF hash. */
    var rig: String = "",
    /** RIG profiles only (0.9.65): node numbers of this rig's operators
     *  (wire `op=`, comma-separated 8-hex, max 4 entries). The rig side
     *  of rig-link mutual confirmation: a person's `rig=` link to this
     *  node renders CONFIRMED on clients only when that person is named
     *  here; otherwise it renders as an unconfirmed claim. A meta key
     *  like `rig=` — emitted in the meta block and carried in the hash. */
    var operators: List<String> = emptyList(),
    var handle: String = "",
    var partySize: String = "",
    /** Public status line (wire `st=`, 0.9.10, max 80 chars): "at the
     *  trailhead", "rolling in 20". Rides the profile hash like any
     *  content field; also written to the radio's Meshtastic User via
     *  setOwner by the Own Node settings editor. */
    var status: String = "",
    /** Free-text line (wire `cu=`, 0.9.41, console 0.9.92 parity):
     *  ONE field for every profile, cap 60 chars, labeled per Person
     *  Activity in the editor (see currentFieldLabel) and shown on
     *  profile surfaces headed "Currently". A content field — it
     *  rides the PROF hash like h=/p= do. Deliberately NOT the
     *  status line: st= keeps its own field, label, and meaning, so
     *  console-written and app-written profiles read each other's
     *  cu= identically. */
    var current: String = "",
    /** Vehicle kind only: vehicle-type code (wire `vt`, 0.9.4) — one of
     *  VEHICLE_TYPES' codes, "" = unspecified. Content, not meta: it IS
     *  part of the profile hash. */
    var vehicleType: String = "",
    /** Stationary kinds only: permanence (wire `tp`): "T" temporary /
     *  "P" permanent / "" = unset (receivers show the kind default:
     *  Permanent). */
    var permanence: String = "",
    /** Tracker kind only: what is being tracked (wire `tt`):
     *  P person / A animal / V vehicle / O object / "" = unspecified. */
    var trackerType: String = "",
    // offroader
    var vehicleMake: String = "",
    var vehicleModel: String = "",
    var vehicleColor: String = "",
    var mods: String = "",
    var hasWinch: Boolean = false,
    var hasStraps: Boolean = false,
    var hasJack: Boolean = false,
    var canAssist: Boolean = false,
    // camper / RVer
    var rigType: String = "",
    var siteName: String = "",
    var nightsStaying: String = "",
    // hiker
    var trailhead: String = "",
    var plannedRoute: String = "",
    var expectedReturn: String = "",
    // stationary kinds (OUTPOST / REPEATER / STATION) — wire pw / ah / sv
    var powerSource: String = "",
    var antennaHeight: String = "",
    var services: String = "",
    // sensitive — never PUBLIC
    var medical: String = "",
    var shareMode: ShareMode = ShareMode.ASK,
    var medicalShare: MedicalShare = MedicalShare.ASK,
    /** Pick-list audiences (0.9.45): for FRIENDS_PICK, the chosen
     *  friends' node ids as lowercase 8-hex; for ROOMS_PICK, the
     *  chosen private rooms' channel indexes. Empty = nobody /
     *  no room (the tier answers no one until a pick exists). */
    var audFriends: MutableSet<String> = mutableSetOf(),
    var audRooms: MutableSet<Int> = mutableSetOf(),
    /** Outpost version the sender runs (wire `v=`, e.g. "0.7.0"). Set on decode; not stored. */
    var version: String = ""
) {
    /** One-line descriptor used in SOS cards and overdue notices.
     *  Camper and Hiker have their own detail sets; every other
     *  archetype (Offroader, Explorer/Traveler, Hunting/Fishing,
     *  Responder, Leisure) describes via the vehicle fields — the
     *  console's rule too. */
    fun descriptor(): String = when (archetype) {
        Archetype.CAMPER -> (if (rigType.isNotBlank()) rigType else "Camper") +
            (if (siteName.isNotBlank()) " · $siteName" else "")
        Archetype.HIKER -> (if (trailhead.isNotBlank()) trailhead else "Hiker") +
            (if (plannedRoute.isNotBlank()) " · $plannedRoute" else "")
        else -> listOf(vehicleColor, vehicleMake, vehicleModel)
            .filter { it.isNotBlank() }.joinToString(" ").ifBlank { "Vehicle" }
    }

    private fun clean(s: String) = s.replace(';', ' ').replace('=', ' ').replace(',', ' ').trim()

    /** True for the stationary Node Types (Outpost / Repeater /
     *  Station) — the kinds that carry pw/ah/sv and `tp`. */
    val isStation: Boolean get() = kind == ProfileKind.OUTPOST ||
        kind == ProfileKind.REPEATER || kind == ProfileKind.STATION

    /** The permanence this node renders as: the chosen `tp`, else the
     *  kind default (Permanent for every stationary kind — the merged
     *  Outpost kind took the Permanent default in 0.9.13). "" for
     *  non-stationary kinds. */
    fun permanenceShown(): String = when {
        !isStation -> ""
        permanence == "T" || permanence == "P" -> permanence
        else -> "P"
    }

    /** Basecamp (0.9.41, console 0.9.91 parity): not a kind of its
     *  own — the Outpost kind carrying tp=T, a temporary camp.
     *  Storage mapping: Basecamp = k=OUT + tp=T; Outpost = k=OUT +
     *  tp=P; legacy k=BASE decodes as Basecamp (decode defaults its
     *  tp to T). Every surface that names a node's kind goes through
     *  kindLabel() below so they can never disagree. */
    fun isBasecamp(): Boolean =
        kind == ProfileKind.OUTPOST && permanenceShown() == "T"

    /** The kind word surfaces show for THIS profile — Basecamp
     *  resolved, Vehicle for the RIG kind (the console's
     *  profKindLabel). Kind-only callers that have no profile (the
     *  Lua host API, kind filters) keep the plain kind names. */
    fun kindLabel(): String = when (kind) {
        ProfileKind.PERSON -> "Person"
        ProfileKind.RIG -> "Vehicle"
        ProfileKind.OUTPOST -> if (isBasecamp()) "Basecamp" else "Outpost"
        ProfileKind.REPEATER -> "Repeater"
        ProfileKind.TRACKER -> "Tracker"
        ProfileKind.STATION -> "Station"
    }

    /** Editor label for the free-text cu= field — ONE field for
     *  every profile; only its label is tailored, by Person
     *  Activity (owner matrix, 2026-10-29; the console's
     *  PF_CUR_LABEL table, verbatim). The text itself is
     *  activity-independent: it persists untouched across Activity
     *  changes. Offroader/Overlander and Camper/RVer carry no set
     *  label — the vehicle block leads for them — so they (and
     *  every non-Person kind) get the field's plain name,
     *  "Currently", which is also how profile surfaces head it. */
    fun currentFieldLabel(): String = when {
        kind != ProfileKind.PERSON -> "Currently"
        else -> when (archetype) {
            Archetype.LEISURE -> "What I'm up to"
            Archetype.EXPLORER -> "What I'm exploring / traveling to"
            Archetype.HIKER -> "Trail I'm on"
            Archetype.HUNTER -> "What I'm after"
            Archetype.RESPONDER -> "My role / unit"
            else -> "Currently"
        }
    }

    private fun vehicleFields(f: MutableMap<String, String>) {
        f["vm"] = clean(vehicleMake.take(16))
        f["vmo"] = clean(vehicleModel.take(16))
        f["vc"] = clean(vehicleColor.take(12))
        f["mo"] = clean(mods.take(30))
        val g = buildString {
            if (hasWinch) append('w'); if (hasStraps) append('s'); if (hasJack) append('j')
        }
        if (g.isNotEmpty()) f["g"] = g
        if (canAssist) f["ca"] = "1"
    }

    /**
     * Compact k=v wire body for OVL1:PROF. includeMedical=true only when the
     * share context allows (convoy channel, or an ASK the user approved).
     * Hard-capped near ~190 bytes so it fits one mesh packet.
     * version = our Outpost version (e.g. "0.8.0"); "" omits it.
     *
     * 0.9.9 field order mirrors the console's canonical encode exactly:
     * h, p, [Person: a= + archetype details | RIG: vehicle details],
     * [station fields pw/ah/sv], then the meta block (k=, vt=, tp=, tt=,
     * rig=, v=), then m= last. 0.9.41: cu= rides right after p=
     * (console 0.9.92 placement), ahead of the app-side st=. `a=` is PERSON-only: non-Person kinds
     * never emit it (receivers ignore a stray legacy one). Archetype
     * detail sets: Camper → rt/sn/ns, Hiker → th/pr/er, every other
     * archetype and the Vehicle kind → the vehicle field set.
     */
    fun encode(includeMedical: Boolean, version: String = "", includeMeta: Boolean = true): String {
        val f = linkedMapOf<String, String>()
        f["h"] = clean(handle.take(16))
        f["p"] = clean(partySize.take(24))
        // Free-text line (0.9.41, wire cu=): rides right after
        // h=/p= exactly as the console's encode places it, cap 60,
        // a content field (in the hash, never budget-dropped).
        f["cu"] = clean(current.take(60))
        f["st"] = clean(status.take(80))
        when (kind) {
            ProfileKind.PERSON -> {
                f["a"] = archetype.code
                when (archetype) {
                    Archetype.CAMPER -> {
                        f["rt"] = clean(rigType.take(20))
                        f["sn"] = clean(siteName.take(20))
                        f["ns"] = clean(nightsStaying.take(8))
                    }
                    Archetype.HIKER -> {
                        f["th"] = clean(trailhead.take(24))
                        f["pr"] = clean(plannedRoute.take(30))
                        f["er"] = clean(expectedReturn.take(12))
                    }
                    else -> vehicleFields(f)
                }
            }
            ProfileKind.RIG -> vehicleFields(f)
            else -> {}
        }
        if (isStation) {
            f["pw"] = clean(powerSource.take(16))
            f["ah"] = clean(antennaHeight.take(8))
            f["sv"] = clean(services.take(30))
        }
        if (includeMeta) {
            when (kind) {
                ProfileKind.RIG -> f["k"] = "RIG"
                ProfileKind.OUTPOST -> f["k"] = "OUT"
                ProfileKind.REPEATER -> f["k"] = "RPT"
                ProfileKind.TRACKER -> f["k"] = "TRK"
                ProfileKind.STATION -> f["k"] = "STA"
                ProfileKind.PERSON -> {}
            }
            if (kind == ProfileKind.RIG && vehicleType.isNotBlank())
                f["vt"] = clean(vehicleType.uppercase().take(4))
            if (isStation) f["tp"] = permanenceShown()
            if (kind == ProfileKind.TRACKER && trackerType.isNotBlank())
                f["tt"] = clean(trackerType.uppercase().take(1))
            if (kind == ProfileKind.PERSON && rig.isNotBlank())
                f["rig"] = clean(rig.lowercase().take(8))
            if (kind == ProfileKind.RIG && operators.isNotEmpty())
                f["op"] = operators.map { it.lowercase().take(8) }
                    .filter { it.length == 8 }.take(4).joinToString(",")
            if (version.isNotBlank()) f["v"] = clean(version.take(8))
        }
        if (includeMedical && medical.isNotBlank()) f["m"] = clean(medical.take(60))
        fun body() = f.entries.filter { it.value.isNotBlank() }
            .joinToString(";") { "${it.key}=${it.value}" }
        var b = body()
        for (drop in listOf("mo", "m", "pr", "ns", "er")) {
            if (b.toByteArray(Charsets.UTF_8).size <= 190) break
            f.remove(drop); b = body()
        }
        return b
    }

    /**
     * 8-hex FNV-1a (offset 0x811c9dc5, prime 0x01000193) over the FULL
     * canonical body — every content and meta key (`k`, `vt`, `tp`,
     * `tt`, `rig`), excluding only medical (never hashed, matching the
     * console: its Prof.hash runs over the no-medical encode) and `v=`
     * (transport decoration the console never emits). Advertised via
     * OVL1:PROFH and echoed by the radio in PROFACK. 0.9.9: the meta
     * keys are IN — through 0.9.8 they were excluded, so a kind or
     * vehicle-type change never moved the hash.
     */
    fun hash(): String = fnv1a(encode(false, includeMeta = true))

    companion object {
        /** FNV-1a 32-bit over the UTF-8 bytes of [s], 8 lowercase hex. */
        fun fnv1a(s: String): String {
            var h = 0x811c9dc5L
            for (b in s.toByteArray(Charsets.UTF_8)) {
                h = h xor (b.toLong() and 0xFF)
                h = (h * 0x01000193L) and 0xFFFFFFFFL
            }
            return "%08x".format(h)
        }

        /** Vehicle-type picker list (0.9.4, owner's final list; BOAT and
         *  AIR added 0.9.9 for taxonomy parity): label → wire code
         *  stored under `vt`. No "Pickup Truck" entry — dropped by the
         *  owner when the list was finalized. */
        val VEHICLE_TYPES: List<Pair<String, String>> = listOf(
            "Car" to "CAR",
            "Offroader" to "OFF",
            "Overlander" to "OVL",
            "Camper/RV" to "CAM",
            "Van" to "VAN",
            "Motorcycle" to "MOTO",
            "UTV / Side-by-Side" to "UTV",
            "Trailer" to "TRL",
            "Recovery" to "REC",
            "Medical" to "MED",
            "Boat" to "BOAT",
            "Aircraft" to "AIR"
        )

        /** Display label for a `vt` code, or null when unknown/unspecified. */
        fun vehicleTypeLabel(code: String): String? =
            VEHICLE_TYPES.firstOrNull { it.second == code.uppercase() }?.first

        /** Tracker-type picker list (wire `tt`, 0.9.9): label → code. */
        val TRACKER_TYPES: List<Pair<String, String>> = listOf(
            "Person" to "P",
            "Animal" to "A",
            "Vehicle" to "V",
            "Object" to "O"
        )

        /** Display label for a `tt` code, or null when unknown/unspecified. */
        fun trackerTypeLabel(code: String): String? =
            TRACKER_TYPES.firstOrNull { it.second == code.uppercase() }?.first

        fun decode(body: String): Profile {
            val p = Profile()
            val kv = body.split(";").mapNotNull { s ->
                val i = s.indexOf('=')
                if (i < 0) null else s.substring(0, i) to s.substring(i + 1)
            }.toMap()
            p.handle = kv["h"] ?: ""
            // Backward-compatible: unknown/absent markers read as PERSON.
            p.kind = when (kv["k"]) {
                "RIG" -> ProfileKind.RIG
                "OUT" -> ProfileKind.OUTPOST
                // Legacy Basecamp merged into Outpost (0.9.13) — a
                // `k=BASE` body reads as Outpost forever.
                "BASE" -> ProfileKind.OUTPOST
                "RPT" -> ProfileKind.REPEATER
                "TRK" -> ProfileKind.TRACKER
                "STA" -> ProfileKind.STATION
                else -> ProfileKind.PERSON
            }
            p.vehicleType = (kv["vt"] ?: "").uppercase().take(4)
                .takeIf { vehicleTypeLabel(it) != null } ?: ""
            // A legacy `k=BASE` body with no explicit tp is a
            // Basecamp (0.9.41) — default its permanence to T so it
            // displays as one (see isBasecamp()).
            p.permanence = (kv["tp"] ?: "").uppercase().take(1)
                .takeIf { it == "T" || it == "P" }
                ?: if (kv["k"] == "BASE") "T" else ""
            p.trackerType = (kv["tt"] ?: "").uppercase().take(1)
                .takeIf { trackerTypeLabel(it) != null } ?: ""
            p.rig = (kv["rig"] ?: "").lowercase()
                .takeIf { it.length == 8 && it.all { c -> c in '0'..'9' || c in 'a'..'f' } } ?: ""
            // Operators (0.9.65): comma-separated 8-hex entries; whole
            // valid entries only, at most 4. Absent/garbled = no list.
            p.operators = (kv["op"] ?: "").lowercase().split(",")
                .map { it.trim() }
                .filter { it.length == 8 && it.all { c -> c in '0'..'9' || c in 'a'..'f' } }
                .take(4)
            p.partySize = kv["p"] ?: ""
            p.current = kv["cu"] ?: ""
            p.status = kv["st"] ?: ""
            // `a=` is Person-only meaning; a stray one on a non-Person
            // body is decoded but never rendered or re-emitted.
            p.archetype = Archetype.fromCode(kv["a"])
            p.vehicleMake = kv["vm"] ?: ""; p.vehicleModel = kv["vmo"] ?: ""
            p.vehicleColor = kv["vc"] ?: ""; p.mods = kv["mo"] ?: ""
            val g = kv["g"] ?: ""
            p.hasWinch = 'w' in g; p.hasStraps = 's' in g; p.hasJack = 'j' in g
            p.canAssist = kv["ca"] == "1"
            p.rigType = kv["rt"] ?: ""; p.siteName = kv["sn"] ?: ""; p.nightsStaying = kv["ns"] ?: ""
            p.trailhead = kv["th"] ?: ""; p.plannedRoute = kv["pr"] ?: ""; p.expectedReturn = kv["er"] ?: ""
            p.powerSource = kv["pw"] ?: ""
            p.antennaHeight = kv["ah"] ?: ""
            p.services = kv["sv"] ?: ""
            p.medical = kv["m"] ?: ""
            p.version = kv["v"] ?: ""
            return p
        }

        /** Human-readable multi-line card for dialogs. */
        fun card(p: Profile): String {
            val sb = StringBuilder()
            if (p.handle.isNotBlank()) sb.append("Handle: ${p.handle}\n")
            if (p.status.isNotBlank()) sb.append("Status: ${p.status}\n")
            // The free-text cu= field heads as "Currently: …" on
            // profile surfaces (0.9.41, console parity).
            if (p.current.isNotBlank()) sb.append("Currently: ${p.current}\n")
            if (p.partySize.isNotBlank()) sb.append("Party Size: ${p.partySize}\n")
            when (p.archetype) {
                Archetype.CAMPER -> {
                    if (p.rigType.isNotBlank()) sb.append("Camper Type: ${p.rigType}\n")
                    if (p.siteName.isNotBlank()) sb.append("Campsite Name or Number: ${p.siteName}\n")
                    if (p.nightsStaying.isNotBlank()) sb.append("Nights Staying: ${p.nightsStaying}\n")
                }
                Archetype.HIKER -> {
                    if (p.trailhead.isNotBlank()) sb.append("Trailhead: ${p.trailhead}\n")
                    if (p.plannedRoute.isNotBlank()) sb.append("Planned Route: ${p.plannedRoute}\n")
                    if (p.expectedReturn.isNotBlank()) sb.append("Expected Return: ${p.expectedReturn}\n")
                }
                else -> {
                    val v = listOf(p.vehicleColor, p.vehicleMake, p.vehicleModel)
                        .filter { it.isNotBlank() }.joinToString(" ")
                    if (v.isNotBlank()) sb.append("Vehicle: $v\n")
                    if (p.mods.isNotBlank()) sb.append("Mods: ${p.mods}\n")
                    val gear = mutableListOf<String>()
                    if (p.hasWinch) gear.add("Winch")
                    if (p.hasStraps) gear.add("Recovery straps")
                    if (p.hasJack) gear.add("Jack")
                    if (gear.isNotEmpty()) sb.append("Recovery: ${gear.joinToString(", ")}\n")
                    if (p.canAssist) sb.append("Can give a tug\n")
                }
            }
            if (p.powerSource.isNotBlank()) sb.append("Power Source: ${p.powerSource}\n")
            if (p.antennaHeight.isNotBlank()) sb.append("Antenna Height: ${p.antennaHeight}\n")
            if (p.services.isNotBlank()) sb.append("Services Offered: ${p.services}\n")
            if (p.medical.isNotBlank()) sb.append("Medical: ${p.medical}\n")
            if (p.version.isNotBlank()) sb.append("Outpost: v${p.version}\n")
            return sb.toString().trimEnd()
        }

        /**
         * Card for node listings — NEVER carries medical notes (privacy rule:
         * medical only rides explicit profile views / SOS cards). Adds the
         * kind marker and, for persons, the rig link as a raw node id;
         * callers resolve the rig id to a name when they know the node.
         */
        fun publicCard(p: Profile): String {
            val sb = StringBuilder()
            when (p.kind) {
                ProfileKind.RIG -> {
                    val vt = vehicleTypeLabel(p.vehicleType)
                    if (vt != null) sb.append("Type: Vehicle · $vt\n")
                    else sb.append("Type: Vehicle\n")
                }
                ProfileKind.OUTPOST -> sb.append(
                    if (p.isBasecamp()) "Type: Basecamp — temporary camp\n"
                    else "Type: Outpost — fixed station\n")
                ProfileKind.REPEATER -> sb.append("Type: Repeater — coverage relay\n")
                ProfileKind.STATION -> sb.append("Type: Station — fixed sensing and infrastructure\n")
                ProfileKind.TRACKER -> {
                    val tt = trackerTypeLabel(p.trackerType)
                    if (tt != null) sb.append("Type: Tracker · $tt\n")
                    else sb.append("Type: Tracker — position beacon\n")
                }
                ProfileKind.PERSON -> {}
            }
            // The Stay line carries permanence for Repeater/Station;
            // for the Outpost kind the Basecamp/Outpost word already
            // carries it (console 0.9.91 dropped the suffix there too).
            if (p.isStation && p.kind != ProfileKind.OUTPOST) sb.append(
                if (p.permanenceShown() == "T") "Stay: Temporary\n" else "Stay: Permanent\n")
            val body = card(p.copy(medical = "", version = ""))
            if (body.isNotBlank()) sb.append(body).append("\n")
            if (p.kind == ProfileKind.PERSON && p.rig.isNotBlank())
                sb.append("Rig: !${p.rig}\n")
            return sb.toString().trimEnd()
        }
    }
}

/** A profile received from another node. Wire body kept so it can be re-decoded. */
data class ReceivedProfile(val fromHex: String, val fromName: String, val wire: String, val time: Long)

object Profiles {
    private const val PREFS = "overland_profile"
    private const val KEY_ME = "me"
    private const val KEY_RX = "received"

    private fun prefs(ctx: Context) =
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    /** True once a profile has actually been saved on this phone
     *  (the "me" record exists) — as opposed to the in-memory default
     *  a fresh install carries. Detection uses it: the saved profile
     *  is hosted on the connected radio (0.9.28). */
    fun hasSaved(ctx: Context): Boolean =
        try { prefs(ctx).contains(KEY_ME) } catch (_: Exception) { false }

    // ---- Per-radio copies (0.9.40) ----
    // The profile working copy is keyed PER RADIO by node number
    // ("me_<hex8>"): the phone holds one copy per radio it has been
    // connected to, and the copy bound to the CONNECTED radio is the
    // only one the editor shows or a push sends. Before this, one
    // global copy served every radio, so the editor showed (and a
    // push would have stamped) whichever radio's profile was edited
    // last — "a stale handle" while connected to T-Deck 1. The legacy
    // global record is no longer written; it survives only as the
    // pre-0.9.40 read path above.
    private fun hostKey(hex8: String) = "me_" + hex8.lowercase()

    fun hasSavedFor(ctx: Context, hex8: String): Boolean =
        try { prefs(ctx).contains(hostKey(hex8)) } catch (_: Exception) { false }

    fun loadFor(ctx: Context, hex8: String): Profile = loadFrom(ctx, hostKey(hex8))

    fun saveFor(ctx: Context, hex8: String, p: Profile) = saveTo(ctx, hostKey(hex8), p)

    // The last radio the profile editor bound to. Background
    // senders that carry profile fields but run outside the
    // activity (check-in / overdue payload builders) read THAT
    // radio's copy — never the frozen pre-0.9.40 global record,
    // which nothing writes anymore. Before any 0.9.40 bind, the
    // legacy record still answers, exactly as it did pre-upgrade.
    fun noteBoundHost(ctx: Context, hex8: String) {
        try { prefs(ctx).edit().putString("last_host", hex8.lowercase()).apply() }
        catch (_: Exception) {}
    }

    fun loadForSending(ctx: Context): Profile {
        val hex = try { prefs(ctx).getString("last_host", null) }
            catch (_: Exception) { null }
        return if (hex != null && hasSavedFor(ctx, hex)) loadFor(ctx, hex)
            else load(ctx)
    }

    /** Every per-radio copy as hex8 → raw JSON, for backup export. */
    fun savedHostsRaw(ctx: Context): Map<String, String> {
        val out = sortedMapOf<String, String>()
        try {
            for ((k, v) in prefs(ctx).all) {
                if (k.startsWith("me_") && v is String)
                    out[k.removePrefix("me_")] = v
            }
        } catch (_: Exception) {}
        return out
    }

    fun load(ctx: Context): Profile = loadFrom(ctx, KEY_ME)

    private fun loadFrom(ctx: Context, key: String): Profile {
        return try {
            val j = JSONObject(prefs(ctx).getString(key, "{}") ?: "{}")
            Profile(
                archetype = when (j.optString("arch", "OFFROADER")) {
                    // Pre-0.9.13 stored value: Angler merged into
                    // Hunting/Fishing (the HUNTER entry).
                    "ANGLER" -> Archetype.HUNTER
                    else -> runCatching { Archetype.valueOf(j.optString("arch", "OFFROADER")) }
                        .getOrDefault(Archetype.OFFROADER)
                },
                kind = when (j.optString("kind", "PERSON")) {
                    // Pre-taxonomy "BASE" and pre-0.9.13 "BASECAMP" both
                    // read as the merged Outpost kind.
                    "BASE", "BASECAMP" -> ProfileKind.OUTPOST
                    else -> runCatching { ProfileKind.valueOf(j.optString("kind", "PERSON")) }
                        .getOrDefault(ProfileKind.PERSON)
                },
                rig = j.optString("rig", ""),
                operators = mutableListOf<String>().apply {
                    val a = j.optJSONArray("op")
                    if (a != null) for (i in 0 until a.length())
                        a.optString(i).takeIf { it.isNotBlank() }?.let { add(it.lowercase()) }
                },
                status = j.optString("st", ""),
                current = j.optString("cu", ""),
                vehicleType = j.optString("vt", ""),
                permanence = j.optString("tp", ""),
                trackerType = j.optString("tt", ""),
                handle = j.optString("handle", ""),
                partySize = j.optString("party", ""),
                vehicleMake = j.optString("vm", ""),
                vehicleModel = j.optString("vmo", ""),
                vehicleColor = j.optString("vc", ""),
                mods = j.optString("mo", ""),
                hasWinch = j.optBoolean("w", false),
                hasStraps = j.optBoolean("s", false),
                hasJack = j.optBoolean("j", false),
                canAssist = j.optBoolean("ca", false),
                rigType = j.optString("rt", ""),
                siteName = j.optString("sn", ""),
                nightsStaying = j.optString("ns", ""),
                trailhead = j.optString("th", ""),
                plannedRoute = j.optString("pr", ""),
                expectedReturn = j.optString("er", ""),
                powerSource = j.optString("pw", ""),
                antennaHeight = j.optString("ah", ""),
                services = j.optString("sv", ""),
                medical = j.optString("med", ""),
                shareMode = runCatching { ShareMode.valueOf(j.optString("share", "ASK")) }
                    .getOrDefault(ShareMode.ASK),
                medicalShare = runCatching { MedicalShare.valueOf(j.optString("medShare", "ASK")) }
                    .getOrDefault(MedicalShare.ASK),
                audFriends = mutableSetOf<String>().apply {
                    val a = j.optJSONArray("audf")
                    if (a != null) for (i in 0 until a.length())
                        a.optString(i).takeIf { it.isNotBlank() }?.let { add(it.lowercase()) }
                },
                audRooms = mutableSetOf<Int>().apply {
                    val a = j.optJSONArray("audr")
                    if (a != null) for (i in 0 until a.length()) add(a.optInt(i))
                }
            )
        } catch (_: Exception) { Profile() }
    }

    fun save(ctx: Context, p: Profile) = saveTo(ctx, KEY_ME, p)

    private fun saveTo(ctx: Context, key: String, p: Profile) {
        val j = JSONObject()
        j.put("arch", p.archetype.name)
        j.put("kind", p.kind.name); j.put("rig", p.rig); j.put("vt", p.vehicleType)
        j.put("tp", p.permanence); j.put("tt", p.trackerType)
        j.put("handle", p.handle); j.put("party", p.partySize); j.put("st", p.status)
        j.put("cu", p.current)
        j.put("vm", p.vehicleMake); j.put("vmo", p.vehicleModel); j.put("vc", p.vehicleColor)
        j.put("mo", p.mods)
        j.put("w", p.hasWinch); j.put("s", p.hasStraps); j.put("j", p.hasJack); j.put("ca", p.canAssist)
        j.put("rt", p.rigType); j.put("sn", p.siteName); j.put("ns", p.nightsStaying)
        j.put("th", p.trailhead); j.put("pr", p.plannedRoute); j.put("er", p.expectedReturn)
        j.put("pw", p.powerSource); j.put("ah", p.antennaHeight); j.put("sv", p.services)
        j.put("med", p.medical)
        j.put("share", p.shareMode.name); j.put("medShare", p.medicalShare.name)
        j.put("audf", org.json.JSONArray(p.audFriends.toList()))
        j.put("audr", org.json.JSONArray(p.audRooms.toList()))
        j.put("op", org.json.JSONArray(p.operators.toList()))
        prefs(ctx).edit().putString(key, j.toString()).apply()
    }

    fun received(ctx: Context): MutableMap<String, ReceivedProfile> {
        val out = mutableMapOf<String, ReceivedProfile>()
        try {
            val j = JSONObject(prefs(ctx).getString(KEY_RX, "{}") ?: "{}")
            val keys = j.keys()
            while (keys.hasNext()) {
                val k = keys.next()
                val r = j.getJSONObject(k)
                out[k] = ReceivedProfile(k, r.optString("name", k),
                    r.optString("wire", ""), r.optLong("time", 0))
            }
        } catch (_: Exception) {}
        return out
    }

    fun storeReceived(ctx: Context, rp: ReceivedProfile) {
        try {
            val j = JSONObject(prefs(ctx).getString(KEY_RX, "{}") ?: "{}")
            val r = JSONObject()
            r.put("name", rp.fromName); r.put("wire", rp.wire); r.put("time", rp.time)
            j.put(rp.fromHex, r)
            prefs(ctx).edit().putString(KEY_RX, j.toString()).apply()
        } catch (_: Exception) {}
    }
}
