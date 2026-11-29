package com.offgridtactix.outpost

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothGattServer
import android.bluetooth.BluetoothGattServerCallback
import android.bluetooth.BluetoothGattService
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.AdvertiseCallback
import android.bluetooth.le.AdvertiseData
import android.bluetooth.le.AdvertiseSettings
import android.content.Context
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import java.util.UUID

/**
 * Wear OS linked-mode relay (0.9.5).
 *
 * The Outpost watch app has two modes; in LINKED mode it never touches
 * the radio — it connects HERE, to a small BLE GATT service hosted by
 * this phone app, and the phone executes the actions over its own radio
 * connection. Deliberately NO Play-services / Wearable APIs: the relay
 * is plain BLE so a sideloaded watch build works on any Wear OS watch.
 *
 * Wire contract (constants duplicated in the watch app):
 *   service  6f757470-7574-4f53-5400-000000000001
 *   command  6f757470-7574-4f53-5400-000000000002  (watch writes UTF-8 lines)
 *   status   6f757470-7574-4f53-5400-000000000003  (phone notifies JSON)
 *
 * Commands: ACT:CHECKIN / ACT:SOS:ARM / ACT:SOS:CANCEL / ACT:MSG:<text>
 * Status:   {"node":"...","batt":87,"nodes":5,"sos":false,"last":"n · t"}
 *
 * LIFECYCLE: owned by MainActivity — start() in onCreate, stop() in
 * onDestroy. The relay exists only while the app process runs; if the
 * process dies (or Bluetooth is off / advertise permission missing at
 * launch) the relay stays dark until the next launch. That is an
 * accepted v1 limitation, stated in the 0.9.5 release notes.
 */
@SuppressLint("MissingPermission")
class RelayService(private val ctx: Context,
                   private val onCommand: (String) -> Unit) {

    companion object {
        val SVC: UUID = UUID.fromString("6f757470-7574-4f53-5400-000000000001")
        val CHR_CMD: UUID = UUID.fromString("6f757470-7574-4f53-5400-000000000002")
        val CHR_STATUS: UUID = UUID.fromString("6f757470-7574-4f53-5400-000000000003")
        val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
    }

    private val btMgr = ctx.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
    private val mainHandler = Handler(Looper.getMainLooper())
    private var server: BluetoothGattServer? = null
    private var statusChar: BluetoothGattCharacteristic? = null
    private var central: BluetoothDevice? = null
    private var subscribed = false

    @Volatile private var lastStatus: String = "{}"
    var running = false
        private set

    private val advCb = object : AdvertiseCallback() {
        override fun onStartSuccess(settingsInEffect: AdvertiseSettings?) { running = true }
        override fun onStartFailure(errorCode: Int) { running = false }
    }

    private val serverCb = object : BluetoothGattServerCallback() {
        override fun onConnectionStateChange(device: BluetoothDevice, status: Int, newState: Int) {
            if (newState == BluetoothProfile.STATE_CONNECTED) {
                central = device
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                if (central?.address == device.address) { central = null; subscribed = false }
            }
        }

        override fun onCharacteristicWriteRequest(device: BluetoothDevice,
                requestId: Int, characteristic: BluetoothGattCharacteristic,
                preparedWrite: Boolean, responseNeeded: Boolean, offset: Int,
                value: ByteArray) {
            if (characteristic.uuid == CHR_CMD) {
                // One write may carry several lines; dispatch each.
                val text = try { String(value, Charsets.UTF_8) } catch (_: Exception) { "" }
                text.split('\n').map { it.trim() }.filter { it.isNotEmpty() }
                    .forEach { line -> mainHandler.post { onCommand(line) } }
            }
            if (responseNeeded) {
                try { server?.sendResponse(device, requestId, BluetoothGatt.GATT_SUCCESS, 0, null) }
                catch (_: Exception) {}
            }
        }

        override fun onCharacteristicReadRequest(device: BluetoothDevice,
                requestId: Int, offset: Int, characteristic: BluetoothGattCharacteristic) {
            val bytes = if (characteristic.uuid == CHR_STATUS)
                lastStatus.toByteArray(Charsets.UTF_8) else ByteArray(0)
            val slice = if (offset in 0..bytes.size) bytes.copyOfRange(offset, bytes.size)
                        else ByteArray(0)
            try { server?.sendResponse(device, requestId, BluetoothGatt.GATT_SUCCESS, offset, slice) }
            catch (_: Exception) {}
        }

        override fun onDescriptorWriteRequest(device: BluetoothDevice,
                requestId: Int, descriptor: BluetoothGattDescriptor,
                preparedWrite: Boolean, responseNeeded: Boolean, offset: Int,
                value: ByteArray) {
            if (descriptor.uuid == CCCD &&
                descriptor.characteristic.uuid == CHR_STATUS) {
                subscribed = value.isNotEmpty() &&
                    (value[0].toInt() and 0x01) != 0
                central = device
                // Spec: push once on subscription so the watch renders
                // immediately instead of waiting for the next change.
                if (subscribed) notifyNow(lastStatus)
            }
            if (responseNeeded) {
                try { server?.sendResponse(device, requestId, BluetoothGatt.GATT_SUCCESS, 0, null) }
                catch (_: Exception) {}
            }
        }
    }

    /** Open the GATT server and start advertising the relay service.
     *  Silent no-op when Bluetooth is unavailable or off — the relay is
     *  an accessory, never a startup dependency. */
    fun start() {
        val mgr = btMgr ?: return
        val adapter = mgr.adapter ?: return
        if (!adapter.isEnabled) return
        try {
            val cmd = BluetoothGattCharacteristic(CHR_CMD,
                BluetoothGattCharacteristic.PROPERTY_WRITE or
                    BluetoothGattCharacteristic.PROPERTY_WRITE_NO_RESPONSE,
                BluetoothGattCharacteristic.PERMISSION_WRITE)
            val status = BluetoothGattCharacteristic(CHR_STATUS,
                BluetoothGattCharacteristic.PROPERTY_NOTIFY or
                    BluetoothGattCharacteristic.PROPERTY_READ,
                BluetoothGattCharacteristic.PERMISSION_READ)
            status.addDescriptor(BluetoothGattDescriptor(CCCD,
                BluetoothGattDescriptor.PERMISSION_READ or
                    BluetoothGattDescriptor.PERMISSION_WRITE))
            statusChar = status
            val svc = BluetoothGattService(SVC, BluetoothGattService.SERVICE_TYPE_PRIMARY)
            svc.addCharacteristic(cmd)
            svc.addCharacteristic(status)
            server = mgr.openGattServer(ctx, serverCb) ?: return
            server?.addService(svc)
            val settings = AdvertiseSettings.Builder()
                .setAdvertiseMode(AdvertiseSettings.ADVERTISE_MODE_LOW_LATENCY)
                .setConnectable(true)
                .setTimeout(0)
                .build()
            val data = AdvertiseData.Builder()
                .setIncludeDeviceName(false)
                .addServiceUuid(ParcelUuid(SVC))
                .build()
            adapter.bluetoothLeAdvertiser?.startAdvertising(settings, data, advCb)
        } catch (_: Exception) {
            running = false
        }
    }

    fun stop() {
        running = false
        try { btMgr?.adapter?.bluetoothLeAdvertiser?.stopAdvertising(advCb) }
        catch (_: Exception) {}
        try { server?.close() } catch (_: Exception) {}
        server = null; statusChar = null; central = null; subscribed = false
    }

    /** Store + push a status JSON. Deduped: an unchanged payload never
     *  hits the air, so MainActivity can call this from every refresh
     *  point without flooding the watch. */
    @Synchronized
    fun pushStatus(json: String) {
        if (json == lastStatus) return
        lastStatus = json
        if (subscribed) notifyNow(json)
    }

    private fun notifyNow(json: String) {
        val dev = central ?: return
        val ch = statusChar ?: return
        val srv = server ?: return
        val bytes = json.toByteArray(Charsets.UTF_8)
        try {
            if (Build.VERSION.SDK_INT >= 33) {
                srv.notifyCharacteristicChanged(dev, ch, false, bytes)
            } else {
                @Suppress("DEPRECATION")
                ch.value = bytes
                @Suppress("DEPRECATION")
                srv.notifyCharacteristicChanged(dev, ch, false)
            }
        } catch (_: Exception) {}
    }
}
