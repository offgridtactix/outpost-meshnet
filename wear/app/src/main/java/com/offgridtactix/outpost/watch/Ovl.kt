package com.offgridtactix.outpost.watch

/**
 * OVL1 helpers the watch needs — send builders identical to the phone
 * app's Overland.kt wire output, plus just enough parsing to render an
 * incoming message as the "last message" line. See docs/PROTOCOL.md.
 */
object Ovl {
    private fun fmt(v: Double?): String =
        if (v == null) "0" else "%.6f".format(v)

    fun buildOk(): ByteArray = "OVL1:OK".toByteArray(Charsets.UTF_8)

    /** SOS with no position of our own — the connected radio beacons its
     *  own fix separately; 0,0 is the protocol's "no position" value. */
    fun buildSos(lat: Double?, lon: Double?): ByteArray =
        "OVL1:SOS:${fmt(lat)},${fmt(lon)}".toByteArray(Charsets.UTF_8)

    fun buildSosCancel(): ByteArray = "OVL1:SOS_CANCEL".toByteArray(Charsets.UTF_8)

    fun buildMsg(text: String): ByteArray =
        "OVL1:MSG:${text.take(140)}".toByteArray(Charsets.UTF_8)

    /** Display text for an incoming PRIVATE_APP payload, or null when it
     *  isn't chat content worth showing as the last message. */
    fun chatText(payload: ByteArray): String? {
        val s = try { String(payload, Charsets.UTF_8) } catch (_: Exception) { return null }
        return when {
            s.startsWith("OVL1:MSG:") -> s.removePrefix("OVL1:MSG:")
            s == "OVL1:OK" -> "✓ I'm OK"
            else -> null
        }
    }
}
