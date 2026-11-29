package com.offgridtactix.outpost

import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Minimal protobuf codec for the Meshtastic phone API.
 * Field numbers verified against meshtastic/protobufs (mesh.proto).
 *
 * ToRadio   : packet=1 (len-delim), want_config_id=3 (varint)
 * MeshPacket: from=1 (fixed32), to=2 (fixed32), channel=3 (varint),
 *             decoded=4 (len-delim), id=6 (fixed32), hop_limit=9 (varint)
 * Data      : portnum=1 (varint), payload=2 (bytes), want_response=3 (bool)
 * FromRadio : id=1 (varint), packet=2 (len-delim), my_info=3 (len-delim),
 *             node_info=4 (len-delim), config_complete_id=7 (varint)
 * NodeInfo  : num=1 (varint), user=2 (len-delim), position=3 (len-delim),
 *             snr=4 (float32), last_heard=5 (fixed32, epoch seconds)
 * User      : id=1 (string), long_name=2 (string), short_name=3 (string)
 * Position  : latitude_i=1 (sfixed32), longitude_i=2 (sfixed32)
 * MyNodeInfo: my_node_num=1 (varint)
 *
 * AdminMessage/Channel/ChannelSettings/Config verified against the generated
 * nanopb headers in the firmware checkout
 * (src/mesh/generated/meshtastic/{admin,channel,config}.pb.h):
 * AdminMessage: set_channel=33, set_config=34
 * Channel: index=1, settings=2, role=3 (DISABLED=0, PRIMARY=1, SECONDARY=2)
 * ChannelSettings: psk=2 (bytes), name=3 (string <12 bytes)
 * Config: position=2 (oneof); PositionConfig: position_broadcast_secs=1
 */
/** Clamp a radio-reported battery level for DISPLAY (0.9.19): some
 *  hardware reports a voltage-derived level above 100 (the masthead
 *  showed "101%"). Every percentage the UI prints goes through this
 *  one helper; the stored / reported value itself stays raw and exact
 *  everywhere else (voltage is never touched). */
fun battPct(level: Int): Int = level.coerceIn(0, 100)

object Proto {
    const val PORT_TEXT = 1
    const val PORT_NODEINFO = 4
    const val PORT_POSITION_APP = 3
    const val PORT_ROUTING_APP = 5
    const val PORT_ADMIN_APP = 6
    const val PORT_TELEMETRY_APP = 67
    const val PORT_TRACEROUTE_APP = 70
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

    fun sfixed32(v: Int): ByteArray =
        ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(v).array()

    fun lenDelim(field: Int, bytes: ByteArray): ByteArray =
        key(field, 2) + varint(bytes.size.toLong()) + bytes

    fun varintField(field: Int, v: Long): ByteArray = key(field, 0) + varint(v)
    fun fixed32Field(field: Int, v: Long): ByteArray = key(field, 5) + fixed32(v)
    fun sfixed32Field(field: Int, v: Int): ByteArray = key(field, 5) + sfixed32(v)
    fun floatField(field: Int, v: Float): ByteArray =
        key(field, 5) + ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putFloat(v).array()

    fun dataPacket(portnum: Int, payload: ByteArray): ByteArray =
        varintField(1, portnum.toLong()) + lenDelim(2, payload)

    /** Data with want_response (field 3, bool) set — the stock "answer me"
     *  flag used by the node profile page's position / telemetry /
     *  traceroute requests (0.9.4). */
    fun dataPacketReq(portnum: Int, payload: ByteArray): ByteArray =
        dataPacket(portnum, payload) + varintField(3, 1L)

    /** Stock Meshtastic tapback: Data{reply_id=7 (fixed32), emoji=8 (fixed32,
     *  value 1)} with the emoji itself as the payload — a reaction to the
     *  message whose packet id is [replyTo]. Mirrors the console's dataReact. */
    fun dataPacketReact(portnum: Int, payload: ByteArray, replyTo: Long): ByteArray =
        dataPacket(portnum, payload) + fixed32Field(7, replyTo) + fixed32Field(8, 1L)

    /** MeshPacket: to=2 (fixed32), channel=3, decoded=4, id=6 (fixed32, only
     *  when non-zero — 0 keeps legacy sends byte-identical), hop_limit=9.
     *  hop_limit is ALWAYS written (3): a packet sent without it defaults to
     *  hop 0 on the air and no relay will ever rebroadcast it.
     *  wantAck (field 10, varint 1) asks the destination node for a routing
     *  ACK — set on direct messages so delivery gets a real receipt. */
    fun meshPacket(to: Long, channel: Int, dataBytes: ByteArray, id: Long = 0,
                   wantAck: Boolean = false): ByteArray {
        var mp = fixed32Field(2, to) + varintField(3, channel.toLong()) + lenDelim(4, dataBytes)
        if (id != 0L) mp += fixed32Field(6, id)
        mp += varintField(9, 3L) // hop_limit = 3
        if (wantAck) mp += varintField(10, 1L)
        return mp
    }

    fun toRadio(packetBytes: ByteArray): ByteArray = lenDelim(1, packetBytes)
    fun toRadioWantConfig(id: Long): ByteArray = varintField(3, id)

    // ---------- admin (verified against firmware
    // src/mesh/generated/meshtastic/{admin,channel,config}.pb.h) ----------
    // AdminMessage: set_channel = 33, set_config = 34 (oneof payload_variant, MESSAGE)
    // Channel: index = 1 (varint), settings = 2 (msg), role = 3 (enum: DISABLED=0, PRIMARY=1, SECONDARY=2)
    // ChannelSettings: psk = 2 (bytes; 32 = AES256; 1-byte 0x01 = "default" key shorthand),
    //                  name = 3 (string, <12 bytes)
    // Config: position = 2 (oneof payload_variant -> PositionConfig)
    // PositionConfig: position_broadcast_secs = 1 (uint32)

    private fun channelSettings(psk: ByteArray, name: String): ByteArray =
        lenDelim(2, psk) + lenDelim(3, name.take(11).toByteArray(Charsets.UTF_8))

    private fun channelMsg(index: Int, psk: ByteArray, name: String, role: Long): ByteArray =
        varintField(1, index.toLong()) + lenDelim(2, channelSettings(psk, name)) +
        varintField(3, role)

    /** AdminMessage{set_channel} -> Channel{index, settings, role=SECONDARY}. */
    fun adminSetChannel(index: Int, psk: ByteArray, name: String): ByteArray =
        lenDelim(33, channelMsg(index, psk, name, 2L))

    /** AdminMessage{set_channel} -> Channel{index, role=DISABLED}. Frees the slot. */
    fun adminDisableChannel(index: Int): ByteArray =
        lenDelim(33, varintField(1, index.toLong()) + varintField(3, 0L))

    /** AdminMessage{set_config} -> Config{position} -> PositionConfig{position_broadcast_secs}. */
    fun adminSetPositionBroadcast(secs: Long): ByteArray =
        lenDelim(34, lenDelim(2, varintField(1, secs)))

    /** AdminMessage{set_owner=32} -> User{long_name=2, short_name=3}. */
    fun adminSetOwner(longName: String, shortName: String): ByteArray =
        lenDelim(32, lenDelim(2, longName.take(39).toByteArray(Charsets.UTF_8)) +
                     lenDelim(3, shortName.take(4).toByteArray(Charsets.UTF_8)))

    /** set_owner carrying User.is_unmessagable (field 9, bool — verified
     *  against mesh.pb.h, meshtastic_User_is_unmessagable_tag) alongside
     *  the names (0.9.10). The flag is always written explicitly so a
     *  toggle-off lands as a real false, not an absent field. */
    fun adminSetOwnerFull(longName: String, shortName: String,
                          unmessagable: Boolean): ByteArray =
        lenDelim(32, lenDelim(2, longName.take(39).toByteArray(Charsets.UTF_8)) +
                     lenDelim(3, shortName.take(4).toByteArray(Charsets.UTF_8)) +
                     varintField(9, if (unmessagable) 1L else 0L))

    /** AdminMessage{set_config=34} -> Config{position=2} -> PositionConfig{secs=1, smart=2}. */
    fun adminSetPositionConfig(secs: Long, smart: Boolean): ByteArray =
        lenDelim(34, lenDelim(2, varintField(1, secs) + varintField(2, if (smart) 1L else 0L)))

    /** AdminMessage{set_fixed_position=41} -> Position (0.9.18,
     *  Part 7). Field numbers verified against the firmware tree:
     *  admin.pb.h set_fixed_position_tag=41 (a Position message);
     *  mesh.pb.h Position latitude_i=1 / longitude_i=2 (sfixed32,
     *  degrees × 1e7), altitude=3 (int32, meters). AdminModule's
     *  handler plants the coordinates as the node's position AND
     *  sets Config position.fixed_position=true itself, then
     *  broadcasts the new position — no config pairing is needed. */
    fun adminSetFixedPosition(lat: Double, lon: Double, alt: Int?): ByteArray {
        var pos = sfixed32Field(1, Math.round(lat * 1e7).toInt()) +
            sfixed32Field(2, Math.round(lon * 1e7).toInt())
        if (alt != null) pos += varintField(3, alt.toLong())
        return lenDelim(41, pos)
    }

    /** AdminMessage{remove_fixed_position=42} (bool, admin.pb.h).
     *  AdminModule clears the node's local position and sets
     *  position.fixed_position=false — the node returns to GPS/live
     *  positioning. */
    fun adminRemoveFixedPosition(): ByteArray = varintField(42, 1L)

    // ---------- 0.9.9: read-back plumbing (Radio Admin prefill) ----------
    // AdminMessage tags (admin.pb.h): get_channel_request=1,
    // get_channel_response=2, get_owner_request=3, get_owner_response=4,
    // get_config_request=5, get_config_response=6. Requests are sent to
    // our own node with want_response (RadioLink.sendAdmin already sets
    // it); responses come back as ADMIN_APP packets FROM self.

    /** AdminMessage{get_owner_request=3 (bool true)}. */
    fun adminGetOwner(): ByteArray = varintField(3, 1L)

    /** ConfigType enum: DEVICE=0, POSITION=1, POWER=2, NETWORK=3. */
    const val CFG_POSITION = 1L

    /** AdminMessage{get_config_request=5 (ConfigType)}. */
    fun adminGetConfig(type: Long): ByteArray = varintField(5, type)

    /** AdminMessage{get_module_config_request=7 (ModuleConfigType)}. */
    fun adminGetModuleConfig(type: Long): ByteArray = varintField(7, type)

    /** AdminMessage{get_channel_request=1} — the value is 1-BASED
     *  (the firmware indexes req-1), remote admin reads only. */
    fun adminGetChannel(idx1: Long): ByteArray = varintField(1, idx1)

    /** Remote admin (0.9.16): state-changing AdminMessages from a
     *  remote sender must carry the target's current 8-byte
     *  session_passkey (AdminMessage field 101, bytes) — the target
     *  hands it out on every admin response. Get requests (first
     *  field 1/3/5/7) need none. Mirrors the console's raWithPasskey. */
    fun adminWithPasskey(adminBytes: ByteArray, passkey: ByteArray?): ByteArray {
        if (passkey == null || passkey.size != 8) return adminBytes
        val first = try { parse(adminBytes).fields.keys.firstOrNull() }
            catch (e: Exception) { null }
        if (first != null && (first == 1 || first == 3 || first == 5 || first == 7))
            return adminBytes
        return adminBytes + lenDelim(101, passkey)
    }

    /** Owner out of an AdminMessage payload: get_owner_response(4) ->
     *  User{long_name=2, short_name=3}. Null when the field is absent. */
    fun decodeAdminOwner(adminPayload: ByteArray): Pair<String, String>? {
        val ub = parse(adminPayload).first(4) ?: return null
        val u = parse(ub)
        return (u.stringOf(2) ?: "") to (u.stringOf(3) ?: "")
    }

    /** PositionConfig out of an AdminMessage payload:
     *  get_config_response(6) -> Config{position=2 ->
     *  PositionConfig{broadcast_secs=1, smart_enabled=2}}.
     *  Returns (secs, smart) or null when absent. */
    fun decodeAdminPositionConfig(adminPayload: ByteArray): Pair<Long, Boolean>? {
        val cb = parse(adminPayload).first(6) ?: return null
        val pb = parse(cb).first(2) ?: return null
        val p = parse(pb)
        val secs = p.varintOf(1) ?: return null
        return secs to ((p.varintOf(2) ?: 0L) != 0L)
    }

    /** PositionConfig.fixed_position (field 3) out of the same
     *  get_config_response — true when the node holds planted
     *  coordinates. Null when the response carries no position
     *  section at all (proto3 omits a false field 3, so an absent
     *  field inside a present section reads false, definitively). */
    fun decodeAdminPositionFixed(adminPayload: ByteArray): Boolean? {
        val cb = parse(adminPayload).first(6) ?: return null
        val pb = parse(cb).first(2) ?: return null
        return (parse(pb).varintOf(3) ?: 0L) != 0L
    }

    /** AdminMessage{set_channel} with COMPLETE ChannelSettings bytes —
     *  the read-modify-write form the GPS precision writes use: the
     *  settings the radio itself reported, with one field changed. */
    fun adminSetChannelFull(index: Int, settings: ByteArray, role: Long): ByteArray =
        lenDelim(33, varintField(1, index.toLong()) + lenDelim(2, settings) +
            varintField(3, role))

    // ---------- ordered field-level read-modify-write ----------
    // The console's discipline: a write is built from the fields the
    // radio itself reported, changing only the named field and carrying
    // every sibling byte-for-byte. Reader loses cross-field order, so
    // these helpers keep an ordered field list.

    data class OrdField(val field: Int, val wire: Int, val raw: ByteArray)

    fun parseOrdered(bytes: ByteArray): MutableList<OrdField> {
        val out = mutableListOf<OrdField>()
        var pos = 0
        fun rdVarint(): Long {
            var shift = 0; var result = 0L
            while (pos < bytes.size) {
                val b = bytes[pos++].toInt() and 0xFF
                result = result or ((b and 0x7F).toLong() shl shift)
                if (b and 0x80 == 0) break
                shift += 7
            }
            return result
        }
        while (pos < bytes.size) {
            val k = rdVarint().toInt()
            val field = k shr 3; val wire = k and 7
            val raw: ByteArray = when (wire) {
                0 -> varint(rdVarint())
                1 -> { val b = bytes.copyOfRange(pos, pos + 8); pos += 8; b }
                2 -> { val n = rdVarint().toInt()
                       val b = bytes.copyOfRange(pos, pos + n); pos += n; b }
                5 -> { val b = bytes.copyOfRange(pos, pos + 4); pos += 4; b }
                else -> return out
            }
            out.add(OrdField(field, wire, raw))
        }
        return out
    }

    fun buildOrdered(fields: List<OrdField>): ByteArray {
        var out = ByteArray(0)
        for (f in fields) {
            out += key(f.field, f.wire)
            out += if (f.wire == 2) varint(f.raw.size.toLong()) + f.raw else f.raw
        }
        return out
    }

    /** Replace the first [field] entry (or append) with a length-delimited value. */
    fun setLenField(fields: MutableList<OrdField>, field: Int, value: ByteArray) {
        val i = fields.indexOfFirst { it.field == field }
        val nf = OrdField(field, 2, value)
        if (i >= 0) fields[i] = nf else fields.add(nf)
    }

    /** Replace the first [field] entry (or append) with a varint value. */
    fun setVarintField(fields: MutableList<OrdField>, field: Int, value: Long) {
        val i = fields.indexOfFirst { it.field == field }
        val nf = OrdField(field, 0, varint(value))
        if (i >= 0) fields[i] = nf else fields.add(nf)
    }

    fun firstField(fields: List<OrdField>, field: Int): ByteArray? =
        fields.firstOrNull { it.field == field }?.raw

    /** ChannelSettings with module_settings.position_precision set to
     *  [bits] — every other settings field, and every other
     *  module_settings field (is_muted…), rides along byte-for-byte.
     *  ChannelSettings.module_settings = field 7; ModuleSettings
     *  .position_precision = field 1 (channel.pb.h). */
    fun settingsWithPrecision(settings: ByteArray, bits: Int): ByteArray {
        val sf = parseOrdered(settings)
        val msBytes = firstField(sf, 7)
        val msf = if (msBytes != null) parseOrdered(msBytes) else mutableListOf()
        setVarintField(msf, 1, bits.toLong())
        setLenField(sf, 7, buildOrdered(msf))
        return buildOrdered(sf)
    }

    /** position_precision out of ChannelSettings bytes: the
     *  module_settings(7) -> position_precision(1) varint. Absent module
     *  settings reads as 0 (the firmware fails closed). */
    fun precisionOf(settings: ByteArray): Int {
        val ms = firstField(parseOrdered(settings), 7) ?: return 0
        val v = parse(ms).varintOf(1) ?: return 0
        return v.toInt()
    }

    /** Outpost device types → stock device roles (Config.DeviceConfig.role). */
    const val ROLE_CLIENT = 0L
    const val ROLE_ROUTER = 2L
    const val ROLE_TRACKER = 5L
    const val ROLE_CLIENT_BASE = 12L

    /** AdminMessage{set_config=34} -> Config{device=1} -> DeviceConfig{role=1}.
     *  Scout→CLIENT, Sentinel→ROUTER, Drifter→TRACKER. */
    fun adminSetDeviceRole(role: Long): ByteArray =
        lenDelim(34, lenDelim(1, varintField(1, role)))

    /** Config section name -> the tag it carries inside a Config message
     *  (admin set_config wraps Config{ <tag>: section }). Field numbers
     *  verified against the firmware tree's config.pb.h. */
    val CFG_TAG = mapOf(
        "device" to 1, "position" to 2, "power" to 3, "network" to 4,
        "display" to 5, "lora" to 6, "bluetooth" to 7, "security" to 8)

    /** ModuleConfig section name -> its tag inside a ModuleConfig message
     *  (module_config.pb.h). */
    val MOD_TAG = mapOf(
        "mqtt" to 1, "serial" to 2, "external_notification" to 3,
        "store_forward" to 4, "range_test" to 5, "telemetry" to 6,
        "canned_message" to 7, "audio" to 8, "remote_hardware" to 9,
        "neighbor_info" to 10, "ambient_lighting" to 11,
        "detection_sensor" to 12, "paxcounter" to 13, "statusmessage" to 14,
        "traffic_management" to 15, "tak" to 16)

    /** AdminMessage.set_config = 34: write a WHOLE Config section. The
     *  caller passes section bytes built by read-modify-write over the
     *  bytes the radio itself reported — never a partial section. */
    fun adminSetConfigSection(tag: Int, section: ByteArray): ByteArray =
        lenDelim(34, lenDelim(tag, section))

    /** AdminMessage.set_module_config = 35: same for a module section. */
    fun adminSetModuleConfigSection(tag: Int, section: ByteArray): ByteArray =
        lenDelim(35, lenDelim(tag, section))

    /** AdminMessage{begin_edit_settings=64} / {commit_edit_settings=65}
     *  (bool; field numbers verified against the firmware tree's
     *  admin.pb.h). An open edit transaction defers the firmware's
     *  implicit save-to-disk AND its reboot behavior — including the
     *  immediate disableBluetooth() a reboot-requiring set_config
     *  otherwise triggers — until the commit lands; the commit saves
     *  every segment and reboots once. Multi-section writes made of
     *  several set_config messages (the Rover composite) must ride a
     *  transaction, or the first write tears the link down before
     *  the second can be sent. */
    fun adminBeginEditSettings(): ByteArray = varintField(64, 1L)
    fun adminCommitEditSettings(): ByteArray = varintField(65, 1L)

    /** AdminMessage{reboot_seconds=97} (int32 on varint wire). */
    fun adminReboot(secs: Int): ByteArray = varintField(97, secs.toLong())

    /** AdminMessage{remove_by_nodenum=38} (uint32 node number, varint). */
    fun adminRemoveNode(num: Long): ByteArray = varintField(38, num)

    /** AdminMessage{set_ignored_node=47} / {remove_ignored_node=48}
     *  (uint32 nodenum, varint — verified against the firmware tree's
     *  admin.pb.h). Ignoring is radio-level: the radio drops that
     *  node's traffic, and the state reads back as NodeInfo.is_ignored
     *  (field 11) for every client of the radio. */
    fun adminSetIgnoredNode(num: Long): ByteArray = varintField(47, num)
    fun adminRemoveIgnoredNode(num: Long): ByteArray = varintField(48, num)

    /** AdminMessage{nodedb_reset=100} (varint 1) — stock verb: wipe ONLY
     *  the radio's node database. Owner/channels/config are kept; the
     *  radio reboots and relearns the mesh from scratch. */
    fun adminNodedbReset(): ByteArray = varintField(100, 1L)

    /** AdminMessage{factory_reset_device=94} (varint 1) — stock full
     *  factory reset: owner, channels, config AND node database wiped. */
    fun adminFactoryReset(): ByteArray = varintField(94, 1L)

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
        fun sfixed32Of(field: Int): Int? = first(field)?.let {
            ByteBuffer.wrap(it).order(ByteOrder.LITTLE_ENDIAN).int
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

    // ---------- decoded models ----------

    data class RxPacket(val from: Long, val portnum: Int, val payload: ByteArray,
                        val id: Long = 0, val channel: Int = 0,
                        /** MeshPacket.to (field 2, fixed32): BROADCAST or one node.
                         *  A text packet addressed to us (not broadcast) is a DM. */
                        val to: Long = BROADCAST,
                        /** Data.reply_id (field 7, fixed32) + Data.emoji (field 8,
                         *  fixed32): both set ⇒ this text packet is a reaction. */
                        val replyId: Long = 0, val emoji: Long = 0,
                        /** Data.request_id (field 6, varint): on a ROUTING_APP
                         *  packet, the packet id being ACKed/NAKed. */
                        val requestId: Long = 0,
                        /** Envelope metadata (0.9.9, chat meta + RF feed).
                         *  MeshPacket fields (mesh.pb.h): rx_time=7 (fixed32,
                         *  epoch seconds at the receiving radio), rx_snr=8
                         *  (float dB), hop_limit=9 (varint, remaining),
                         *  rx_rssi=12 (varint dBm), hop_start=15 (varint,
                         *  as sent). hopsAway = hop_start - hop_limit. */
                        val rxTime: Long = 0, val rxSnr: Float? = null,
                        val rxRssi: Int? = null, val hopStart: Int? = null,
                        val hopLimit: Int? = null) {
        /** Relay hops between the sender and us, when the envelope says. */
        val hopsAway: Int? get() {
            val s = hopStart; val l = hopLimit
            return if (s != null && l != null) (s - l).coerceAtLeast(0) else null
        }
    }
    data class RxNodeInfo(val num: Long, val name: String, val shortName: String,
                          val lat: Double?, val lon: Double?, val snr: Float?,
                          val alt: Int? = null, val battery: Int? = null,
                          /** NodeInfo.last_heard (field 5, fixed32): when the radio
                           *  last heard this node, epoch seconds. Null if absent. */
                          val lastHeardSec: Long? = null,
                          /** User.hw_model (field 5, varint enum): the hardware
                           *  the node runs on. Null if absent/unknown. */
                          val hwModel: Int? = null,
                          /** NodeInfo.hops_away (field 9, varint). Null if absent. */
                          val hopsAway: Int? = null,
                          /** DeviceMetrics.voltage (field 2, float) from the
                           *  NodeInfo's device_metrics — the node's battery
                           *  voltage as the radio itself reports it. */
                          val voltage: Double? = null,
                          /** User.is_unmessagable (field 9, 0.9.10). */
                          val unmessagable: Boolean = false,
                          /** Position.precision_bits (field 23, 0.9.10):
                           *  < 32 means the position was fuzzed. */
                          val precisionBits: Int? = null,
                          /** DeviceMetrics channel_utilization (3) /
                           *  air_util_tx (4) / uptime_seconds (5). */
                          val chUtil: Float? = null,
                          val airTx: Float? = null,
                          val uptimeSec: Long? = null,
                          /** NodeInfo.is_ignored (field 11): the radio
                           *  drops this node's traffic. Null = absent. */
                          val ignored: Boolean? = null,
                          /** User.role (field 7): the node's device
                           *  role. Proto3 semantics (0.9.22): a present
                           *  User with the field omitted decodes as 0
                           *  (CLIENT); null only when the NodeInfo
                           *  carries no User at all. */
                          val role: Int? = null,
                          /** User.public_key (field 8, 0.9.14): the node's
                           *  Curve25519 public key as raw bytes, when the
                           *  User message carries one. Null = absent. */
                          val publicKey: ByteArray? = null,
                          /** NodeInfo.is_key_manually_verified (field 12,
                           *  0.9.14): the operator verified this node's
                           *  key in person. Null = absent. */
                          val keyVerified: Boolean? = null,
                          /** NodeInfo.via_mqtt (field 8, 0.9.14): the
                           *  radio last heard this node through an MQTT
                           *  gateway rather than over LoRa. Null = absent. */
                          val viaMqtt: Boolean? = null,
                          /** NodeInfo.channel (field 7, 0.9.14): the
                           *  channel index the node was last heard on.
                           *  Null = absent. */
                          val channel: Int? = null,
                          /** Provenance (0.9.67): TRUE when this report
                           *  came from the radio's saved NodeDB (the
                           *  connect-time FromRadio.node_info dump),
                           *  FALSE when decoded from a live NODEINFO_APP
                           *  packet just received. The filer may stamp
                           *  "now" as the heard time only for a live
                           *  origination; a dump record without a
                           *  last_heard carries NO heard-time
                           *  information and must never be stamped. */
                          val fromDump: Boolean = false)
    /** One entry of the radio's own channel table (FromRadio.channel, field 10).
     *  role: 0=DISABLED, 1=PRIMARY, 2=SECONDARY. Rooms recognized from the
     *  radio are use-only. 0.9.4: [pskLen] carries the LENGTH of the channel
     *  key only — the key bytes themselves are still never decoded. A length
     *  of 0 or 1 means the well-known default key (Meshtastic stores it as
     *  the 1-byte shorthand 0x01), which is how the room union (bug F)
     *  tells a public channel from a private one. */
    data class RxChannel(val index: Int, val name: String, val role: Int,
                         val pskLen: Int = -1,
                         /** The channel's COMPLETE ChannelSettings bytes as
                          *  the radio reported them (0.9.9) — the basis for
                          *  read-modify-write admin updates (GPS precision).
                          *  Null when the settings field was absent. */
                         val settingsRaw: ByteArray? = null) {
        /** True when this channel provably uses the default/public key. */
        val isDefaultKey: Boolean get() = pskLen in 0..1
        /** The channel's PSK bytes, read out of [settingsRaw]
         *  (ChannelSettings.psk = field 2). The connected radio reports
         *  its own channels in full — room adoption (0.9.10) rebuilds
         *  key-carrying room records from this. Null when unread. */
        val psk: ByteArray? get() = settingsRaw?.let { parse(it).first(2) }
        /** module_settings.position_precision (bits, 0–32), read from
         *  [settingsRaw]; absent module_settings ⇒ 0 (fail-closed). */
        val precision: Int get() = settingsRaw?.let { precisionOf(it) } ?: 0
    }
    data class FromRadioResult(val pkt: RxPacket?, val node: RxNodeInfo?, val myNum: Long?,
                               val channels: List<RxChannel> = emptyList(),
                               val configComplete: Boolean = false,
                               /** DeviceMetadata.firmware_version from
                                *  FromRadio.metadata (field 13) — the
                                *  CONNECTED radio's own firmware (0.9.10). */
                               val metadataFw: String? = null,
                               /** 0.9.12: raw bytes of the Config section
                                *  this dump carried (name -> bytes) — the
                                *  Settings read-modify-write source. */
                               val configSection: Pair<String, ByteArray>? = null,
                               /** 0.9.12: same for the ModuleConfig section. */
                               val moduleSection: Pair<String, ByteArray>? = null)

    /** Routing.error_reason (field 3, enum varint) out of a ROUTING_APP
     *  payload. Null when the field is absent — a plain ACK carries no
     *  error_reason (or 0 = NONE); a NAK carries the failure reason. */
    fun decodeRoutingError(payload: ByteArray): Int? =
        parse(payload).varintOf(3)?.toInt()

    /** DeviceMetrics.battery_level (field 1) out of a Telemetry packet payload
     *  (Telemetry.device_metrics = field 2). Null if absent. */
    fun decodeTelemetryBattery(payload: ByteArray): Int? {
        val t = parse(payload)
        val dm = t.first(2) ?: return null
        return parse(dm).varintOf(1)?.toInt()
    }

    /** Environment telemetry REQUEST (0.9.88): a Telemetry message whose
     *  variant is environment_metrics (field 3, empty body). The firmware's
     *  environment module answers ONLY a request carrying this variant; a
     *  blank request is answered with device metrics alone, so a node asked
     *  for telemetry must be asked for environment explicitly. */
    fun envTelemetryRequest(): ByteArray = byteArrayOf(0x1A, 0x00)

    /** Full telemetry reply (0.9.4): device battery + voltage, plus
     *  environment temperature / humidity when the node reports them.
     *  Telemetry{ device_metrics=2{ battery_level=1, voltage=2 (float) },
     *  environment_metrics=3{ temperature=1 (float), relative_humidity=2 } }. */
    data class TeleInfo(val battery: Int?, val voltage: Double?,
                        val tempC: Double?, val humidity: Double?)

    fun decodeTelemetryFull(payload: ByteArray): TeleInfo {
        val t = parse(payload)
        var batt: Int? = null; var volt: Double? = null
        t.first(2)?.let { dmB ->
            val dm = parse(dmB)
            batt = dm.varintOf(1)?.toInt()
            volt = dm.floatOf(2)?.toDouble()
        }
        var temp: Double? = null; var hum: Double? = null
        t.first(3)?.let { emB ->
            val em = parse(emB)
            temp = em.floatOf(1)?.toDouble()
            hum = em.floatOf(2)?.toDouble()
        }
        return TeleInfo(batt, volt, temp, hum)
    }

    /** Position{ latitude_i=1, longitude_i=2 (sfixed32), altitude=3 } →
     *  (lat, lon, altitude m?) — null when the payload carries no fix. */
    fun decodePosition(payload: ByteArray): Triple<Double, Double, Int?>? {
        val p = parse(payload)
        val lat = p.sfixed32Of(1)?.takeIf { it != 0 }?.let { it / 1e7 } ?: return null
        val lon = p.sfixed32Of(2)?.takeIf { it != 0 }?.let { it / 1e7 } ?: return null
        return Triple(lat, lon, p.varintOf(3)?.toInt())
    }

    /** Position.precision_bits (field 23) out of a POSITION_APP
     *  payload, when the sender carried it (0.9.51) — the geo-fence
     *  evaluator's uncertainty input (GEOFENCING-SPEC §3/§4.2). Same
     *  field the NodeInfo decode reads for RxNodeInfo.precisionBits. */
    fun decodePositionBits(payload: ByteArray): Int? =
        parse(payload).varintOf(23)?.toInt()

    /** RouteDiscovery{ route=1 (repeated fixed32), route_back=3 } → node
     *  numbers on the forward path and (when present) the back path.
     *  Handles unpacked fixed32 entries and a packed length-delimited run,
     *  so either encoder's reply decodes. */
    fun decodeRoute(payload: ByteArray): Pair<List<Long>, List<Long>> {
        fun collect(r: Reader, field: Int): List<Long> {
            val out = mutableListOf<Long>()
            for ((wire, raw) in r.fields[field].orEmpty()) {
                when (wire) {
                    5 -> if (raw.size == 4) out.add(
                        ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN)
                            .int.toLong() and 0xFFFFFFFFL)
                    2 -> { // packed: split the raw bytes into 4-byte LE words
                        var i = 0
                        while (i + 4 <= raw.size) {
                            out.add((raw[i].toLong() and 0xFF) or
                                ((raw[i + 1].toLong() and 0xFF) shl 8) or
                                ((raw[i + 2].toLong() and 0xFF) shl 16) or
                                ((raw[i + 3].toLong() and 0xFF) shl 24))
                            i += 4
                        }
                    }
                }
            }
            return out
        }
        val r = parse(payload)
        return collect(r, 1) to collect(r, 3)
    }

    fun decodeFromRadio(raw: ByteArray): FromRadioResult {
        if (raw.isEmpty()) return FromRadioResult(null, null, null)
        val fr = parse(raw)
        var pkt: RxPacket? = null
        var node: RxNodeInfo? = null
        var myNum: Long? = null
        fr.first(2)?.let { pb ->
            val mp = parse(pb)
            val from = mp.fixed32Of(1) ?: 0L
            mp.first(4)?.let { db ->
                val d = parse(db)
                val port = d.varintOf(1)?.toInt() ?: -1
                val payload = d.first(2) ?: ByteArray(0)
                pkt = RxPacket(from, port, payload,
                    id = mp.fixed32Of(6) ?: 0L,
                    channel = mp.varintOf(3)?.toInt() ?: 0,
                    to = mp.fixed32Of(2) ?: BROADCAST,
                    replyId = d.fixed32Of(7) ?: 0L,
                    emoji = d.fixed32Of(8) ?: 0L,
                    requestId = d.varintOf(6) ?: 0L,
                    rxTime = mp.fixed32Of(7) ?: 0L,
                    rxSnr = mp.floatOf(8),
                    rxRssi = mp.varintOf(12)?.toInt(),
                    hopStart = mp.varintOf(15)?.toInt(),
                    hopLimit = mp.varintOf(9)?.toInt())
            }
        }
        fr.first(4)?.let { nb ->
            val n = parse(nb)
            val num = n.varintOf(1) ?: 0L
            var name = ""; var short = ""; var hw: Int? = null
            var unmsg = false
            var urole: Int? = null
            var pubKey: ByteArray? = null
            n.first(2)?.let { ub -> val u = parse(ub)
                name = u.stringOf(2) ?: ""; short = u.stringOf(3) ?: ""
                hw = u.varintOf(5)?.toInt() // User.hw_model
                // User.role (field 7) is a proto3 scalar: CLIENT (0)
                // is the default, so a client-role node's User omits
                // the field entirely. Absent in a PRESENT User means
                // 0 — not "unknown" (0.9.22: cards read "Unknown
                // Role" for every client node, and the connected
                // radio's own role line never resolved). Nonzero
                // roles are always on the wire (field-proven:
                // CLIENT_MUTE renders). Null survives only when the
                // NodeInfo carries no User at all.
                urole = u.varintOf(7)?.toInt() ?: 0 // User.role
                pubKey = u.first(8) // User.public_key (bytes)
                unmsg = (u.varintOf(9) ?: 0L) != 0L } // User.is_unmessagable
            var lat: Double? = null; var lon: Double? = null; var alt: Int? = null
            var precBits: Int? = null
            n.first(3)?.let { pb -> val p = parse(pb)
                p.sfixed32Of(1)?.let { if (it != 0) lat = it / 1e7 }
                p.sfixed32Of(2)?.let { if (it != 0) lon = it / 1e7 }
                p.varintOf(3)?.let { alt = it.toInt() } // Position.altitude (int32)
                precBits = p.varintOf(23)?.toInt() } // Position.precision_bits
            var batt: Int? = null; var volt: Double? = null
            var chU: Float? = null; var airT: Float? = null; var upS: Long? = null
            n.first(6)?.let { db -> // NodeInfo.device_metrics
                val dm = parse(db)
                batt = dm.varintOf(1)?.toInt() // battery_level
                volt = dm.floatOf(2)?.toDouble() // voltage
                chU = dm.floatOf(3) // channel_utilization
                airT = dm.floatOf(4) // air_util_tx
                upS = dm.varintOf(5) // uptime_seconds
            }
            node = RxNodeInfo(num, name, short, lat, lon, n.floatOf(4), alt, batt,
                n.fixed32Of(5), // NodeInfo.last_heard
                hw, n.varintOf(9)?.toInt(), // User.hw_model, NodeInfo.hops_away
                volt, unmsg, precBits, chU, airT, upS,
                n.varintOf(11)?.let { it != 0L }, // NodeInfo.is_ignored
                urole,
                pubKey,
                n.varintOf(12)?.let { it != 0L }, // NodeInfo.is_key_manually_verified
                n.varintOf(8)?.let { it != 0L }, // NodeInfo.via_mqtt
                n.varintOf(7)?.toInt(), // NodeInfo.channel
                fromDump = true) // 0.9.67: a saved-DB record, not a live hearing
        }
        fr.first(3)?.let { mb -> myNum = parse(mb).varintOf(1) }
        val channels = mutableListOf<RxChannel>()
        fr.fields[10]?.forEach { (_, cb) ->
            val c = parse(cb)
            // proto3 elides a zero index: an absent field 1 IS slot 0
            // (the primary) — defaulting to 0 instead of dropping the
            // frame; a missing index must never discard a channel.
            val idx = c.varintOf(1)?.toInt() ?: 0
            if (idx !in 0..7) return@forEach
            var cname = ""; var pskLen = -1
            val settingsRaw = c.first(2)
            settingsRaw?.let { sb ->
                val s = parse(sb)
                cname = s.stringOf(3) ?: ""
                pskLen = s.first(2)?.size ?: -1 // ChannelSettings.psk: length only
            }
            channels.add(RxChannel(idx, cname, c.varintOf(3)?.toInt() ?: 0,
                pskLen, settingsRaw))
        }
        // FromRadio.metadata (field 13) -> DeviceMetadata{firmware_version=1}:
        // the connected radio's OWN firmware version (self report only).
        val metaFw = fr.first(13)?.let { parse(it).stringOf(1) }
        // 0.9.12: the config dump carries ONE Config section (FromRadio
        // field 5) and ONE ModuleConfig section (field 9) per message; the
        // Settings store keeps the latest raw bytes of each section so a
        // save can read-modify-write exactly what the radio reported.
        var cfgSec: Pair<String, ByteArray>? = null
        fr.first(5)?.let { raw ->
            val r = parse(raw)
            for ((name, tag) in CFG_TAG) r.first(tag)?.let { cfgSec = name to it }
        }
        var modSec: Pair<String, ByteArray>? = null
        fr.first(9)?.let { raw ->
            val r = parse(raw)
            for ((name, tag) in MOD_TAG) r.first(tag)?.let { modSec = name to it }
        }
        return FromRadioResult(pkt, node, myNum, channels, fr.first(7) != null,
            metaFw, cfgSec, modSec)
    }

    /** A live NODEINFO_APP packet payload IS a bare User message
     *  (mesh.pb.h User: long_name=2, short_name=3, hw_model=5,
     *  role=7, public_key=8, is_unmessagable=9) — decode it into the
     *  same RxNodeInfo shape the FromRadio.node_info path produces,
     *  so one filing routine serves both. Field extraction mirrors
     *  the dump decode above, including its proto3 role rule (an
     *  absent role in a PRESENT User means CLIENT = 0). Position,
     *  metrics and last_heard are NodeInfo-only and stay null, and
     *  fromDump stays false — the filer stamps the record "now",
     *  which is honest here: we did just receive this packet. */
    fun decodeUser(payload: ByteArray, num: Long): RxNodeInfo {
        val u = parse(payload)
        return RxNodeInfo(num,
            name = u.stringOf(2) ?: "",
            shortName = u.stringOf(3) ?: "",
            lat = null, lon = null, snr = null,
            hwModel = u.varintOf(5)?.toInt(), // User.hw_model
            unmessagable = (u.varintOf(9) ?: 0L) != 0L, // User.is_unmessagable
            role = u.varintOf(7)?.toInt() ?: 0, // User.role
            publicKey = u.first(8)) // User.public_key (bytes)
    }
}
