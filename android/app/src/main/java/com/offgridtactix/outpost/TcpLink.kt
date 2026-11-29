package com.offgridtactix.outpost

import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket

/**
 * Wi-Fi/TCP transport (0.9.6, wave 6) — the second RadioLink beside
 * MeshBle. Meshtastic radios with Wi-Fi serve the SAME phone API over
 * TCP (stock port 4403) using the stream protocol: every ToRadio /
 * FromRadio protobuf is framed as
 *
 *     0x94 0xC3 <len hi> <len lo> <protobuf bytes>
 *
 * — byte-for-byte the stream the BLE characteristics carry, plus the
 * 4-byte header. So everything above RadioLink (handshake, dispatch,
 * receipts) runs identically; only the framing differs.
 *
 * Threading: connect() spawns a worker; a reader thread then owns the
 * socket and delivers each unframed FromRadio protobuf via
 * Callbacks.onFromRadio — the exact contract MeshBle's GATT drain
 * fulfills. Writes are synchronized; a write failure tears the link
 * down through the reader path so onDisconnected fires exactly once.
 */
class TcpLink(cb: MeshBle.Callbacks) : RadioLink(cb) {

    override val transportLabel = "Wi-Fi"

    @Volatile override var connected: Boolean = false
        private set
    override val scanning: Boolean get() = false

    /** True when the current/last teardown was asked for via
     *  disconnect() — MainActivity's auto-reconnect consults this so a
     *  deliberate DISCONNECT never resurrects itself. */
    @Volatile var intentionalClose = false
        private set

    @Volatile private var socket: Socket? = null
    @Volatile private var out: OutputStream? = null
    private val writeLock = Any()

    override fun startScan() { /* no discovery on TCP — targets are typed or recent */ }
    override fun stopScan() {}

    override fun connect(target: String) {
        // target = "host:port" (port defaults to the stock 4403).
        val host = target.substringBefore(':').trim()
        val port = target.substringAfter(':', "4403").trim().toIntOrNull() ?: 4403
        if (host.isEmpty()) { cb.onError("Wi-Fi: no host given"); return }
        intentionalClose = false
        closeSocketQuietly()
        val s = Socket()
        socket = s // assigned BEFORE connect() so disconnect() can abort it
        Thread({
            try {
                s.connect(InetSocketAddress(host, port), 10_000)
                s.tcpNoDelay = true
                out = s.getOutputStream()
                // Handshake first (as on BLE, wantConfig precedes the
                // connected report, so MainActivity's onConnected admin
                // sends queue behind it), then report up.
                sendWantConfig()
                connected = true
                cb.onConnected(target)
                readLoop(s.getInputStream())
            } catch (e: Exception) {
                if (connected) {
                    teardown()
                } else {
                    // Never got up: an error, not a disconnect — and no
                    // auto-reconnect loop hangs off it.
                    closeSocketQuietly()
                    if (!intentionalClose)
                        cb.onError("Wi-Fi connect failed: ${e.message ?: e.javaClass.simpleName}")
                }
            }
        }, "outpost-tcp").start()
    }

    override fun disconnect() {
        intentionalClose = true
        closeSocketQuietly()
        // The reader thread (blocked in read/connect) wakes with an
        // exception and runs teardown(), which reports onDisconnected
        // if the link was up. If no reader exists (never connected),
        // there is nothing to report.
    }

    /** Exactly-once down-transition: flip state, close, report. */
    @Synchronized
    private fun teardown() {
        val was = connected
        connected = false
        closeSocketQuietly()
        if (was) cb.onDisconnected()
    }

    private fun closeSocketQuietly() {
        try { socket?.close() } catch (_: Exception) {}
        socket = null
        out = null
    }

    /** Frame + write one ToRadio protobuf. Drops quietly when the pipe
     *  is down (BLE parity: writes to a dead GATT are dropped too);
     *  a mid-write failure closes the socket so the reader performs
     *  the single teardown. */
    override fun transmit(toRadioPayload: ByteArray) {
        val o = out ?: return
        val frame = ByteArray(4 + toRadioPayload.size)
        frame[0] = 0x94.toByte()
        frame[1] = 0xC3.toByte()
        frame[2] = (toRadioPayload.size shr 8).toByte()
        frame[3] = (toRadioPayload.size and 0xFF).toByte()
        toRadioPayload.copyInto(frame, 4)
        try {
            synchronized(writeLock) { o.write(frame); o.flush() }
        } catch (_: Exception) {
            closeSocketQuietly()
        }
    }

    /** Accumulate the byte stream and emit one onFromRadio per complete
     *  frame (payload only — the same bytes BLE delivers). Resyncs by
     *  dropping a byte whenever the magic header doesn't line up. */
    private fun readLoop(input: InputStream) {
        val acc = ByteArrayOutputStream()
        val chunk = ByteArray(1024)
        try {
            while (true) {
                val n = input.read(chunk)
                if (n < 0) break
                if (n == 0) continue
                acc.write(chunk, 0, n)
                while (true) {
                    val buf = acc.toByteArray()
                    if (buf.size < 4) break
                    if (buf[0] != 0x94.toByte() || buf[1] != 0xC3.toByte()) {
                        // Not at a frame boundary — drop one byte, resync.
                        acc.reset()
                        acc.write(buf, 1, buf.size - 1)
                        continue
                    }
                    val len = ((buf[2].toInt() and 0xFF) shl 8) or (buf[3].toInt() and 0xFF)
                    if (buf.size < 4 + len) break // wait for the rest
                    val payload = buf.copyOfRange(4, 4 + len)
                    acc.reset()
                    if (buf.size > 4 + len) acc.write(buf, 4 + len, buf.size - (4 + len))
                    if (payload.isNotEmpty()) cb.onFromRadio(payload)
                }
            }
        } catch (_: Exception) {
            // Socket closed / reset — teardown below reports it once.
        }
        teardown()
    }
}
