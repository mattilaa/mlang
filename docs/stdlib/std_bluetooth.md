# std::bluetooth

Module file: `stdlib/std/bluetooth.mla`

Bluetooth Low Energy central connectivity using CoreBluetooth on macOS and
BlueZ on Linux. Other platforms expose the same API and return an
unavailable-backend error when opening it.

The module discovers nearby BLE peripherals, connects to a selected peripheral
and discovers its GATT services and characteristics, reads and writes binary
values, and queues notifications and indications.

## Runtime setup

On macOS, enable Bluetooth and authorize the host application in Privacy &
Security settings. An application bundle using CoreBluetooth must provide an
appropriate `NSBluetoothAlwaysUsageDescription` in its Info.plist. MLang's
normal executable linker embeds this usage description for command-line tools.

On Linux, use a running BlueZ daemon, a powered BLE-capable adapter, and the
system D-Bus service. Install the system GLib/GIO runtime if needed. For example,
on Debian/Ubuntu:

```sh
sudo apt install bluez dbus libglib2.0-0t64
```

On older distributions the GLib runtime package may be called `libglib2.0-0`.
Use the operating system's Bluetooth settings or `bluetoothctl` to enable the
adapter. The module chooses a powered adapter and opens a private D-Bus
connection. It loads `libgio-2.0.so.0` at runtime, so the MLang compiler builds
without GIO development headers.

## Discovery and connection

- `bluetooth_backend_name()`, `bluetooth_last_error()`.
- `BluetoothCentral::open(timeout_ms) -> result<BluetoothCentral, str8>`.
- `scan(duration_ms)` collects a fresh device snapshot for the requested interval.
- `device_count()`, `device_id(index)`, `device_name(index)`, `device_rssi(index)`.
- `connect(index, timeout_ms)` connects and discovers all characteristics.
- `connected()`, `disconnect(timeout_ms)`, `close()`.

Device identifiers are CoreBluetooth peripheral UUIDs on macOS and BlueZ
Bluetooth addresses on Linux (which can change for privacy-enabled devices).
A device index is stable until the next scan. Linux discovery uses a LE
discovery filter and collects devices observed during that scan, excluding
cached entries with no discovery events. RSSI is reported in dBm, with 127
indicating an unavailable measurement. A central supports one connected peripheral at a
time. Scan again after disconnecting. On Linux, if the selected device is
already connected by another client, releasing the MLang session stops its
notification subscriptions and preserves the existing link. All public calls on
a central should be serialized by its owner. CoreBluetooth delegate events use
a private dispatch queue; BlueZ D-Bus signals are processed by a private worker
thread.

## GATT

The connected peripheral exposes a flat list of GATT characteristics.

- `characteristic_count()`, `service_uuid(characteristic)`,
  `characteristic_uuid(characteristic)`, `characteristic_properties(characteristic)`.
- `read(characteristic, buffer, timeout_ms)`
- `write(characteristic, buffer, with_response, timeout_ms)`
- `subscribe(characteristic, enabled, timeout_ms)`
- `poll(buffer) -> result<BluetoothNotification, str8>`
- `dropped_notifications()`

The standard property flags include read (2), write without response (4),
write with response (8), notify (16), and indicate (32). Identify the desired
characteristic by service and characteristic UUID. Characteristic indices remain
valid for the connection and are replaced on reconnect. Device and
characteristic strings are borrowed until the next BLE string lookup on this
thread.

Reads replace a reusable `std::bytes::Bytes` buffer with the binary value.
Writes consume the buffer's current length. A write with response waits for the
GATT result. A write without response checks the peripheral's current send
capacity and returns an error if the backend rejects the write. On macOS, the
backend checks the maximum write value length and no-response queue capacity.
On Linux, BlueZ validates the write size and handles the selected GATT
request or command procedure.

After subscribing, poll periodically into a reusable buffer. A notification
returns `ready=true`, its characteristic index and the length. The FIFO holds
up to 256 notifications, dropping new notifications when full and reporting
the cumulative count through `dropped_notifications()`. On a successful empty
poll, `ready=false` and the buffer is empty. Unsubscribe before explicitly
reading a characteristic so a notification cannot be mistaken for a read reply.

Use positive, finite millisecond timeouts. A timeout during connect, disconnect,
read, write-with-response or subscribe invalidates the central. Close and reopen
it before retrying so late callbacks cannot be mistaken for a later operation.
Service changes also require reopening and rediscovery.

## Example

```sh
cmake --build build --target mlang mlang_std
build/mlang examples/std_bluetooth_demo.mla -o build/std_bluetooth_demo
build/std_bluetooth_demo
build/mlang test tests/std_connectivity_tests.mla
```

The example scans and prints discovered peripherals. Device-specific services,
characteristics, payload formats and authentication depend on the peripheral.

The Linux integration test exercises USB and BlueZ with an isolated D-Bus
service and a simulated USB receiver, so it does not require peripherals:

```sh
sudo apt install build-essential pkg-config libusb-1.0-0-dev dbus python3-dbus python3-gi
/usr/bin/python3 tests/linux_connectivity_test.py
```

See [BlueZ Adapter1](https://github.com/bluez/bluez/blob/master/doc/org.bluez.Adapter.rst),
[Device1](https://github.com/bluez/bluez/blob/master/doc/org.bluez.Device.rst),
and [GattCharacteristic1](https://github.com/bluez/bluez/blob/master/doc/org.bluez.GattCharacteristic.rst)
for the Linux D-Bus API.

See [Apple Core Bluetooth](https://developer.apple.com/documentation/corebluetooth)
and [transferring data between BLE devices](https://developer.apple.com/documentation/corebluetooth/transferring-data-between-bluetooth-low-energy-devices).
