package com.offgridtactix.outpost.watch

import android.annotation.SuppressLint
import android.bluetooth.*
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.Build
import android.os.ParcelUuid
import java.util.ArrayDeque
import java.util.UUID

/**
 * BLE client for the standard Meshtastic phone API — a trimmed copy of
 * the phone app's MeshBle (same service/characteristics, same serialized
 * GATT op queue, same wantConfig handshake + FromNum drain loop). Only
 * the sends the watch performs are kept: PRIVATE_APP (OVL1) broadcasts.
 *
 * Service 6ba1b218-15a8-461f-9fa8-5dcae273eafd; ToRadio = write,
 * FromRadio = read (drain until empty), FromNum = notify doorbell.
 */
@SuppressLint("MissingPermission")
class MeshLink(private val ctx: Context, private val cb: Callbacks) {

    interface Callbacks {
        fun onDeviceFound(name: String, address: String)
        fun onConnected(deviceName: String)
        fun onDisconnected()
        fun onFromRadio(raw: ByteArray)
        fun onError(msg: String)
    }

    companion object {
        val SVC: UUID = UUID.fromString("6ba1b218-15a8-461f-9fa8-5dcae273eafd")
        val CHR_TORADIO: UUID = UUID.fromString("f75c76d2-129e-4dad-a1dd-7866124401e7")
        val CHR_FROMRADIO: UUID = UUID.fromString("2c55e69e-4993-11ed-b878-0242ac120002")
        val CHR_FROMNUM: UUID = UUID.fromString("ed9da18c-a800-4f66-a670-aa7547e34453")
        val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
    }

    private val btMgr = ctx.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager
    private val scanner get() = btMgr.adapter?.bluetoothLeScanner
    private var gatt: BluetoothGatt? = null
    private var chrTo: BluetoothGattCharacteristic? = null
    private var chrFrom: BluetoothGattCharacteristic? = null
    private var chrNum: BluetoothGattCharacteristic? = null

    // Serialized GATT op queue: BLE allows one outstanding operation.
    private val queue = ArrayDeque<() -> Unit>()
    private var busy = false
    @Synchronized private fun enqueue(op: () -> Unit) { queue.add(op); pump() }
    @Synchronized private fun pump() {
        if (busy || queue.isEmpty()) return
        busy = true
        val op = queue.removeFirst()
        try { op() } catch (e: Exception) { busy = false; cb.onError(e.message ?: "BLE op failed"); pump() }
    }
    @Synchronized private fun opDone() { busy = false; pump() }

    var scanning = false
        private set
    var connected = false
        private set
    var myNodeNum: Long = 0
        private set

    fun setMyNodeNum(n: Long) { myNodeNum = n }

    // ---------- scan ----------

    private val scanCb = object : ScanCallback() {
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            val dev = result.device
            cb.onDeviceFound(dev.name ?: "Outpost radio", dev.address)
        }
        override fun onScanFailed(errorCode: Int) {
            scanning = false
            cb.onError("Scan failed ($errorCode)")
        }
    }

    fun startScan() {
        stopScan()
        val filter = ScanFilter.Builder().setServiceUuid(ParcelUuid(SVC)).build()
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        try { scanner?.startScan(listOf(filter), settings, scanCb); scanning = true }
        catch (e: Exception) { cb.onError("Scan failed: ${e.message}") }
    }

    fun stopScan() {
        if (scanning) { try { scanner?.stopScan(scanCb) } catch (_: Exception) {} }
        scanning = false
    }

    // ---------- connect ----------

    fun connect(address: String) {
        stopScan()
        val dev = btMgr.adapter.getRemoteDevice(address)
        gatt = dev.connectGatt(ctx, false, gattCb, BluetoothDevice.TRANSPORT_LE)
    }

    fun disconnect() {
        try { gatt?.disconnect() } catch (_: Exception) {}
        try { gatt?.close() } catch (_: Exception) {}
        gatt = null; connected = false
    }

    private val gattCb = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            if (newState == BluetoothProfile.STATE_CONNECTED) {
                g.requestMtu(512)
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                connected = false
                queue.clear(); busy = false
                cb.onDisconnected()
            }
        }

        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {
            g.discoverServices()
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            val svc = g.getService(SVC) ?: run { cb.onError("Mesh service not found"); return }
            chrTo = svc.getCharacteristic(CHR_TORADIO)
            chrFrom = svc.getCharacteristic(CHR_FROMRADIO)
            chrNum = svc.getCharacteristic(CHR_FROMNUM)
            if (chrTo == null || chrFrom == null || chrNum == null) {
                cb.onError("Mesh characteristics missing"); return
            }
            enqueue { writeToRadio(Proto.toRadioWantConfig(System.currentTimeMillis() % 100000)) }
            enqueue { subscribe(chrNum!!) }
            connected = true
            cb.onConnected(g.device.name ?: "Outpost radio")
            enqueue { readFromRadio() }
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic, value: ByteArray) {
            if (c.uuid == CHR_FROMNUM) enqueue { readFromRadio() }
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) {
            onCharacteristicChanged(g, c, c.value ?: ByteArray(0))
        }

        override fun onCharacteristicRead(g: BluetoothGatt, c: BluetoothGattCharacteristic, value: ByteArray, status: Int) {
            if (c.uuid == CHR_FROMRADIO) {
                if (value.isNotEmpty()) {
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

        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) { opDone() }
        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) { opDone() }
    }

    private fun writeToRadio(payload: ByteArray) {
        val g = gatt ?: run { opDone(); return }
        val c = chrTo ?: run { opDone(); return }
        try {
            if (Build.VERSION.SDK_INT >= 33) {
                g.writeCharacteristic(c, payload, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT)
            } else {
                @Suppress("DEPRECATION")
                c.value = payload
                @Suppress("DEPRECATION")
                c.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                @Suppress("DEPRECATION")
                g.writeCharacteristic(c)
            }
        } catch (e: Exception) { opDone(); cb.onError("Write failed: ${e.message}") }
    }

    private fun readFromRadio() {
        val g = gatt ?: run { opDone(); return }
        val c = chrFrom ?: run { opDone(); return }
        try { g.readCharacteristic(c) } catch (e: Exception) { opDone() }
    }

    private fun subscribe(c: BluetoothGattCharacteristic) {
        val g = gatt ?: run { opDone(); return }
        try {
            g.setCharacteristicNotification(c, true)
            val d = c.getDescriptor(CCCD) ?: run { opDone(); return }
            if (Build.VERSION.SDK_INT >= 33) {
                g.writeDescriptor(d, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
            } else {
                @Suppress("DEPRECATION")
                d.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                @Suppress("DEPRECATION")
                g.writeDescriptor(d)
            }
        } catch (e: Exception) { opDone(); cb.onError("Subscribe failed: ${e.message}") }
    }

    // ---------- public send ----------

    private fun newPacketId(): Long =
        (java.security.SecureRandom().nextInt() and 0x7FFFFFFF).toLong()
            .let { if (it == 0L) 1L else it }

    /** Broadcast a PRIVATE_APP (OVL1) payload on [channel]. */
    fun sendOvl(payload: ByteArray, channel: Int): Long {
        val id = newPacketId()
        val data = Proto.dataPacket(Proto.PORT_PRIVATE_APP, payload)
        val mp = Proto.meshPacket(Proto.BROADCAST, channel, data, id)
        enqueue { writeToRadio(Proto.toRadio(mp)) }
        return id
    }
}
