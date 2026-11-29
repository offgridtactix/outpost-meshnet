package com.offgridtactix.outpost.watch

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Minimal protobuf codec for the Meshtastic phone API — a TRIMMED copy of
 * the phone app's Proto.kt (same wire facts, verified against
 * meshtastic/protobufs): only what the watch needs to complete the
 * wantConfig handshake, learn the node DB + channel table, receive text,
 * and send PRIVATE_APP payloads. No admin/telemetry/traceroute surface.
 *
 * ToRadio   : packet=1 (len-delim), want_config_id=3 (varint)
 * MeshPacket: from=1 (fixed32), to=2 (fixed32), channel=3 (varint),
 *             decoded=4 (len-delim), id=6 (fixed32), hop_limit=9 (varint)
 * Data      : portnum=1 (varint), payload=2 (bytes)
 * FromRadio : id=1, packet=2, my_info=3, node_info=4, channel=10,
 *             config_complete_id=7 (all len-delim except 7 varint)
 */
object Proto {
    const val PORT_TEXT = 1
    const val PORT_PRIVATE_APP = 256
    const val BROADCAST: Long = 0xFFFFFFFFL

    // ---------- encoding ----------

    private fun key(field: Int, wire: Int): ByteArray = varint(((field shl 3) or wire).toLong())

    fun varint(v: Long): ByteArray {
        val out = ByteArrayOutputStream()
        var x = v
        while (true) {
            if ((x and 0x7FL.inv()) == 0L) { out.write(x.toInt()); return out.toByteArray() }
            out.write(((x and 0x7F) or 0x80).toInt()); x = x ushr 7
        }
    }

    fun fixed32(v: Long): ByteArray =
        ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(v.toInt()).array()

    fun lenDelim(field: Int, bytes: ByteArray): ByteArray =
        key(field, 2) + varint(bytes.size.toLong()) + bytes

    fun varintField(field: Int, v: Long): ByteArray = key(field, 0) + varint(v)
    fun fixed32Field(field: Int, v: Long): ByteArray = key(field, 5) + fixed32(v)

    fun dataPacket(portnum: Int, payload: ByteArray): ByteArray =
        varintField(1, portnum.toLong()) + lenDelim(2, payload)

    /** MeshPacket with hop_limit ALWAYS written (3) — a packet sent
     *  without it defaults to hop 0 on the air and no relay will ever
     *  rebroadcast it (same rule as the phone app). */
    fun meshPacket(to: Long, channel: Int, dataBytes: ByteArray, id: Long = 0): ByteArray {
        var mp = fixed32Field(2, to) + varintField(3, channel.toLong()) + lenDelim(4, dataBytes)
        if (id != 0L) mp += fixed32Field(6, id)
        mp += varintField(9, 3L) // hop_limit = 3
        return mp
    }

    fun toRadio(packetBytes: ByteArray): ByteArray = lenDelim(1, packetBytes)
    fun toRadioWantConfig(id: Long): ByteArray = varintField(3, id)

    // ---------- decoding ----------

    class Reader(val buf: ByteArray) {
        var pos = 0
        val fields = mutableMapOf<Int, MutableList<Pair<Int, ByteArray>>>()

        fun parse() {
            while (pos < buf.size) {
                val k = readVarint().toInt()
                val field = k shr 3; val wire = k and 7
                val raw: ByteArray = when (wire) {
                    0 -> varint(readVarint())
                    1 -> readBytes(8)
                    2 -> { val n = readVarint().toInt(); readBytes(n) }
                    5 -> readBytes(4)
                    else -> break
                }
                fields.getOrPut(field) { mutableListOf() }.add(wire to raw)
            }
        }

        private fun readVarint(): Long {
            var shift = 0; var result = 0L
            while (true) {
                val b = buf[pos++].toInt() and 0xFF
                result = result or ((b and 0x7F).toLong() shl shift)
                if (b and 0x80 == 0) return result
                shift += 7
            }
        }

        private fun readBytes(n: Int): ByteArray {
            val b = buf.copyOfRange(pos, pos + n); pos += n; return b
        }

        fun first(field: Int): ByteArray? = fields[field]?.firstOrNull()?.second
        fun varintOf(field: Int): Long? = first(field)?.let { decodeVarint(it) }
        fun fixed32Of(field: Int): Long? = first(field)?.let {
            ByteBuffer.wrap(it).order(ByteOrder.LITTLE_ENDIAN).int.toLong() and 0xFFFFFFFFL
        }
        fun floatOf(field: Int): Float? = first(field)?.let {
            ByteBuffer.wrap(it).order(ByteOrder.LITTLE_ENDIAN).float
        }
        fun stringOf(field: Int): String? = first(field)?.let { String(it, Charsets.UTF_8) }

        companion object {
            fun decodeVarint(b: ByteArray): Long {
                var shift = 0; var result = 0L; var i = 0
                while (i < b.size) {
                    val by = b[i++].toInt() and 0xFF
                    result = result or ((by and 0x7F).toLong() shl shift)
                    if (by and 0x80 == 0) break
                    shift += 7
                }
                return result
            }
        }
    }

    fun parse(b: ByteArray): Reader = Reader(b).also { it.parse() }

    // ---------- decoded models (subset of the phone app's) ----------

    data class RxPacket(val from: Long, val portnum: Int, val payload: ByteArray,
                        val id: Long = 0, val channel: Int = 0, val to: Long = BROADCAST)
    data class RxNodeInfo(val num: Long, val name: String, val shortName: String,
                          val battery: Int? = null)
    /** role: 0=DISABLED, 1=PRIMARY, 2=SECONDARY (from the radio's config). */
    data class RxChannel(val index: Int, val name: String, val role: Int)
    data class FromRadioResult(val pkt: RxPacket?, val node: RxNodeInfo?, val myNum: Long?,
                               val channels: List<RxChannel> = emptyList(),
                               val configComplete: Boolean = false)

    fun decodeFromRadio(raw: ByteArray): FromRadioResult {
        if (raw.isEmpty()) return FromRadioResult(null, null, null)
        val fr = parse(raw)
        var pkt: RxPacket? = null
        var node: RxNodeInfo? = null
        var myNum: Long? = null
        fr.first(2)?.let { pb ->
            val mp = parse(pb)
            mp.first(4)?.let { db ->
                val d = parse(db)
                val port = d.varintOf(1)?.toInt() ?: -1
                val payload = d.first(2) ?: ByteArray(0)
                pkt = RxPacket(mp.fixed32Of(1) ?: 0L, port, payload,
                    id = mp.fixed32Of(6) ?: 0L,
                    channel = mp.varintOf(3)?.toInt() ?: 0,
                    to = mp.fixed32Of(2) ?: BROADCAST)
            }
        }
        fr.first(4)?.let { nb ->
            val n = parse(nb)
            val num = n.varintOf(1) ?: 0L
            var name = ""; var short = ""
            n.first(2)?.let { ub -> val u = parse(ub)
                name = u.stringOf(2) ?: ""; short = u.stringOf(3) ?: "" }
            var batt: Int? = null
            n.first(6)?.let { db -> batt = parse(db).varintOf(1)?.toInt() } // device_metrics.battery_level
            node = RxNodeInfo(num, name, short, batt)
        }
        fr.first(3)?.let { mb -> myNum = parse(mb).varintOf(1) }
        val channels = mutableListOf<RxChannel>()
        fr.fields[10]?.forEach { (_, cb) ->
            val c = parse(cb)
            val idx = c.varintOf(1)?.toInt() ?: return@forEach
            var cname = ""
            c.first(2)?.let { sb -> cname = parse(sb).stringOf(3) ?: "" }
            channels.add(RxChannel(idx, cname, c.varintOf(3)?.toInt() ?: 0))
        }
        return FromRadioResult(pkt, node, myNum, channels, fr.first(7) != null)
    }
}
