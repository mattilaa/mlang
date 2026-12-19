#!/usr/bin/env python3
"""Exercise the native Linux connectivity backend with a private mock BlueZ bus.

Test dependencies (Debian/Ubuntu): cc, libusb-1.0-0-dev, dbus, python3-dbus,
python3-gi, and GLib/GIO. No Bluetooth or USB peripherals are needed.
"""

import ctypes as C
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import time

ADAPTER = "/org/bluez/hci0"
DEVICE = ADAPTER + "/dev_11_22_33_44_55_66"
CACHED_DEVICE = ADAPTER + "/dev_22_33_44_55_66_77"
SERVICE = DEVICE + "/service0010"
CHARACTERISTIC = SERVICE + "/char0011"
OTHER_SERVICE = CACHED_DEVICE + "/service0010"
OTHER_CHARACTERISTIC = OTHER_SERVICE + "/char0011"
PROPERTIES = "org.freedesktop.DBus.Properties"
OBJECT_MANAGER = "org.freedesktop.DBus.ObjectManager"
ADAPTER_IFACE = "org.bluez.Adapter1"
DEVICE_IFACE = "org.bluez.Device1"
SERVICE_IFACE = "org.bluez.GattService1"
CHAR_IFACE = "org.bluez.GattCharacteristic1"
UUID_SERVICE = "0000180f-0000-1000-8000-00805f9b34fb"
UUID_CHAR = "00002a19-0000-1000-8000-00805f9b34fb"


def fake_bluez():
    import dbus
    import dbus.service
    from dbus.mainloop.glib import DBusGMainLoop
    from gi.repository import GLib

    DBusGMainLoop(set_as_default=True)
    bus = dbus.bus.BusConnection(os.environ["DBUS_SYSTEM_BUS_ADDRESS"])
    name = dbus.service.BusName("org.bluez", bus=bus)

    class Object(dbus.service.Object):
        def __init__(self, path, iface, properties):
            super().__init__(name, path)
            self.path = dbus.ObjectPath(path)
            self.iface = iface
            self.properties = properties

        @dbus.service.method(PROPERTIES, in_signature="s", out_signature="a{sv}")
        def GetAll(self, interface):
            assert interface == self.iface
            return self.properties

        @dbus.service.signal(PROPERTIES, signature="sa{sv}as")
        def PropertiesChanged(self, interface, changed, invalidated):
            pass

        def update(self, **changed):
            self.properties.update(changed)
            self.PropertiesChanged(self.iface, changed, [])

    class Adapter(Object):
        def __init__(self):
            super().__init__(ADAPTER, ADAPTER_IFACE, {"Powered": dbus.Boolean(True)})
            self.filtered = False
            self.scanning = False

        @dbus.service.method(ADAPTER_IFACE, in_signature="a{sv}", out_signature="")
        def SetDiscoveryFilter(self, options):
            if options:
                assert options["Transport"] == "le"
                self.filtered = True
            else:
                self.filtered = False

        @dbus.service.method(ADAPTER_IFACE, in_signature="", out_signature="")
        def StartDiscovery(self):
            assert self.filtered
            self.scanning = True
            device.update(RSSI=dbus.Int16(-42))

        @dbus.service.method(ADAPTER_IFACE, in_signature="", out_signature="")
        def StopDiscovery(self):
            assert self.scanning
            self.scanning = False

    class Device(Object):
        def __init__(self):
            super().__init__(DEVICE, DEVICE_IFACE, {
                "Adapter": dbus.ObjectPath(ADAPTER), "Address": dbus.String("11:22:33:44:55:66"),
                "Name": dbus.String("Test BLE sensor"), "RSSI": dbus.Int16(-42),
                "Connected": dbus.Boolean(False), "ServicesResolved": dbus.Boolean(False),
            })

        @dbus.service.method(DEVICE_IFACE, in_signature="", out_signature="")
        def Connect(self):
            assert not self.properties["Connected"]
            self.update(Connected=dbus.Boolean(True))

            def resolved():
                if self.properties["Connected"]:
                    self.update(ServicesResolved=dbus.Boolean(True))
                return False

            GLib.timeout_add(60, resolved)

        @dbus.service.method(DEVICE_IFACE, in_signature="", out_signature="")
        def Disconnect(self):
            self.update(Connected=dbus.Boolean(False), ServicesResolved=dbus.Boolean(False))

    class Characteristic(Object):
        def __init__(self, device):
            super().__init__(CHARACTERISTIC, CHAR_IFACE, {
                "Service": dbus.ObjectPath(SERVICE), "UUID": dbus.String(UUID_CHAR),
                "Flags": dbus.Array(
                    ["read", "write", "write-without-response", "notify", "indicate"], signature="s"
                ),
                "Notifying": dbus.Boolean(False),
            })
            self.device = device
            self.delay_read = False

        @dbus.service.method(
            CHAR_IFACE, in_signature="a{sv}", out_signature="ay",
            async_callbacks=("success", "failure")
        )
        def ReadValue(self, options, success, failure):
            assert not options
            assert self.device.properties["Connected"]

            def reply():
                value = dbus.ByteArray(b"\x00\xff\x42")
                self.update(Value=value)
                success(value)
                return False

            if self.delay_read:
                GLib.timeout_add(250, reply)
            else:
                reply()

        @dbus.service.method(CHAR_IFACE, in_signature="aya{sv}", out_signature="", byte_arrays=True)
        def WriteValue(self, value, options):
            assert options["type"] in ("request", "command")
            if bytes(value) == b"delay":
                self.delay_read = True
            else:
                assert bytes(value) == b"\x00\xff\x42"

        @dbus.service.method(CHAR_IFACE, in_signature="", out_signature="")
        def StartNotify(self):
            self.update(Notifying=dbus.Boolean(True))
            for index in range(300):
                # Include an embedded zero and a byte above 127.
                self.update(Value=dbus.ByteArray(bytes((index % 256, 255))))

        @dbus.service.method(CHAR_IFACE, in_signature="", out_signature="")
        def StopNotify(self):
            self.update(Notifying=dbus.Boolean(False))

    device = Device()
    adapter = Adapter()
    cached_device = Object(CACHED_DEVICE, DEVICE_IFACE, {
        "Adapter": dbus.ObjectPath(ADAPTER), "Address": dbus.String("22:33:44:55:66:77"),
        "Name": dbus.String("Cached device"), "RSSI": dbus.Int16(-65),
        "Connected": dbus.Boolean(False),
        "ServicesResolved": dbus.Boolean(False),
    })
    service = Object(SERVICE, SERVICE_IFACE, {
        "UUID": dbus.String(UUID_SERVICE), "Device": dbus.ObjectPath(DEVICE),
        "Primary": dbus.Boolean(True),
    })
    characteristic = Characteristic(device)
    other_service = Object(OTHER_SERVICE, SERVICE_IFACE, {
        "UUID": dbus.String(UUID_SERVICE), "Device": dbus.ObjectPath(CACHED_DEVICE),
    })
    other_characteristic = Object(OTHER_CHARACTERISTIC, CHAR_IFACE, {
        "UUID": dbus.String(UUID_CHAR), "Service": dbus.ObjectPath(OTHER_SERVICE),
        "Flags": dbus.Array(["read"], signature="s"),
    })

    class Manager(dbus.service.Object):
        @dbus.service.method(OBJECT_MANAGER, in_signature="", out_signature="a{oa{sa{sv}}}")
        def GetManagedObjects(self):
            objects = [adapter, device, cached_device, other_service, other_characteristic]
            if device.properties["ServicesResolved"]:
                objects.extend([service, characteristic])
            return {obj.path: {obj.iface: obj.properties} for obj in objects}

    manager = Manager(name, "/")
    print("READY", flush=True)
    GLib.MainLoop().run()
    return manager


I64 = C.c_int64
I32 = C.c_int32
STR = C.c_char_p


class Native:
    def __init__(self, filename):
        self.lib = C.CDLL(str(filename))

    def bind(self, module, name, result, *arguments):
        function = getattr(self.lib, f"__mlang_std_{module}_{name}")
        function.restype = result
        function.argtypes = arguments
        return function


def test_usb(native, mocked=False):
    usb = lambda name, result, *args: native.bind("usb", name, result, *args)
    byte = lambda name, result, *args: native.bind("bytes", name, result, *args)
    error = usb("last_error", STR)
    scan = usb("scan", I64)
    count = usb("device_count", I64, I64)
    info = usb("device_field", I32, I64, I64, I32)
    open_device = usb("open", I64, I64, I64)
    list_close = usb("list_close", I32, I64)
    close_device = usb("close", I32, I64)
    assert usb("backend_name", STR)() == b"libusb"
    devices = scan()
    if not devices and not mocked:
        assert error()
        print(f"Linux USB bus unavailable: {error().decode(errors='replace')}")
        return
    assert devices, error()
    assert count(devices) >= 0
    assert info(devices, -1, 0) < 0

    if not mocked:
        print(f"Linux libusb found {count(devices)} devices")
        assert list_close(devices) == 0
        return

    assert count(devices) == 1
    assert info(devices, 0, 0) == 0x0BDA
    assert info(devices, 0, 1) == 0x2838
    device = open_device(devices, 0)
    assert device, error()
    assert list_close(devices) == 0
    assert usb("string", STR, I64, I32)(device, 2) == b"00000433"
    assert usb("interface", I32, I64, I32, I32, I32)(device, 0, 0, 0) == 0
    buffer = byte("new", I64, I64)(1)
    transfer = usb("transfer", I64, I64, I32, I64, I64, I64, I32, I32)
    get = byte("get", I32, I64, I64)
    length = byte("len", I64, I64)
    assert transfer(device, 0x81, buffer, 1024, 20, 1, 0) == 3, error()
    assert usb("last_status", I32)() == -7
    assert length(buffer) == 3 and [get(buffer, i) for i in range(3)] == [0, 255, 42]
    assert transfer(device, 1, buffer, 3, 20, 0, 0) == 3
    assert transfer(device, 0x81, buffer, 1024, 20, 1, 1) == 3
    control = usb("control", I64, I64, I32, I32, I32, I32, I64, I64, I64, I32)
    assert control(device, 0x80, 6, 256, 0, buffer, 8, 20, 1) == 2
    assert [get(buffer, i) for i in range(length(buffer))] == [16, 32]
    assert control(device, 0, 9, 1, 0, buffer, 2, 20, 0) == 2
    assert byte("free", I32, I64)(buffer) == 0
    assert close_device(device) == 0
    print("Linux libusb mock: binary transfers, partial timeout and device lifetime passed")


def test_bluez(native, start_service):
    ble = lambda name, result, *args: native.bind("bluetooth", name, result, *args)
    byte = lambda name, result, *args: native.bind("bytes", name, result, *args)
    error = ble("last_error", STR)
    open_central = ble("open", I64, I64)
    close = ble("close", I32, I64)
    scan = ble("scan", I32, I64, I64)
    count = ble("device_count", I64, I64)
    connect = ble("connect", I32, I64, I64, I64)
    disconnect = ble("disconnect", I32, I64, I64)
    connected = ble("connected", I32, I64)
    read = ble("read", I64, I64, I64, I64, I64)
    write = ble("write", I64, I64, I64, I64, I32, I64)
    subscribe = ble("subscribe", I32, I64, I64, I32, I64)
    poll = ble("poll", I64, I64, I64)
    dropped = ble("dropped_notifications", I64, I64)
    char_count = ble("characteristic_count", I64, I64)
    assert ble("backend_name", STR)() == b"bluez-ble"
    assert open_central(0) == 0 and error()
    assert open_central(1000) == 0 and error()  # No BlueZ daemon yet.
    start_service()

    central = open_central(2000)
    assert central, error()
    assert scan(central, 50) == 0, error()
    assert count(central) == 1
    assert ble("device_string", STR, I64, I64, I32)(central, 0, 0) == b"11:22:33:44:55:66"
    assert ble("device_rssi", I32, I64, I64)(central, 0) == -42
    assert connect(central, 0, 2000) == 0, error()
    assert connected(central) == 1 and char_count(central) == 1
    assert ble("characteristic_string", STR, I64, I64, I32)(central, 0, 0) == UUID_SERVICE.encode()
    assert ble("characteristic_string", STR, I64, I64, I32)(central, 0, 1) == UUID_CHAR.encode()
    assert ble("characteristic_properties", I64, I64, I64)(central, 0) == 62

    buffer = byte("new", I64, I64)(1)
    assert buffer
    length = byte("len", I64, I64)
    get = byte("get", I32, I64, I64)
    append = byte("append_byte", I32, I64, I32)
    clear = byte("clear", I32, I64)
    assert read(central, 0, buffer, 1000) == 3, error()
    assert [get(buffer, i) for i in range(length(buffer))] == [0, 255, 66]
    assert write(central, 0, buffer, 1, 1000) == 3, error()
    assert write(central, 0, buffer, 0, 1000) == 3, error()

    assert subscribe(central, 0, 1, 1000) == 0, error()
    assert read(central, 0, buffer, 100) < 0
    end = time.monotonic() + 3
    while dropped(central) < 44 and time.monotonic() < end:
        time.sleep(0.01)
    assert dropped(central) == 44, dropped(central)
    for index in range(256):
        assert poll(central, buffer) == 0, error()
        assert length(buffer) == 2 and get(buffer, 0) == index and get(buffer, 1) == 255
    assert poll(central, buffer) == -1 and length(buffer) == 0
    assert subscribe(central, 0, 0, 1000) == 0, error()

    shared = open_central(2000)
    assert shared and scan(shared, 50) == 0, error()
    assert connect(shared, 0, 2000) == 0, error()
    assert disconnect(shared, 1000) == 0 and close(shared) == 0
    assert connected(central) == 1

    assert disconnect(central, 1000) == 0, error()
    assert connected(central) == 0
    assert connect(central, 0, 2000) == 0, error()
    assert clear(buffer) == 0
    for value in b"delay":
        assert append(buffer, value) == 0
    assert write(central, 0, buffer, 1, 1000) == 5
    assert read(central, 0, buffer, 30) < 0, "delayed read should time out"
    assert connected(central) == 0
    assert read(central, 0, buffer, 1000) < 0, "timed-out central must be invalidated"
    assert byte("free", I32, I64)(buffer) == 0
    assert close(central) == 0, error()
    print("Linux BlueZ mock: discovery, GATT, binary I/O, bounded notifications, shared link and timeout passed")


def run():
    if not sys.platform.startswith("linux"):
        raise SystemExit("This integration test requires Linux")
    root = Path(__file__).resolve().parents[1]
    src = root / "stdlib/src"
    cc = shlex.split(os.environ.get("CC", "cc"))

    with tempfile.TemporaryDirectory(prefix="mlang-connectivity-") as directory:
        tmp = Path(directory)
        native = tmp / "libconnectivity.so"
        subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-Werror", "-fPIC", "-shared",
            str(src / "std_bluetooth.c"), str(src / "std_usb.c"), str(src / "std_bytes.c"),
            "-pthread", "-ldl", "-o", str(native)], check=True)
        test_usb(Native(native))
        mock = tmp / "libusb-1.0.so.0"
        flags = shlex.split(subprocess.check_output(
            ["pkg-config", "--cflags", "libusb-1.0"], text=True))
        subprocess.run(cc + ["-shared", "-fPIC", *flags,
            str(root / "tests/fixtures/libusb_mock.c"), "-o", str(mock)], check=True)
        env = dict(os.environ, LD_LIBRARY_PATH=str(tmp))
        subprocess.run([sys.executable, __file__, "--usb-mock", str(native)], env=env, check=True)

        bus = subprocess.Popen(
            ["dbus-daemon", "--session", "--nofork", "--print-address=1"],
            stdout=subprocess.PIPE, text=True
        )
        service = None
        try:
            address = bus.stdout.readline().strip()
            assert address, "private D-Bus daemon did not provide an address"
            os.environ["DBUS_SYSTEM_BUS_ADDRESS"] = address

            def start_service():
                nonlocal service
                service = subprocess.Popen([sys.executable, __file__, "--fake-bluez"],
                    stdout=subprocess.PIPE, text=True)
                assert service.stdout.readline().strip() == "READY", "mock BlueZ failed to start"

            test_bluez(Native(native), start_service)
        finally:
            if service:
                service.terminate()
                service.wait(timeout=5)
            bus.terminate()
            bus.wait(timeout=5)


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--fake-bluez":
        fake_bluez()
    elif len(sys.argv) > 1 and sys.argv[1] == "--usb-mock":
        test_usb(Native(sys.argv[2]), mocked=True)
    else:
        run()
