package com.offgridtactix.outpost

/**
 * Static bridge so background components (OverdueReceiver, OverdueAlertActivity)
 * can send through the live BLE link owned by MainActivity.
 * sendOvl(payload, channel) returns true if the packet was handed to the radio.
 */
object BleLink {
    var sendOvl: ((ByteArray, Int) -> Boolean)? = null

    /** Addressed OVL1 send (PRIVATE_APP to ONE node, want_ack) — the
     *  people-scope fan-out for check-ins (0.9.10). Returns true if the
     *  packet was handed to the radio. */
    var sendOvlTo: ((ByteArray, Long) -> Boolean)? = null
}
