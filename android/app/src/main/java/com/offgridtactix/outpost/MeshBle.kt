package com.offgridtactix.outpost

import android.annotation.SuppressLint
import android.bluetooth.*
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import java.util.ArrayDeque
import java.util.UUID

/**
 * BLE client for the standard Meshtastic phone API — the Bluetooth
 * RadioLink (0.9.6: packet building moved up into RadioLink; this class
 * is the byte pipe + scan/connect machinery).
 * Service 6ba1b218-15a8-461f-9fa8-5dcae273eafd; ToRadio = write,
 * FromRadio = read (drain until empty), FromNum = notify doorbell.
 *
 * 0.9.9 connection discipline (the 0.9.8 audit fixes — mirror of the
 * TcpLink pattern): a link is reported UP only after the full sequence
 * connect → bond settled → services discovered → characteristics found
 * → FromNum subscribed. Teardown is SYNCHRONOUS and exactly-once: it
 * clears the GATT queue AND its busy flag (the stuck-flag bug that made
 * later connections "connect but deaf"), closes the gatt, and reports
 * onDisconnected in the same call when the link was up — a manual
 * Disconnect takes effect on tap, not whenever a zombie callback
 * feels like arriving. Every GATT callback carries a generation stamp;
 * events from a superseded gatt are dropped. GATT statuses are checked
 * and drop causes logged. A 15 s watchdog bounds the whole connect
 * sequence; an unfinished link is torn down as an error. Pairing
 * failure is a disconnect, never a "connected" radio. Unintentional
 * drops auto-reconnect with bounded backoff (5 s / 15 s / 30 s, 3
 * attempts) unless the user turned BLE auto-reconnect off.
 */
@SuppressLint("MissingPermission")
class MeshBle(private val ctx: Context, cb: Callbacks) : RadioLink(cb) {

    interface Callbacks {
        fun onBleDeviceFound(name: String, address: String)
        fun onConnected(deviceName: String)
        fun onDisconnected()
        fun onFromRadio(raw: ByteArray)
        fun onError(msg: String)
        /** BLE link RSSI (dBm), answer to RadioLink.pollRssi(). Other
         *  transports never call it. */
        fun onRssi(rssi: Int) {}
    }

    companion object {
        val SVC: UUID = UUID.fromString("6ba1b218-15a8-461f-9fa8-5dcae273eafd")
        val CHR_TORADIO: UUID = UUID.fromString("f75c76d2-129e-4dad-a1dd-7866124401e7")
        val CHR_FROMRADIO: UUID = UUID.fromString("2c55e69e-4993-11ed-b878-0242ac120002")
        val CHR_FROMNUM: UUID = UUID.fromString("ed9da18c-a800-4f66-a670-aa7547e34453")
        val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
        const val CONNECT_WATCHDOG_MS = 15_000L
        val RECONNECT_BACKOFF_MS = longArrayOf(5_000, 15_000, 30_000)
    }

    override val transportLabel = "BLE"

    private val btMgr = ctx.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager
    private val scanner get() = btMgr.adapter?.bluetoothLeScanner
    private val mainHandler = Handler(Looper.getMainLooper())

    /** User preference (SETUP → Connect): auto-reconnect after an
     *  unintentional drop. MainActivity owns the persisted value. */
    @Volatile var autoReconnect: Boolean = true

    /** The MAC this link is connected/connecting to (0.9.10) — lets
     *  MainActivity key RECENT CONNECTIONS by identity even when a
     *  connection completed via auto-reconnect, where no UI tap ever
     *  named the target. */
    val currentTarget: String? get() = lastTarget

    /** True when the current/last teardown was asked for via
     *  disconnect() — auto-reconnect never resurrects a deliberate
     *  disconnect (TcpLink parity). */
    @Volatile var intentionalClose = false
        private set

    private enum class Phase { IDLE, CONNECTING, BONDING, DISCOVERING, SUBSCRIBING, UP }

    @Volatile private var phase = Phase.IDLE
    @Volatile private var up = false
    /** Bumped on every connect/teardown; callbacks stamped with an old
     *  generation belong to a dead gatt and are ignored. */
    @Volatile private var generation = 0

    private var gatt: BluetoothGatt? = null
    private var chrTo: BluetoothGattCharacteristic? = null
    private var chrFrom: BluetoothGattCharacteristic? = null
    private var chrNum: BluetoothGattCharacteristic? = null
    private var deviceName = "Outpost radio"
    private var lastTarget: String? = null
    private var reconnectAttempts = 0
    private var bondReceiver: BroadcastReceiver? = null

    // Serialized GATT op queue: BLE allows one outstanding operation.
    // teardown() MUST reset busy with the queue — see class doc.
    private val queue = ArrayDeque<() -> Unit>()
    private var busy = false
    @Synchronized private fun enqueue(op: () -> Unit) { queue.add(op); pump() }
    @Synchronized private fun pump() {
        if (busy || queue.isEmpty()) return
        busy = true
        val op = queue.removeFirst()
        try { op() } catch (e: Exception) { busy = false; log("BLE op failed: ${e.message}"); pump() }
    }
    @Synchronized private fun opDone() { busy = false; pump() }
    @Synchronized private fun resetQueue() { queue.clear(); busy = false }

    override var scanning = false
        private set
    override val connected: Boolean get() = up

    private fun log(msg: String) { eventSink?.invoke(msg) }

    private fun gattStatusName(status: Int): String = when (status) {
        BluetoothGatt.GATT_SUCCESS -> "ok"
        8 -> "connection timeout (HCI 0x08)"
        19 -> "remote user terminated (HCI 0x13)"
        22 -> "local host terminated (HCI 0x16)"
        61 -> "MIC failure (HCI 0x3D)"
        133 -> "GATT error 133"
        257 -> "GATT failure 257"
        else -> "status $status"
    }

    /** RadioLink transmit: one ToRadio protobuf, written as-is to the
     *  ToRadio characteristic through the serialized GATT queue. Writes
     *  with no live gatt (mid-teardown, long dead) drop quietly — the
     *  same contract TcpLink's dead-socket writes have. */
    override fun transmit(toRadioPayload: ByteArray) {
        if (gatt == null) { log("BLE TX dropped (${toRadioPayload.size} B) — no live gatt"); return }
        enqueue { writeToRadio(toRadioPayload) }
    }

    // ---------- scan ----------

    private val scanCb = object : ScanCallback() {
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            val dev = result.device
            cb.onBleDeviceFound(dev.name ?: "Outpost radio", dev.address)
        }
    }

    override fun startScan() {
        stopScan()
        try {
            val filter = ScanFilter.Builder().setServiceUuid(ParcelUuid(SVC)).build()
            val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
            scanner?.startScan(listOf(filter), settings, scanCb)
            scanning = true
        } catch (e: Exception) { cb.onError("BLE scan failed: ${e.message}") }
    }

    override fun stopScan() {
        if (scanning) { try { scanner?.stopScan(scanCb) } catch (_: Exception) {} }
        scanning = false
    }

    // ---------- connect / teardown ----------

    override fun connect(target: String) {
        stopScan()
        // A fresh manual connect supersedes whatever came before —
        // torn down silently (no callbacks for the corpse).
        teardownLocked(report = false, error = null)
        intentionalClose = false
        reconnectAttempts = 0
        lastTarget = target
        beginConnect(target)
    }

    private fun beginConnect(target: String) {
        val gen = ++generation
        phase = Phase.CONNECTING
        val dev = try { btMgr.adapter.getRemoteDevice(target) }
            catch (e: Exception) { cb.onError("BLE: bad address — ${e.message}"); phase = Phase.IDLE; return }
        deviceName = try { dev.name ?: deviceName } catch (_: Exception) { deviceName }
        log("BLE connect → $target")
        armWatchdog(gen)
        gatt = try {
            dev.connectGatt(ctx, false, gattCb, BluetoothDevice.TRANSPORT_LE)
        } catch (e: Exception) {
            teardownLocked(report = true, error = "BLE connect failed: ${e.message}")
            return
        }
    }

    override fun disconnect() {
        intentionalClose = true
        mainHandler.removeCallbacks(reconnectRunnable)
        teardownLocked(report = true, error = null)
    }

    private val watchdogRunnable = Runnable {
        if (phase != Phase.UP && phase != Phase.IDLE) {
            log("BLE connect watchdog fired in phase $phase — tearing down")
            teardownLocked(report = true,
                error = "BLE connect timed out (15 s) — radio never finished pairing/discovery")
        }
    }

    private fun armWatchdog(gen: Int) {
        mainHandler.removeCallbacks(watchdogRunnable)
        mainHandler.postDelayed(watchdogRunnable, CONNECT_WATCHDOG_MS)
    }

    private val reconnectRunnable = Runnable {
        if (intentionalClose || !autoReconnect) return@Runnable
        val t = lastTarget ?: return@Runnable
        log("BLE auto-reconnect attempt ${reconnectAttempts + 1} → $t")
        teardownLocked(report = false, error = null)
        beginConnect(t)
    }

    private fun scheduleReconnect() {
        if (intentionalClose || !autoReconnect) return
        if (reconnectAttempts >= RECONNECT_BACKOFF_MS.size) {
            log("BLE auto-reconnect: gave up after ${RECONNECT_BACKOFF_MS.size} attempts")
            return
        }
        val delay = RECONNECT_BACKOFF_MS[reconnectAttempts]
        reconnectAttempts++
        log("BLE auto-reconnect in ${delay / 1000} s (attempt $reconnectAttempts)")
        mainHandler.removeCallbacks(reconnectRunnable)
        mainHandler.postDelayed(reconnectRunnable, delay)
    }

    /**
     * The single way a link dies. Exactly-once per up-transition:
     * flips state, clears the GATT queue AND the busy flag, unregisters
     * the bond receiver, cancels the watchdog, closes the gatt — then
     * reports: onDisconnected when the link was up; onError instead
     * when a connect attempt failed before UP (and it wasn't asked
     * for). An unintentional loss of an UP link schedules a bounded
     * auto-reconnect.
     */
    @Synchronized
    private fun teardownLocked(report: Boolean, error: String?) {
        val wasUp = up
        val wasConnecting = phase != Phase.IDLE && phase != Phase.UP
        up = false
        phase = Phase.IDLE
        generation++ // invalidate every outstanding gatt callback
        mainHandler.removeCallbacks(watchdogRunnable)
        unregisterBondReceiver()
        resetQueue()
        chrTo = null; chrFrom = null; chrNum = null
        val g = gatt; gatt = null
        if (g != null) {
            try { g.disconnect() } catch (_: Exception) {}
            try { g.close() } catch (_: Exception) {}
        }
        if (!report) return
        when {
            wasUp -> {
                cb.onDisconnected()
                if (!intentionalClose) scheduleReconnect()
            }
            wasConnecting && error != null && !intentionalClose -> cb.onError(error)
            wasConnecting && !intentionalClose -> scheduleReconnect()
        }
    }

    /** GATT-thread entry point (callbacks are NOT on the main thread,
     *  and teardownLocked is synchronized — wrap the lock section). */
    private fun teardownFromCallback(error: String?) {
        synchronized(this) { teardownLocked(report = true, error = error) }
    }

    // ---------- bonding ----------

    private fun registerBondReceiver(gen: Int) {
        if (bondReceiver != null) return
        val rcv = object : BroadcastReceiver() {
            override fun onReceive(c: Context, intent: Intent) {
                if (gen != generation) return
                if (intent.action != BluetoothDevice.ACTION_BOND_STATE_CHANGED) return
                val dev = if (Build.VERSION.SDK_INT >= 33)
                    intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java)
                else @Suppress("DEPRECATION") intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE)
                if (dev?.address != lastTarget) return
                when (intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, -1)) {
                    BluetoothDevice.BOND_BONDED -> {
                        log("BLE bond settled (paired)")
                        unregisterBondReceiver()
                        if (phase == Phase.BONDING) proceedToDiscovery()
                    }
                    BluetoothDevice.BOND_NONE -> {
                        log("BLE pairing FAILED (bond removed/refused)")
                        teardownFromCallback("BLE pairing failed — the radio refused or the pairing was cancelled")
                    }
                }
            }
        }
        bondReceiver = rcv
        val filter = IntentFilter(BluetoothDevice.ACTION_BOND_STATE_CHANGED)
        try {
            if (Build.VERSION.SDK_INT >= 33)
                ctx.registerReceiver(rcv, filter, Context.RECEIVER_NOT_EXPORTED)
            else ctx.registerReceiver(rcv, filter)
        } catch (e: Exception) { log("BLE bond receiver failed: ${e.message}") }
    }

    private fun unregisterBondReceiver() {
        val r = bondReceiver ?: return
        bondReceiver = null
        try { ctx.unregisterReceiver(r) } catch (_: Exception) {}
    }

    /** Bond settled (or not required): walk the rest of the sequence.
     *  Priority first, then MTU, then discovery (MTU callback drives it). */
    private fun proceedToDiscovery() {
        val g = gatt ?: return
        phase = Phase.DISCOVERING
        try { g.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_BALANCED) }
        catch (_: Exception) {}
        try { if (!g.requestMtu(512)) g.discoverServices() }
        catch (e: Exception) { log("BLE MTU request failed: ${e.message}"); try { g.discoverServices() } catch (_: Exception) {} }
    }

    /** BLE link RSSI — the answer lands in Callbacks.onRssi via the
     *  GATT queue, so it serializes with the packet traffic. */
    override fun pollRssi() {
        val g = gatt ?: return
        if (!up) return
        enqueue {
            try { if (!g.readRemoteRssi()) opDone() } catch (_: Exception) { opDone() }
        }
    }

    private val gattCb = object : BluetoothGattCallback() {
        /** Every callback first proves its gatt is still the live one. */
        private fun stale(g: BluetoothGatt): Boolean = g !== gatt

        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            if (stale(g)) return
            if (status != BluetoothGatt.GATT_SUCCESS) {
                log("BLE connection event: ${gattStatusName(status)}, state=$newState")
            }
            when (newState) {
                BluetoothProfile.STATE_CONNECTED -> {
                    if (status != BluetoothGatt.GATT_SUCCESS) {
                        teardownFromCallback("BLE connect failed (${gattStatusName(status)})")
                        return
                    }
                    log("BLE link up — settling bond")
                    when (g.device.bondState) {
                        BluetoothDevice.BOND_BONDED -> proceedToDiscovery()
                        BluetoothDevice.BOND_BONDING -> {
                            phase = Phase.BONDING
                            registerBondReceiver(generation)
                        }
                        else -> {
                            // BOND_NONE: start pairing. createBond false
                            // means "already bonded / cannot start" — if
                            // the state still says NONE afterwards, the
                            // discovery below proceeds unbonded and the
                            // watchdog bounds the outcome.
                            phase = Phase.BONDING
                            registerBondReceiver(generation)
                            val started = try { g.device.createBond() } catch (e: Exception) {
                                log("BLE createBond threw: ${e.message}"); false
                            }
                            if (!started && g.device.bondState == BluetoothDevice.BOND_BONDED) {
                                unregisterBondReceiver()
                                proceedToDiscovery()
                            } else if (!started) {
                                log("BLE createBond declined — proceeding; watchdog bounds this")
                                unregisterBondReceiver()
                                proceedToDiscovery()
                            }
                        }
                    }
                }
                BluetoothProfile.STATE_DISCONNECTED -> {
                    log("BLE disconnected (${gattStatusName(status)})")
                    teardownFromCallback(
                        if (phase != Phase.UP && phase != Phase.IDLE)
                            "BLE link dropped during connect (${gattStatusName(status)})"
                        else null)
                }
            }
        }

        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {
            if (stale(g)) return
            if (status != BluetoothGatt.GATT_SUCCESS)
                log("BLE MTU change failed (${gattStatusName(status)}) — discovering anyway")
            try { g.discoverServices() } catch (e: Exception) {
                teardownFromCallback("BLE service discovery failed: ${e.message}")
            }
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            if (stale(g)) return
            if (status != BluetoothGatt.GATT_SUCCESS) {
                teardownFromCallback("BLE service discovery failed (${gattStatusName(status)})")
                return
            }
            val svc = g.getService(SVC) ?: run {
                teardownFromCallback("Mesh service not found on this device"); return
            }
            chrTo = svc.getCharacteristic(CHR_TORADIO)
            chrFrom = svc.getCharacteristic(CHR_FROMRADIO)
            chrNum = svc.getCharacteristic(CHR_FROMNUM)
            if (chrTo == null || chrFrom == null || chrNum == null) {
                teardownFromCallback("Mesh characteristics missing on this device")
                return
            }
            phase = Phase.SUBSCRIBING
            // Handshake: ask for config + node stream, then subscribe to
            // FromNum. UP only once the subscription write completes —
            // see onDescriptorWrite.
            sendWantConfig()
            enqueue { subscribe(chrNum!!) }
        }

        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) {
            if (stale(g)) { opDone(); return }
            if (d.characteristic?.uuid == CHR_FROMNUM && phase == Phase.SUBSCRIBING) {
                if (status != BluetoothGatt.GATT_SUCCESS) {
                    opDone()
                    teardownFromCallback("BLE FromNum subscribe failed (${gattStatusName(status)})")
                    return
                }
                // THE up-transition: services discovered AND bond
                // settled AND notifications live. Now — and only now —
                // the app may hear "connected".
                phase = Phase.UP
                up = true
                reconnectAttempts = 0
                mainHandler.removeCallbacks(watchdogRunnable)
                log("BLE connected (bond settled, services up)")
                cb.onConnected(deviceName)
                opDone()
                // Initial drain in case packets are already queued.
                enqueue { readFromRadio() }
                return
            }
            if (status != BluetoothGatt.GATT_SUCCESS)
                log("BLE descriptor write failed (${gattStatusName(status)})")
            opDone()
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic, value: ByteArray) {
            if (stale(g)) return
            if (c.uuid == CHR_FROMNUM) enqueue { readFromRadio() }
        }

        // Legacy signature for older API levels.
        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) {
            onCharacteristicChanged(g, c, c.value ?: ByteArray(0))
        }

        override fun onCharacteristicRead(g: BluetoothGatt, c: BluetoothGattCharacteristic, value: ByteArray, status: Int) {
            if (stale(g)) { opDone(); return }
            if (status != BluetoothGatt.GATT_SUCCESS)
                log("BLE read failed (${gattStatusName(status)})")
            if (c.uuid == CHR_FROMRADIO) {
                if (status == BluetoothGatt.GATT_SUCCESS && value.isNotEmpty()) {
                    cb.onFromRadio(value)
                    enqueue { readFromRadio() } // keep draining
                }
            }
            opDone()
        }

        override fun onCharacteristicRead(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) {
            @Suppress("DEPRECATION")
            onCharacteristicRead(g, c, c.value ?: ByteArray(0), status)
        }

        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) {
            if (status != BluetoothGatt.GATT_SUCCESS)
                log("BLE write failed (${gattStatusName(status)})")
            opDone()
        }

        override fun onReadRemoteRssi(g: BluetoothGatt, rssi: Int, status: Int) {
            if (!stale(g) && status == BluetoothGatt.GATT_SUCCESS) cb.onRssi(rssi)
            if (status != BluetoothGatt.GATT_SUCCESS)
                log("BLE RSSI read failed (${gattStatusName(status)})")
            opDone()
        }
    }

    private fun writeToRadio(payload: ByteArray) {
        val g = gatt ?: run { opDone(); return }
        val c = chrTo ?: run { opDone(); return }
        try {
            val ok = if (Build.VERSION.SDK_INT >= 33) {
                g.writeCharacteristic(c, payload, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) ==
                    BluetoothStatusCodes.SUCCESS
            } else {
                @Suppress("DEPRECATION")
                c.value = payload
                @Suppress("DEPRECATION")
                c.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                @Suppress("DEPRECATION")
                g.writeCharacteristic(c)
            }
            if (!ok) { opDone(); log("BLE write refused by stack") }
        } catch (e: Exception) { opDone(); cb.onError("Write failed: ${e.message}") }
        // opDone fires in onCharacteristicWrite
    }

    private fun readFromRadio() {
        val g = gatt ?: run { opDone(); return }
        val c = chrFrom ?: run { opDone(); return }
        try {
            @Suppress("DEPRECATION")
            if (!g.readCharacteristic(c)) opDone()
        } catch (e: Exception) { opDone() }
        // opDone fires in onCharacteristicRead
    }

    private fun subscribe(c: BluetoothGattCharacteristic) {
        val g = gatt ?: run { opDone(); return }
        try {
            @Suppress("DEPRECATION")
            g.setCharacteristicNotification(c, true)
            val d = c.getDescriptor(CCCD) ?: run {
                opDone()
                teardownFromCallback("BLE FromNum has no notify descriptor")
                return
            }
            val ok = if (Build.VERSION.SDK_INT >= 33) {
                g.writeDescriptor(d, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE) ==
                    BluetoothStatusCodes.SUCCESS
            } else {
                @Suppress("DEPRECATION")
                d.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                @Suppress("DEPRECATION")
                g.writeDescriptor(d)
            }
            if (!ok) { opDone(); teardownFromCallback("BLE subscribe write refused by stack") }
        } catch (e: Exception) {
            opDone()
            teardownFromCallback("BLE subscribe failed: ${e.message}")
        }
    }
}
