# std::usb

Module file: `stdlib/std/usb.mla`

The USB module provides direct binary access to USB devices through the libusb
1.0 runtime. It loads the shared library when scanning and reports an error if
the library or USB bus is unavailable.

- macOS: `brew install libusb`.
- Linux: install the libusb 1.0 runtime (Debian/Ubuntu: `sudo apt install
  libusb-1.0-0`) and configure appropriate user permissions, such as a udev rule
  for the specific USB vendor and product ID. The backend loads
  `libusb-1.0.so.0` or `libusb-1.0.so` at runtime.
- Windows: make the matching-architecture `libusb-1.0.dll` available in an
  executable or system DLL search directory and use a supported USB driver.

## Discovery

```mla
mod std::usb;
use std::usb::UsbDeviceList;
use std::usb::UsbDeviceInfo;

let scanned: result<UsbDeviceList, str8> = UsbDeviceList::scan();
if scanned.is_ok() {
    let devices: UsbDeviceList = scanned.unwrap();
    var index: i64 = 0;
    while index < devices.count() {
        let info: result<UsbDeviceInfo, str8> = devices.info(index);
        if info.is_ok() {
            let device: UsbDeviceInfo = info.unwrap();
            println!("{}: VID={} PID={}", index, device.vendor_id, device.product_id);
        }
        index += 1;
    }
    devices.close();
}
```

- `usb_backend_name()`, `usb_last_error()`.
- `UsbDeviceList::scan() -> result<UsbDeviceList, str8>`.
- `count()`, `info(index) -> result<UsbDeviceInfo, str8>`, `open(index) -> result<UsbDevice, str8>`, `close()`.
- `UsbDeviceInfo` contains vendor and product IDs, bus, address, device class,
  and libusb speed code (0 unknown, 1 low, 2 full, 3 high, 4 super, 5 super-plus).

Indices identify the devices in the snapshot. An open connection has an
independent lifetime and remains valid after its snapshot closes.

## Device access

An open `UsbDevice` provides `manufacturer()`, `product_name()`, and
`serial_number()`. Their strings are borrowed until the next USB string
lookup on the calling thread. An absent descriptor returns an empty string.

Configure and claim the interface required by the device protocol. The API
includes `configuration()`, `set_configuration(configuration)`,
`claim_interface(interface_number)`, `release_interface(interface_number)`,
`set_alternate_setting(interface_number, alternate)`, `clear_halt(endpoint)`,
and `set_auto_detach(enabled)`. Automatic kernel-driver detachment is opt-in
and available on Linux. For a device such as RTL-SDR that is claimed by a
Linux kernel driver, explicitly enable `set_auto_detach(true)` before
claiming the required interface when appropriate. libusb reattaches the driver
when the interface is released.

## Binary transfers

The `std::bytes::Bytes` buffer stores unsigned bytes and can be reserved and used
repeatedly without allocation when large enough.

- `bulk_read(endpoint, buffer, max_bytes, timeout_ms)`
- `bulk_write(endpoint, buffer, timeout_ms)`
- `interrupt_read(endpoint, buffer, max_bytes, timeout_ms)`
- `interrupt_write(endpoint, buffer, timeout_ms)`
- `control_read(request_type, request, value, index, buffer, max_bytes, timeout_ms)`
- `control_write(request_type, request, value, index, buffer, timeout_ms)`

Use an IN endpoint with bit 7 set for reads, and an OUT endpoint for writes.
Endpoint transfers return `result<UsbTransfer, str8>`; inspect
`transferred` and `timed_out` because both reads and writes can partially
complete before timing out. Reads replace the buffer with the received bytes.
On an endpoint I/O error the receive buffer is cleared. Control transfers return
the byte count or an error. Timeout 0 is unlimited; a finite timeout is useful
for a realtime acquisition loop.

Close connections and buffers after use. Closing a connection releases any
interfaces that are still claimed. Calls on one handle should be serialized by the owner. Never copy a handle and close
it twice.

The RTL-SDR RTL2832U/R820T receiver still requires its tuner-specific control and
sample configuration protocol. This module supplies general USB transport.

## Example and reference

```sh
cmake --build build --target mlang mlang_std
build/mlang examples/std_usb_demo.mla -o build/std_usb_demo
build/std_usb_demo
build/mlang test tests/std_connectivity_tests.mla
```

See the [libusb device handling reference](https://libusb.sourceforge.io/api-1.0/group__libusb__dev.html)
and [synchronous device I/O reference](https://libusb.sourceforge.io/api-1.0/group__libusb__syncio.html).
