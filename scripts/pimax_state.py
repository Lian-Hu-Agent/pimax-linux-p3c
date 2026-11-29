# SPDX-License-Identifier: GPL-3.0-or-later
#
# This source code was AI generated from reverse engineering closed production software from Pimax.
# They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
# while using this code. Use at your own risk. Any issue you might have with this software should not
# be reported back to Pimax, because they do not support or endorse this software. All source code is
# licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
# licence, and the author asks to be contacted before commercial distribution - a separate commercial
# licence is available if you need written consent.
"""Read the driver's state from its shared memory region.

The driver publishes a binary snapshot into an anonymous memfd and hands the descriptor to each app over the
control socket (SCM_RIGHTS). There is no file to open and no text to parse, so this module maps the region once
and reads the newest slot, retrying if the writer was mid-update.

Layout comes from src/common/StateShm.h; the offsets below are asserted against that header by
`pimax-probe selftest`'s sibling check in tmp/offsets (see docs/ARCHITECTURE.md, "The state region").
"""

import mmap
import os
import socket
import struct

SOCKET_PATH = f"/tmp/pimax-{os.getuid()}/control.sock"

HEADER_BYTES = 1728
SEQ_OFFSET = 64
SLOTS_OFFSET = 136
STATE_BYTES = 784
SLOTS = 2

TEXT = 48
# Field offsets inside State, in declaration order.
OFF_GENERATION = 0
OFF_T = 8
FLAGS = {
    "valid": 16, "worn": 20, "awake": 24, "calib": 28, "autoipd": 32,
    "left": 36, "right": 40, "trackL": 44, "trackR": 48,
}
DOUBLES = {
    "guideX": 56, "guideY": 64,
    "gLx": 72, "gLy": 80, "gRx": 88, "gRy": 96,
    "midX": 104, "midY": 112, "midZ": 120, "eyeSep": 128, "roll": 136,
    "gaze2dX": 144, "gaze2dY": 152, "pupilL": 160, "pupilR": 168,
    "ipdMm": 176, "hz": 184,
}
INT32 = {"battHmd": 192}
UINT32 = {"battL": 196, "battR": 200, "proto": 204}
TEXTS = {
    "product": 208, "serial": 256,
    "ctrlTypeL": 304, "ctrlTypeR": 352,
    "ctrlSerialL": 400, "ctrlSerialR": 448,
    "trackerType": 496, "trackerVendor": 544, "trackerSerial": 592,
}
UINT32["ipdTune"] = 640
TEXTS_EXTRA = {"ipdTuneMessage": (644, 128)}
UINT32["ipdTuneId"] = 772
UINT32["audioAuto"] = 776

_region = None
_fd = None


def _attach():
    """Connects, asks for the region and maps it read-only. Returns False if the driver is not there."""
    global _region, _fd
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        sock.settimeout(2.0)
        sock.connect(SOCKET_PATH)
        sock.sendall(b"subscribe\n")
        if hasattr(socket, "recv_fds"):
            # (data, fds, flags, address)
            _data, fds, _flags, _addr = socket.recv_fds(sock, 1, 4096)
            fd = fds[0] if fds else -1
        else:
            fd = _recv_fd(sock)
    except OSError:
        return False
    finally:
        sock.close()
    if fd is None or fd < 0:
        return False
    try:
        region = mmap.mmap(fd, HEADER_BYTES, mmap.MAP_SHARED, mmap.PROT_READ)
    except (OSError, ValueError):
        # ValueError: the driver publishes a smaller region than this script expects, i.e. it is an older
        # driver. Refusing is correct - decoding a shorter structure would read fields that are not there.
        return False
    finally:
        import os
        os.close(fd)
    magic, version, size = struct.unpack_from("<III", region, 0)
    if magic != 0x534D5850 or version != 3 or size != HEADER_BYTES:
        region.close()
        return False
    _region = region
    return True


def _recv_fd(sock):
    fds = struct.pack("i", -1)
    msg, ancdata, _flags, _addr = sock.recvmsg(1, socket.CMSG_SPACE(4))
    for level, kind, data in ancdata:
        if level == socket.SOL_SOCKET and kind == socket.SCM_RIGHTS:
            return struct.unpack("i", data[:4])[0]
    return -1


def _read(region):
    """One seqlock read: copy a slot, then prove the sequence did not move underneath us."""
    for _ in range(64):
        seq = struct.unpack_from("<I", region, SEQ_OFFSET)[0]
        if seq & 1:
            continue
        slot = (seq >> 1) % SLOTS
        raw = region[SLOTS_OFFSET + slot * STATE_BYTES: SLOTS_OFFSET + (slot + 1) * STATE_BYTES]
        if struct.unpack_from("<I", region, SEQ_OFFSET)[0] != seq:
            continue
        if seq == 0:
            return None
        out = {"generation": struct.unpack_from("<Q", raw, OFF_GENERATION)[0],
               "t": struct.unpack_from("<d", raw, OFF_T)[0]}
        for name, off in FLAGS.items():
            out[name] = struct.unpack_from("<I", raw, off)[0]
        for name, off in DOUBLES.items():
            out[name] = struct.unpack_from("<d", raw, off)[0]
        for name, off in INT32.items():
            out[name] = struct.unpack_from("<i", raw, off)[0]
        for name, off in UINT32.items():
            out[name] = struct.unpack_from("<I", raw, off)[0]
        for name, off in TEXTS.items():
            out[name] = raw[off:off + TEXT].split(b"\0", 1)[0].decode("utf-8", "replace")
        for name, (off, length) in TEXTS_EXTRA.items():
            out[name] = raw[off:off + length].split(b"\0", 1)[0].decode("utf-8", "replace")
        return out
    return None


def read_state():
    """The newest published state as a dict, or None when the driver is not publishing."""
    global _region
    if _region is None and not _attach():
        return None
    state = _read(_region)
    if state is None:
        # The mapping outlives the driver: drop it so the next call can attach to a new one.
        _region.close()
        _region = None
    return state


if __name__ == "__main__":
    import json
    print(json.dumps(read_state(), indent=2))
