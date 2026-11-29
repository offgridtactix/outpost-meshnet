/**
 * Geo-fence evaluator harness (GEOFENCING-SPEC §9) — drives
 * Geofence.kt's pure core AND its full engine (intake → evaluator →
 * surfacing/reporting) with synthetic position tracks on a bare JVM,
 * mirroring the console 0.9.97 harness. Tracks T1–T7.
 *
 * T1 note: the spec's T1 row says the 350 m fix "does not fire"
 * because it sits inside the leave band — but §4.3 sets B =
 * max(h=20, U=25) = 25 for R=200, so the LEAVE threshold is 225 m
 * and 350 m fires (§4.3 is normative; T2 corroborates B=25; the
 * console build made the same call). This harness asserts the §4.3
 * outcome on the literal track: ENTER at 100 m, LEAVE at 350 m.
 */
import com.offgridtactix.outpost.Geofence
import com.offgridtactix.outpost.Overland
import kotlin.math.cos
import kotlin.system.exitProcess

var failures = 0
var checks = 0
fun check(cond: Boolean, label: String) {
    checks++
    if (cond) println("ok: $label")
    else { failures++; println("FAIL: $label") }
}

class FakeHost : Geofence.Host {
    var selfNum = 0L
    val positions = mutableMapOf<Long, Geofence.Pos>()
    var friends = setOf<Long>()
    var favs = setOf<Long>()
    var roomsOn = setOf<Int>()
    var ra = false
    val sent = mutableListOf<Pair<Int, String>>()
    val localSurfaced = mutableListOf<String>()
    val receivedSurfaced = mutableListOf<String>()
    val logs = mutableListOf<String>()
    override fun gfNodePos(num: Long) = positions[num]
    override fun gfIsSelf(num: Long) = num != 0L && num == selfNum
    override fun gfNodeName(num: Long) = "N$num"
    override fun gfFriendNums() = friends
    override fun gfFavNums() = favs
    override fun gfRoomOnRadio(idx: Int) = idx in roomsOn
    override fun gfRaActive() = ra
    override fun gfSend(bytes: ByteArray, channel: Int): Boolean {
        sent.add(channel to String(bytes, Charsets.UTF_8)); return true
    }
    override fun gfLogLine(text: String) { logs.add(text) }
    override fun gfSurfaceLocal(fence: Geofence.Fence, num: Long,
                                dir: String, distM: Double,
                                targets: List<Int>, now: Long) {
        localSurfaced.add("$num:$dir:${fence.name}:t=${targets.joinToString(",")}")
    }
    override fun gfSurfaceReceived(fence: Geofence.Fence?, num: Long,
                                   dir: String, name: String,
                                   channel: Int, reporter: Long, now: Long) {
        receivedSurfaced.add("$num:$dir:$name:ch$channel")
    }
    override fun gfChanged() {}
}

val LAT = 40.0
val LON = -75.0
var now = 1_700_000_000_000L

/** A position due east of the anchor at ~[distM] meters. */
fun posAt(distM: Double, bits: Int? = 32): Geofence.Pos {
    val dLon = distM / (111319.49 * cos(Math.toRadians(LAT)))
    return Geofence.Pos(LAT, LON + dLon, bits)
}

fun fence(id: String, name: String, r: Int, watch: List<Long>,
          route: String = "PRIVATE", rooms: List<Int> = listOf()) =
    Geofence.Fence(id, name, "point", LAT, LON, null, r,
        watch.toMutableList(), route, rooms.toMutableList(),
        true, true, 0, 0)

lateinit var host: FakeHost

fun setup(selfNum: Long = 999L) {
    Geofence.resetForTest()
    host = FakeHost()
    host.selfNum = selfNum
    Geofence.host = host
    Geofence.nowMs = { now }
    Geofence.backoffMs = { 150L }
    Geofence.testIo = Geofence.TestIo({ null }, {})
}

fun feed(num: Long, distM: Double, bits: Int? = 32) {
    host.positions[num] = posAt(distM, bits)
    Geofence.onPosition(num)
}

fun feed(num: Long, distM: Int, bits: Int? = 32) =
    feed(num, distM.toDouble(), bits)

fun pair(f: Geofence.Fence, num: Long) = Geofence.pairState(f, num)

fun main() {
    // ---------- codec + pure helpers ----------
    check(Geofence.uncertainty(32) == 25, "U(32)=25")
    check(Geofence.uncertainty(20) == 100, "U(20)=100")
    check(Geofence.uncertainty(14) == 1609, "U(14)=1609")
    check(Geofence.uncertainty(13) == 4828, "U(13)=4828")
    check(Geofence.uncertainty(12) == 8047, "U(12)=8047")
    check(Geofence.uncertainty(11) == 16094, "U(11)=16094")
    check(Geofence.uncertainty(10) == 32188, "U(10)=32188")
    check(Geofence.uncertainty(null) == 25, "U(absent)=25")
    check(Geofence.band(200, 25) == 25.0, "B(200,25)=25")
    check(Geofence.band(200, 100) == 100.0, "B(200,100)=100")
    check(Geofence.band(50, 25) == 25.0, "B(50,25)=25 (h floor 10 < U)")
    check(Geofence.band(5000, 25) == 100.0, "B(5000,25)=100 (h cap)")
    check(Geofence.sanitizeName("Camp: Fence|X;") == "Camp Fence X",
        "sanitize strips : | ;")
    check(Geofence.sanitizeName("x".repeat(50)).length == 40,
        "sanitize caps at 40")
    val wire = String(Overland.buildFence("deadbeef", "E", "Camp Fence"),
        Charsets.UTF_8)
    check(wire == "OVL1:FENCE:deadbeef:E:Camp Fence", "wire encode")
    val parsed = Overland.parse(wire.toByteArray())
    check(parsed is Overland.Ovl.Fence && parsed.node == 0xdeadbeefL &&
        parsed.dir == "E" && parsed.name == "Camp Fence", "wire round trip")
    check(Overland.parse("OVL1:FENCE:DEADBEEF:E:Camp".toByteArray())
        is Overland.Ovl.Unknown, "strict: uppercase hex rejected")
    check(Overland.parse("OVL1:FENCE:deadbeef:X:Camp".toByteArray())
        is Overland.Ovl.Unknown, "strict: bad dir rejected")
    check(Overland.parse("OVL1:FENCE:deadbeef:E:A:B".toByteArray())
        is Overland.Ovl.Unknown, "strict: colon in name rejected")
    check(Overland.parse("OVL1:FENCE:deadbeef:E:".toByteArray())
        is Overland.Ovl.Unknown, "strict: empty name rejected")
    check(Overland.parse(("OVL1:FENCE:deadbeef:E:" + "x".repeat(41)).toByteArray())
        is Overland.Ovl.Unknown, "strict: 41-char name rejected")

    // ---------- T1: clean crossing (literal track, §4.3 outcome) ----
    setup()
    val f1 = fence("f0000001", "Camp Fence", 200, listOf(42))
    Geofence.installForTest(f1)
    feed(42, 500)
    check(pair(f1, 42)?.s == "OUT" && host.localSurfaced.isEmpty(),
        "T1: baseline at 500 m is silent OUT")
    feed(42, 300)
    check(host.localSurfaced.isEmpty(), "T1: 300 m no transition")
    feed(42, 100)
    check(host.localSurfaced == listOf("42:IN:Camp Fence:t="),
        "T1: ENTER fires at 100 m")
    now += 11 * 60 * 1000L // the walk out takes longer than the cooldown
    feed(42, 350)
    check(host.localSurfaced.size == 2 && host.localSurfaced[1].startsWith("42:OUT"),
        "T1: LEAVE fires at 350 m (§4.3 threshold 225 m)")
    feed(42, 600)
    check(host.localSurfaced.size == 2, "T1: no further alerts")

    // ---------- T2: boundary jitter ----------
    setup()
    val f2 = fence("f0000002", "Jitter", 200, listOf(43))
    Geofence.installForTest(f2)
    feed(43, 500)
    repeat(20) { i -> feed(43, if (i % 2 == 0) 190.0 else 210.0) }
    check(host.localSurfaced.isEmpty() && pair(f2, 43)?.s == "OUT",
        "T2: 20 in-band jitter fixes — zero alerts, state OUT")
    feed(43, 125)
    check(host.localSurfaced.size == 1 && host.localSurfaced[0].contains(":IN:"),
        "T2: fix at R-B-50 fires one ENTER")

    // ---------- T3: staleness ----------
    setup()
    val f3 = fence("f0000003", "Stale", 200, listOf(44))
    Geofence.installForTest(f3)
    feed(44, 500); feed(44, 100)
    check(host.localSurfaced.size == 1, "T3: ENTER before the gap")
    now += 31 * 60 * 1000L
    Geofence.sweep()
    check(pair(f3, 44)?.s == "UNK" && host.localSurfaced.size == 1,
        "T3: sweep past 30 min — UNK, no alert")
    check(Geofence.historySnapshot().any {
        it.note == "re-derived (stale) — not alerted" },
        "T3: stale history note recorded")
    feed(44, 600)
    check(host.localSurfaced.size == 1 && pair(f3, 44)?.s == "OUT",
        "T3: OUT fix after stale re-derives silently")
    feed(44, 100)
    check(host.localSurfaced.size == 2 && host.localSurfaced[1].contains(":IN:"),
        "T3: next IN fix fires exactly one ENTER")

    // ---------- T4: fuzz floor ----------
    setup()
    val f4 = fence("f0000004", "Fuzzy", 200, listOf(45))
    Geofence.installForTest(f4)
    feed(45, 500, 13); feed(45, 100, 13); feed(45, 500, 13); feed(45, 100, 13)
    check(host.localSurfaced.isEmpty(), "T4: bits=13 — FUZZ-BLOCKED, zero alerts")
    check(pair(f4, 45)?.blk == true && Geofence.chipLabel(f4, 45) == "FUZZY",
        "T4: pair shows FUZZY")
    check(Geofence.historySnapshot().any {
        it.note == "position too fuzzy — not alerted" },
        "T4: fuzz history note recorded")
    // Same node goes precise: unblocking re-baselines silently.
    val before = host.localSurfaced.size
    feed(45, 500, 32)
    check(host.localSurfaced.size == before && pair(f4, 45)?.blk == false,
        "T4: unblocking baselines silently")
    feed(45, 100, 32)
    check(host.localSurfaced.size == before + 1,
        "T4: precise track alerts after unblock")

    // ---------- T5: overlap + send cap ----------
    setup()
    val f5s = (1..4).map { i ->
        fence("f500000$i", "Cap$i", i * 100, listOf(46), "BROADCAST")
            .also { Geofence.installForTest(it) }
    }
    feed(46, 600)
    check(host.localSurfaced.isEmpty(), "T5: baseline silent")
    feed(46, 50)
    check(host.localSurfaced.size == 4, "T5: 4 local alerts")
    Thread.sleep(700) // watcher backoffs (150 ms) fire
    check(host.sent.size == 3, "T5: exactly 3 transmitted (cap)")
    check(host.sent.all { it.first == 0 }, "T5: all on channel 0")
    val capHist = Geofence.historySnapshot()
        .filter { it.alerted && it.fence.startsWith("Cap") }
    check(capHist.size == 4 &&
        capHist.count { it.note == "send cap — local only" } == 1 &&
        capHist.count { it.note == "watcher-report" } == 3,
        "T5: 4th history entry reads 'send cap — local only'")

    // ---------- T6: dedupe / watcher yield / self-report ----------
    setup()
    val f6 = fence("f0000006", "Yield", 200, listOf(47), "BROADCAST")
    Geofence.installForTest(f6)
    feed(47, 500); feed(47, 100)
    check(host.localSurfaced.size == 1, "T6: watcher crossing surfaces locally")
    // An identical alert arrives inside the backoff window.
    Geofence.onFenceReceived(777, 0, 47, "E", "Yield")
    check(host.receivedSurfaced == listOf("47:IN:Yield:ch0"),
        "T6: received alert surfaces")
    check(Geofence.historySnapshot().any {
        it.note == "heard from !00000309" && !it.alerted },
        "T6: yield recorded as 'heard from !…'")
    Thread.sleep(500)
    check(host.sent.isEmpty(), "T6: watcher suppressed its send")
    // Receiver dedupe: the same alert again inside 15 min renders nothing.
    Geofence.onFenceReceived(777, 0, 47, "E", "Yield")
    check(host.receivedSurfaced.size == 1, "T6: dedupe — no second render")
    now += 16 * 60 * 1000L
    Geofence.onFenceReceived(777, 0, 47, "E", "Yield")
    check(host.receivedSurfaced.size == 2, "T6: after 15 min it renders again")
    // Self-crossing sends immediately (no backoff).
    setup(selfNum = 48)
    val f6b = fence("f6000006", "Self", 200, listOf(48), "BROADCAST")
    Geofence.installForTest(f6b)
    feed(48, 500); feed(48, 100)
    check(host.sent.size == 1 &&
        host.sent[0].second == "OVL1:FENCE:00000030:E:Self",
        "T6: self-report is immediate and well-formed")
    check(Geofence.historySnapshot().any { it.note == "self-report" },
        "T6: history note 'self-report'")

    // ---------- T7: cooldown ----------
    setup()
    val f7 = fence("f0000007", "Cool", 200, listOf(49))
    Geofence.installForTest(f7)
    feed(49, 500); feed(49, 100)
    check(host.localSurfaced.size == 1, "T7: first ENTER alerts")
    feed(49, 500); feed(49, 100)
    check(host.localSurfaced.size == 1, "T7: exactly one alert inside 10 min")
    check(pair(f7, 49)?.s == "IN", "T7: final state IN")
    check(Geofence.historySnapshot()
        .count { it.note == "cooldown — not alerted" } == 2,
        "T7: suppressed transitions in history as cooldown")

    // ---------- T9 spot checks: PRIVATE silence + ROOMS routing ----
    setup()
    host.roomsOn = setOf(2)
    val f9 = fence("f9000009", "Rooms", 200, listOf(50), "ROOMS",
        listOf(2, 3))
    Geofence.installForTest(f9)
    feed(50, 500); feed(50, 100)
    check(host.localSurfaced.size == 1 &&
        host.localSurfaced[0].endsWith("t=2"),
        "T9: ROOMS strips only on the on-radio room")
    Thread.sleep(400)
    check(host.sent.size == 1 && host.sent[0].first == 2,
        "T9: ROOMS sends once, on the room's own channel")
    check(Geofence.historySnapshot().any {
        it.note == "room not on this radio — skipped" },
        "T9: off-radio room skip noted")
    // FRIENDS etiquette on receive: no relationship → no surface.
    setup()
    val f9b = fence("f9000010", "FriendsOnly", 200, listOf(51), "FRIENDS")
    Geofence.installForTest(f9b)
    Geofence.onFenceReceived(777, 0, 51, "E", "FriendsOnly")
    check(host.receivedSurfaced.isEmpty(),
        "T9: FRIENDS alert hidden without the relationship")
    host.friends = setOf(51)
    now += 16 * 60 * 1000L
    Geofence.onFenceReceived(777, 0, 51, "E", "FriendsOnly")
    check(host.receivedSurfaced.size == 1,
        "T9: FRIENDS alert surfaces with the relationship")

    println("----")
    println("$checks checks, $failures failures")
    if (failures > 0) exitProcess(1)
    println("ALL PASS")
}
