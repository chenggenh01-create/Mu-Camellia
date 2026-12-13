"""Collect the Camellia firmware report through standard USB string descriptors."""

import argparse
import ctypes
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import time
import uuid
import zlib


SERIAL = "camellia00000001"
DEVICE_ID = "USB\\VID_1209&PID_0001\\" + SERIAL
HUB_GUID = uuid.UUID("f18a0e88-c30c-11d0-8815-00a0c906bed8")
REPORT_GUID = uuid.UUID("8240bea1-2c88-4b86-af45-610d4f95b831")
VID_PID = (0x1209, 0x0001)
PAGE = 100
LIMIT = 16384
REPORT_END = b"REPORT COMPLETE"
META = re.compile(rb"CAMELLIA-USB/1 ([0-9]{1,5}) ([0-9]{1,3}) ([0-9a-fA-F]{8})")


class Unavailable(Exception):
    """Target absent, connection changed, or report not ready."""


class SetupPacket(ctypes.LittleEndianStructure):
    """WINUSB_SETUP_PACKET, passed by value to WinUsb_ControlTransfer."""
    _pack_ = 1
    _fields_ = [("request_type", ctypes.c_uint8), ("request", ctypes.c_uint8),
                ("value", ctypes.c_uint16), ("index", ctypes.c_uint16),
                ("length", ctypes.c_uint16)]


def collect(read_string):
    metadata = read_string(4)
    m = META.fullmatch(metadata)
    if not m:
        raise Unavailable("metadata missing or unrecognized")
    length, pages = int(m[1]), int(m[2])
    if not 0 < length <= LIMIT or pages != (length + PAGE - 1) // PAGE:
        raise Unavailable("inconsistent report length or page count")

    report = bytearray()
    for i in range(pages):
        page = read_string(16 + i)
        if len(page) != min(PAGE, length - len(report)):
            raise Unavailable(f"incomplete report page {i}")
        report.extend(page)
    if read_string(4) != metadata:
        raise Unavailable("report changed while reading")
    if zlib.crc32(report) != int(m[3], 16):
        raise Unavailable("report CRC32 mismatch")
    if not report.isascii() or any(c < 32 and c not in (9, 10, 13) for c in report):
        raise Unavailable("invalid report text")
    if not report.splitlines() or report.splitlines()[-1] != REPORT_END:
        raise Unavailable("missing final REPORT COMPLETE line")
    return bytes(report)


def atomic_save(path, data):
    temp = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=path.name + ".", delete=False) as f:
            temp = Path(f.name)
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(temp, path)
    finally:
        if temp is not None:
            temp.unlink(missing_ok=True)


class WindowsUsb:
    """Resolve a single present PnP instance. No bus or hub-port scan."""

    def __init__(self):
        from ctypes import wintypes as w
        self.w = w
        self.cfg = ctypes.WinDLL("cfgmgr32", use_last_error=True)
        self.kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        pd = ctypes.POINTER(w.DWORD)
        specs = (
            (self.cfg, "CM_Locate_DevNodeW", w.ULONG, [pd, w.LPWSTR, w.ULONG]),
            (self.cfg, "CM_Get_Parent", w.ULONG, [pd, w.DWORD, w.ULONG]),
            (self.cfg, "CM_Get_Device_IDW", w.ULONG, [w.DWORD, w.LPWSTR, w.ULONG, w.ULONG]),
            (self.cfg, "CM_Get_DevNode_Registry_PropertyW", w.ULONG,
             [w.DWORD, w.ULONG, pd, w.LPVOID, pd, w.ULONG]),
            (self.cfg, "CM_Get_Device_Interface_List_SizeW", w.ULONG,
             [pd, w.LPVOID, w.LPCWSTR, w.ULONG]),
            (self.cfg, "CM_Get_Device_Interface_ListW", w.ULONG,
             [w.LPVOID, w.LPCWSTR, w.LPWSTR, w.ULONG, w.ULONG]),
            (self.kernel, "CreateFileW", w.HANDLE,
             [w.LPCWSTR, w.DWORD, w.DWORD, w.LPVOID, w.DWORD, w.DWORD, w.HANDLE]),
            (self.kernel, "DeviceIoControl", w.BOOL,
             [w.HANDLE, w.DWORD, w.LPVOID, w.DWORD, w.LPVOID, w.DWORD, pd, w.LPVOID]),
            (self.kernel, "CloseHandle", w.BOOL, [w.HANDLE]),
        )
        for dll, name, result, args in specs:
            fn = getattr(dll, name)
            fn.restype = result
            fn.argtypes = args
        self.handle = None
        self.winusb_handle = None

    @staticmethod
    def check(code, name):
        if code:
            raise Unavailable(f"{name}: CONFIGRET 0x{code:X}")

    def device_id(self, node):
        buf = ctypes.create_unicode_buffer(256)
        self.check(self.cfg.CM_Get_Device_IDW(node, buf, len(buf), 0), "device ID")
        return buf.value

    def property(self, node, key):
        # CM_DRP_ADDRESS and CM_DRP_DRIVER refer to the target, not its siblings.
        data = ctypes.create_string_buffer(1024)
        n = self.w.DWORD(len(data))
        kind = self.w.DWORD()
        code = self.cfg.CM_Get_DevNode_Registry_PropertyW(
            node, key, ctypes.byref(kind), data, ctypes.byref(n), 0)
        if key == 0x0A and code == 0x25:  # CR_NO_SUCH_VALUE: driverless device
            return None
        self.check(code, "target PnP property")
        if key == 0x1D and kind.value == 4 and n.value == 4:
            return struct.unpack("<I", data.raw[:4])[0]
        if key == 0x0A and kind.value == 1 and 2 <= n.value <= len(data):
            return data.raw[:n.value].decode("utf-16-le").rstrip("\0").casefold() or None
        raise Unavailable("unexpected target PnP property type")

    def locate(self):
        target, parent = self.w.DWORD(), self.w.DWORD()
        self.check(self.cfg.CM_Locate_DevNodeW(ctypes.byref(target), DEVICE_ID, 0),
                   "target not present")
        if self.device_id(target).casefold() != DEVICE_ID.casefold():
            raise Unavailable("target instance ID changed")
        self.check(self.cfg.CM_Get_Parent(ctypes.byref(parent), target, 0), "target parent")
        parent_id = self.device_id(parent)
        port = self.property(target, 0x1D)
        if not 1 <= port <= 255:
            raise Unavailable("target USB port unavailable")
        return target.value, parent.value, parent_id, port, self.property(target, 0x0A)

    def interface_paths(self, instance_id, interface_guid):
        guid = (ctypes.c_ubyte * 16).from_buffer_copy(interface_guid.bytes_le)
        count = self.w.DWORD()
        # Flags=0 requests present interfaces. Always supply the exact devnode
        # ID; the interface path is opaque and must not be constructed by hand.
        self.check(self.cfg.CM_Get_Device_Interface_List_SizeW(
            ctypes.byref(count), guid, instance_id, 0), "interface list size")
        if not 1 <= count.value <= 32768:
            raise Unavailable("invalid Windows interface list size")
        buf = ctypes.create_unicode_buffer(count.value)
        self.check(self.cfg.CM_Get_Device_Interface_ListW(
            guid, instance_id, buf, len(buf), 0), "present device interfaces")
        return [path for path in buf[:].split("\0") if path]

    def ioctl(self, function, request, size):
        buf = ctypes.create_string_buffer(size)
        ctypes.memmove(buf, request, len(request))
        used = self.w.DWORD()
        # All three hub IOCTLs are METHOD_BUFFERED with FILE_ANY_ACCESS.
        code = (0x22 << 16) | (function << 2)
        if not self.kernel.DeviceIoControl(self.handle, code, buf, size, buf, size,
                                           ctypes.byref(used), None):
            raise ctypes.WinError(ctypes.get_last_error())
        return buf.raw[:used.value]

    def connection(self):
        if self.locate() != self.target:
            raise Unavailable("target moved or disconnected")
        port = self.target[3]
        req = struct.pack("<I", port)
        # Windows SDK usbioctl.h: this structure is packed to one byte.
        c = self.ioctl(274, req, 4096)  # cached enumeration, no USB setup packet
        if (len(c) < 35 or c[:4] != req or c[4:6] != b"\x12\x01" or
                struct.unpack_from("<HH", c, 12) != VID_PID or c[24] != 0 or
                struct.unpack_from("<I", c, 31)[0] != 1 or c[20] == 0):
            raise Unavailable("hub connection no longer matches target")
        driver_key = self.target[4]
        if driver_key:
            k = self.ioctl(264, req, 4096)
            if len(k) < 10:
                raise Unavailable("missing hub driver key")
            port_out, actual = struct.unpack_from("<II", k)
            if (port_out != port or not 10 <= actual <= len(k) or
                    k[8:actual].decode("utf-16-le").rstrip("\0").casefold() != driver_key):
                raise Unavailable("hub and PnP target disagree")
        return c[4:22], struct.unpack_from("<H", c, 25)[0]

    def open_file(self, path, access, flags):
        self.handle = self.kernel.CreateFileW(path, access, 3, None, 3, flags, None)
        if self.handle == ctypes.c_void_p(-1).value:
            self.handle = None
            raise ctypes.WinError(ctypes.get_last_error())

    def open_winusb(self, path):
        w = self.w
        self.winusb = ctypes.WinDLL("winusb", use_last_error=True)
        for name, args in (
                ("WinUsb_Initialize", [w.HANDLE, ctypes.POINTER(w.HANDLE)]),
                ("WinUsb_ControlTransfer", [w.HANDLE, SetupPacket, w.LPVOID, w.ULONG,
                                            ctypes.POINTER(w.ULONG), w.LPVOID]),
                ("WinUsb_Free", [w.HANDLE])):
            fn = getattr(self.winusb, name)
            fn.argtypes = args
            fn.restype = w.BOOL
        self.report_path = path
        # WinUsb_Initialize requires FILE_FLAG_OVERLAPPED and read/write access.
        self.open_file(path, 0xC0000000, 0x40000000)
        handle = w.HANDLE()
        if not self.winusb.WinUsb_Initialize(self.handle, ctypes.byref(handle)):
            raise ctypes.WinError(ctypes.get_last_error())
        self.winusb_handle = handle

    def check_winusb_target(self):
        if self.locate() != self.target:
            raise Unavailable("WinUSB target moved or disconnected")
        paths = self.interface_paths(DEVICE_ID, REPORT_GUID)
        if len(paths) != 1 or paths[0].casefold() != self.report_path.casefold():
            raise Unavailable("WinUSB target interface changed")

    def winusb_descriptor(self, value, lang, size):
        self.check_winusb_target()
        # A device-recipient standard GET_DESCRIPTOR on this open PDO reaches
        # the firmware without asking the parent hub for its enumeration cache.
        setup = SetupPacket(0x80, 6, value, lang, size)
        buf = ctypes.create_string_buffer(size)
        used = self.w.ULONG()
        if not self.winusb.WinUsb_ControlTransfer(self.winusb_handle, setup, buf, size,
                                                  ctypes.byref(used), None):
            raise ctypes.WinError(ctypes.get_last_error())
        if used.value > size:
            raise Unavailable("invalid WinUSB response length")
        self.check_winusb_target()
        return buf.raw[:used.value]

    def open(self):
        self.target = self.locate()
        paths = self.interface_paths(DEVICE_ID, REPORT_GUID)
        if len(paths) > 1:
            raise Unavailable("multiple Camellia report interfaces on target instance")
        if paths:
            self.open_winusb(paths[0])
            device = self.winusb_descriptor(0x0100, 0, 18)
            if (len(device) != 18 or device[:2] != b"\x12\x01" or
                    struct.unpack_from("<HH", device, 8) != VID_PID or device[16] == 0):
                raise Unavailable("WinUSB device descriptor differs from the target")
        else:
            hubs = self.interface_paths(self.target[2], HUB_GUID)
            if len(hubs) != 1:
                raise Unavailable("no unique hub interface on the target parent")
            self.open_file(hubs[0], 0, 0)
            self.identity = self.connection()
            device = self.identity[0]
        self.serial_index = device[16]
        self.check_serial()

    def check_serial(self):
        if self.read_string(self.serial_index) != SERIAL.encode("ascii"):
            raise Unavailable("serial descriptor differs from the target")

    def close(self):
        if self.winusb_handle is not None:
            self.winusb.WinUsb_Free(self.winusb_handle)
            self.winusb_handle = None
        if self.handle is not None:
            self.kernel.CloseHandle(self.handle)
            self.handle = None

    def read_string(self, index):
        if self.winusb_handle is not None:
            raw = self.winusb_descriptor(0x0300 | index, 0x0409, 255)
        else:
            if self.connection() != self.identity:
                raise Unavailable("USB enumeration changed")
            request = struct.pack("<IBBHHH", self.target[3], 0x80, 6, 0x0300 | index, 0x0409, 255)
            raw = self.ioctl(260, request, len(request) + 255)[len(request):]
            if self.connection() != self.identity:
                raise Unavailable("target changed during USB request")
        if len(raw) < 2 or raw[1] != 3 or raw[0] != len(raw) or len(raw) % 2:
            raise Unavailable("invalid USB string descriptor")
        return raw[2:].decode("utf-16-le").encode("ascii")


def worker(locate_only):
    usb = WindowsUsb()
    try:
        if locate_only:
            ident = usb.locate()
            print(f"{DEVICE_ID} on parent {ident[2]}, port {ident[3]}")
        else:
            usb.open()
            report = collect(usb.read_string)
            usb.check_serial()
            sys.stdout.buffer.write(report)
        return 0
    except (OSError, UnicodeError, Unavailable) as exc:
        print(str(exc), file=sys.stderr)
        return 1
    finally:
        usb.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path(__file__).with_name("camellia-usb-report.txt"))
    parser.add_argument("--timeout", type=float, default=60, help="total wait in seconds (default 60)")
    parser.add_argument("--locate-only", action="store_true", help="check the exact Windows PnP ID only")
    parser.add_argument("--worker", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("this collector requires Windows")
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be positive and finite")
    if args.worker or args.locate_only:
        return worker(args.locate_only)

    deadline = time.monotonic() + args.timeout
    error = "target unavailable"
    while (remaining := deadline - time.monotonic()) > 0:
        try:
            # A vanished device can leave a synchronous Windows USB request
            # blocked. Each attempt owns its handles and reads all pages afresh.
            proc = subprocess.run([sys.executable, "-X", "utf8", __file__, "--worker"], capture_output=True,
                                  timeout=min(remaining, 40), check=False)
            if proc.returncode == 0:
                atomic_save(args.out, proc.stdout)
                print(f"{args.out} ({len(proc.stdout)} bytes)")
                return 0
            error = proc.stderr.decode(errors="replace").strip()
        except subprocess.TimeoutExpired:
            error = "USB snapshot timed out"
        time.sleep(min(0.75, max(0, deadline - time.monotonic())))
    print(f"No complete report from {SERIAL}: {error}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
