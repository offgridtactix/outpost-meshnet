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
 * Watch side of the Outpost relay (LINKED mode). The phone app hosts a
 * BLE GATT service; this link is a plain BLE central to it — NO
 * Play-services / Wearable APIs anywhere, so a sideloaded build works
 * on any Wear OS watch.
 *
 * UUIDs are shared constants with the phone's RelayService:
 *   service  6f757470-7574-4f53-5400-000000000001
 *   command  ...0002 (watch writes UTF-8 lines: ACT:...)
 *   status   ...0003 (phone notifies status JSON lines)
 */
@SuppressLint("MissingPermission")
class RelayLink(private val ctx: Context, private val cb: Callbacks) {

    interface Callbacks {
        fun onPhoneFound(name: String, address: String)
        fun onConnected()
        fun onDisconnected()
        fun onStatus(json: String)
        fun onError(msg: String)
    }

    companion object {
        val SVC: UUID = UUID.fromString("6f757470-7574-4f53-5400-000000000001")
        val CHR_CMD: UUID = UUID.fromString("6f757470-7574-4f53-5400-000000000002")
        val CHR_STATUS: UUID = UUID.fromString("6f757470-7574-4f53-5400-000000000003")
        val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
    }

    private val btMgr = ctx.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager
    private val scanner get() = btMgr.adapter?.bluetoothLeScanner
    private var gatt: BluetoothGatt? = null
    private var chrCmd: BluetoothGattCharacteristic? = null
    private var chrStatus: BluetoothGattCharacteristic? = null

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

    private val scanCb = object : ScanCallback() {
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            cb.onPhoneFound(result.device.name ?: "Outpost phone", result.device.address)
        }
        override fun onScanFailed(errorCode: Int) {
            scanning = false
            cb.onError("Phone scan failed ($errorCode)")
        }
    }

    fun startScan() {
        stopScan()
        val filter = ScanFilter.Builder().setServiceUuid(ParcelUuid(SVC)).build()
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        try { scanner?.startScan(listOf(filter), settings, scanCb); scanning = true }
        catch (e: Exception) { cb.onError("Phone scan failed: ${e.message}") }
    }

    fun stopScan() {
        if (scanning) { try { scanner?.stopScan(scanCb) } catch (_: Exception) {} }
        scanning = false
    }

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
            val svc = g.getService(SVC) ?: run { cb.onError("Relay service not found"); return }
            chrCmd = svc.getCharacteristic(CHR_CMD)
            chrStatus = svc.getCharacteristic(CHR_STATUS)
            if (chrCmd == null || chrStatus == null) {
                cb.onError("Relay characteristics missing"); return
            }
            enqueue { subscribe(chrStatus!!) }
            connected = true
            cb.onConnected()
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic, value: ByteArray) {
            if (c.uuid == CHR_STATUS && value.isNotEmpty()) {
                cb.onStatus(String(value, Charsets.UTF_8))
            }
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) {
            onCharacteristicChanged(g, c, c.value ?: ByteArray(0))
        }

        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) { opDone() }
        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) { opDone() }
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

    /** Write one command line to the phone. False when not connected —
     *  the UI reports "not linked" instead of claiming a send. */
    fun sendCommand(line: String): Boolean {
        if (!connected) return false
        val g = gatt ?: return false
        val c = chrCmd ?: return false
        val bytes = (line + "\n").toByteArray(Charsets.UTF_8)
        enqueue {
            try {
                if (Build.VERSION.SDK_INT >= 33) {
                    g.writeCharacteristic(c, bytes, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT)
                } else {
                    @Suppress("DEPRECATION")
                    c.value = bytes
                    @Suppress("DEPRECATION")
                    c.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                    @Suppress("DEPRECATION")
                    g.writeCharacteristic(c)
                }
            } catch (e: Exception) { opDone(); cb.onError("Write failed: ${e.message}") }
        }
        return true
    }
}
