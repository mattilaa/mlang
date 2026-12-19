# std::bluetooth

Module file: `stdlib/std/bluetooth.mla`

Bluetooth Low Energy central connectivity using macOS CoreBluetooth. Other
platforms expose the same API and return an unavailable-backend error when
opening it.

The module discovers nearby BLE peripherals, connects to a selected peripheral
and discovers its GATT services and characteristics, reads and writes binary
values, and queues notifications and indications.

Enable Bluetooth and authorize the host application in macOS Privacy &
Security settings. An application bundle using CoreBluetooth must provide an
appropriate `NSBluetoothAlwaysUsageDescription` in its Info.plist. MLang's
normal executable linker embeds this usage description for command-line tools.

## Discovery and connection

- `bluetooth_backend_name()`, `bluetooth_last_error()`.
- `BluetoothCentral::open(timeout_ms) -> result<BluetoothCentral, str8>`.
- `scan(duration_ms)` collects a fresh device snapshot for the requested interval.
- `device_count()`, `device_id(index)`, `device_name(index)`, `device_rssi(index)`.
- `connect(index, timeout_ms)` connects and discovers all characteristics.
- `connected()`, `disconnect(timeout_ms)`, `close()`.

Device identifiers are CoreBluetooth peripheral UUIDs. A device index is
stable until the next scan. A central supports one connected peripheral at a
time. Scan again after disconnecting. All public calls on a central should be
serialized by its owner. CoreBluetooth delegate events are processed on a
private dispatch queue.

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
capacity and returns an error when the queue is full. A write exceeding the
peripheral's maximum write value length returns an error.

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

See [Apple Core Bluetooth](https://developer.apple.com/documentation/corebluetooth)
and [transferring data between BLE devices](https://developer.apple.com/documentation/corebluetooth/transferring-data-between-bluetooth-low-energy-devices).
