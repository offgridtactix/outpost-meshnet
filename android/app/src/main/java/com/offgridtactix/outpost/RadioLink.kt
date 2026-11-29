package com.offgridtactix.outpost

import java.security.SecureRandom

/**
 * Transport abstraction (0.9.6, wave 6). Everything above the link —
 * MainActivity's packet dispatch, receipts, friends, relay — speaks to
 * THIS surface, so the radio can be reached over Bluetooth (MeshBle)
 * or Wi-Fi/TCP (TcpLink) without the app logic caring which.
 *
 * The packet builders live here because they are pure protobuf: every
 * send ends in [transmit] with one complete ToRadio protobuf. The
 * transports differ only in how those bytes reach the radio — BLE
 * writes them to the ToRadio characteristic as-is; TCP frames them
 * (0x94 0xC3 + uint16 BE length, the Meshtastic stream protocol).
 *
 * Callbacks stay MeshBle.Callbacks (it predates the split); both
 * transports report through it.
 */
abstract class RadioLink(protected val cb: MeshBle.Callbacks) {

    /** Human label for status surfaces: "BLE" / "Wi-Fi". */
    abstract val transportLabel: String

    abstract val connected: Boolean
    abstract val scanning: Boolean

    /** Open a connection to [target]: a BLE MAC for MeshBle, or
     *  "host:port" for TcpLink. Async — results arrive via Callbacks. */
    abstract fun connect(target: String)
    abstract fun disconnect()
    abstract fun startScan()
    abstract fun stopScan()

    /** BLE only: ask the link for its current RSSI; the answer (if any)
     *  arrives via Callbacks.onRssi. Default: unsupported, no-op. */
    open fun pollRssi() {}

    /** Transmit ONE complete ToRadio protobuf over this transport. */
    protected abstract fun transmit(toRadioPayload: ByteArray)

    /** Optional observer for link-level events worth surfacing (the
     *  app's Radio Log tool). MainActivity sets it; null elsewhere. */
    var eventSink: ((String) -> Unit)? = null

    /** The phone-API config handshake — identical on every transport.
     *  Call once the byte pipe is up, before reporting connected. */
    protected fun sendWantConfig() {
        transmit(Proto.toRadioWantConfig(System.currentTimeMillis() % 100000))
    }

    /** 0.9.9: public wrapper — re-read the radio's config (channels,
     *  owner, node DB) after an admin write, so prefilled forms and room
     *  cards show read-back truth instead of optimistic guesses. */
    fun refreshConfig() = sendWantConfig()

    // 0.9.9: expansion-host TX accounting (rf.stats). Every builder
    // funnels through here so the counters see all traffic the app
    // originates; airtime uses the firmware host's estimator.
    @Volatile var txPackets: Int = 0; private set
    @Volatile var txAirtimeMs: Long = 0; private set
    protected fun transmitCounted(toRadioPayload: ByteArray) {
        txPackets++
        txAirtimeMs += toRadioPayload.size * 4L + 12
        ExpansionFeed.noteTx(toRadioPayload.size)
        transmit(toRadioPayload)
    }

    // ---------- identity ----------

    var myNodeNum: Long = 0
        private set

    fun setMyNodeNum(n: Long) { myNodeNum = n }

    private fun newPacketId(): Long =
        (SecureRandom().nextInt() and 0x7FFFFFFF).toLong()
            .let { if (it == 0L) 1L else it }

    // ---------- packet builders (transport-independent) ----------

    /** Send a mesh packet: portnum + raw payload bytes on the given channel.
     *  Returns the packet ID put on the air (delivery receipts listen for a
     *  rebroadcast of this ID from a relay). */
    fun sendMesh(portnum: Int, payload: ByteArray, channel: Int = 0): Long =
        sendMeshTo(Proto.BROADCAST, portnum, payload, channel)

    /** Addressed send to ONE node. wantAck asks the destination's radio for
     *  a routing ACK (the DM delivery receipt). Returns the packet ID. */
    fun sendMeshTo(to: Long, portnum: Int, payload: ByteArray, channel: Int = 0,
                   wantAck: Boolean = false): Long {
        val id = newPacketId()
        val data = Proto.dataPacket(portnum, payload)
        val mp = Proto.meshPacket(to, channel, data, id, wantAck)
        transmitCounted(Proto.toRadio(mp))
        return id
    }

    /** Addressed request packet with Data.want_response set — the node
     *  profile page's position / telemetry / traceroute requests.
     *  want_ack is also set so the peer's radio link-ACKs the request.
     *  Returns the packet ID. */
    fun sendMeshReqTo(to: Long, portnum: Int, payload: ByteArray, channel: Int = 0): Long {
        val id = newPacketId()
        val data = Proto.dataPacketReq(portnum, payload)
        val mp = Proto.meshPacket(to, channel, data, id, wantAck = true)
        transmitCounted(Proto.toRadio(mp))
        return id
    }

    /** Plain text on the GIVEN channel — callers must pass the channel the
     *  user is actually composing in (room channel, not the 0 default).
     *  0.9.23: NO truncation here — through 0.9.22 these two functions
     *  silently cut every text at 160 chars, which amputated invite
     *  codes sent by message (~220 chars). Callers pass ONE on-air part
     *  that fits the radio's Data payload (233 bytes, firmware
     *  meshtastic_Constants_DATA_PAYLOAD_LEN): human chat is split by
     *  MainActivity.chunkText (one part = one packet = one receipt),
     *  and an invite code travels whole or not at all. */
    fun sendText(text: String, channel: Int = 0): Long =
        sendMesh(Proto.PORT_TEXT, text.toByteArray(Charsets.UTF_8), channel)

    /** Direct message: text ADDRESSED to one node with want_ack set. The
     *  peer's radio answers with a ROUTING_APP ACK citing this packet id.
     *  Same no-truncation contract as [sendText] (0.9.23). */
    fun sendTextTo(text: String, to: Long): Long =
        sendMeshTo(to, Proto.PORT_TEXT,
            text.toByteArray(Charsets.UTF_8), 0, wantAck = true)

    /** Stock tapback reaction: an emoji text packet carrying reply_id +
     *  emoji in its Data, broadcast on the target message's channel. */
    fun sendReaction(emoji: String, replyTo: Long, channel: Int): Long {
        val id = newPacketId()
        val data = Proto.dataPacketReact(Proto.PORT_TEXT,
            emoji.toByteArray(Charsets.UTF_8), replyTo)
        val mp = Proto.meshPacket(Proto.BROADCAST, channel, data, id)
        transmitCounted(Proto.toRadio(mp))
        return id
    }

    /** Tapback ADDRESSED to one node — reactions to DM messages go to the
     *  peer only, never broadcast. */
    fun sendReactionTo(emoji: String, replyTo: Long, to: Long): Long {
        val id = newPacketId()
        val data = Proto.dataPacketReact(Proto.PORT_TEXT,
            emoji.toByteArray(Charsets.UTF_8), replyTo)
        val mp = Proto.meshPacket(to, 0, data, id)
        transmitCounted(Proto.toRadio(mp))
        return id
    }

    /** Admin message to our own node (portnum 6, to=self, channel 0). */
    fun sendAdmin(adminBytes: ByteArray) {
        if (myNodeNum == 0L) { cb.onError("Node number unknown — reconnect the radio"); return }
        eventSink?.invoke("TX admin message · ${adminBytes.size} B")
        val data = Proto.dataPacket(Proto.PORT_ADMIN_APP, adminBytes) +
                Proto.varintField(3, 1L) // want_response
        val mp = Proto.meshPacket(myNodeNum, 0, data)
        transmitCounted(Proto.toRadio(mp))
    }

    /** Remote admin (0.9.16): an AdminMessage ADDRESSED to another
     *  node, carried by the connected radio — its firmware
     *  PKI-encrypts and signs originated packets to a known node
     *  automatically, so the session's signing identity is the
     *  connected radio's key. want_response is set so the target
     *  answers (or refuses with a routing error). Returns the
     *  packet ID put on the air. */
    fun sendAdminTo(to: Long, adminBytes: ByteArray): Long {
        val id = newPacketId()
        eventSink?.invoke("TX admin message → !%08x · ${adminBytes.size} B"
            .format(to.toInt()))
        val data = Proto.dataPacket(Proto.PORT_ADMIN_APP, adminBytes) +
                Proto.varintField(3, 1L) // want_response
        val mp = Proto.meshPacket(to, 0, data, id)
        transmitCounted(Proto.toRadio(mp))
        return id
    }

    fun sendOvl(payload: ByteArray, channel: Int): Long =
        sendMesh(Proto.PORT_PRIVATE_APP, payload, channel)

    // ---------- 0.9.9: caller-specified packet ids (retry-id fix) ----------
    // A retry or resend of a message MUST reuse attempt 1's id: the old
    // behaviour minted a fresh random id per attempt, so receivers had
    // no key to dedupe on and every relay copy rendered as a new message.

    /** Channel send with an explicit packet id. */
    fun sendMeshId(portnum: Int, payload: ByteArray, channel: Int, id: Long) {
        val data = Proto.dataPacket(portnum, payload)
        val mp = Proto.meshPacket(Proto.BROADCAST, channel, data, id, wantAck = false)
        transmitCounted(Proto.toRadio(mp))
    }

    /** Addressed send with an explicit packet id (DM resend). */
    fun sendMeshToId(to: Long, portnum: Int, payload: ByteArray, id: Long,
                     wantAck: Boolean = false) {
        val data = Proto.dataPacket(portnum, payload)
        val mp = Proto.meshPacket(to, 0, data, id, wantAck)
        transmitCounted(Proto.toRadio(mp))
    }
}
