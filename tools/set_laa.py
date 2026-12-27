"""Set IMAGE_DLLCHARACTERISTICS_LARGE_ADDRESS_AWARE on a 32-bit PE image.

binutils accepts -Wl,--large-address-aware for pei-i386 but the resulting
image still comes out with DllCharacteristics == 0x140 here, so the 32-bit
client keeps its 2 GB user address space and malloc() starts failing once a
level's textures pile up.  Flipping the bit after the link is one byte and
cannot break anything else.
"""
import struct
import sys

path = sys.argv[1]
data = bytearray(open(path, "rb").read())
if data[:2] != b"MZ":
    sys.exit("not a PE file: " + path)
lf = struct.unpack_from("<I", data, 0x3C)[0]
if data[lf:lf + 4] != b"PE\0\0":
    sys.exit("bad PE signature")
magic = struct.unpack_from("<H", data, lf + 0x18)[0]
if magic != 0x10B:
    print("not PE32, leaving alone (magic %04x)" % magic)
    sys.exit(0)
off = lf + 0x18 + 0x46
val = struct.unpack_from("<H", data, off)[0]
if val & 0x20:
    print("already large-address-aware")
    sys.exit(0)
struct.pack_into("<H", data, off, val | 0x20)
open(path, "wb").write(data)
print("DllCharacteristics 0x%04x -> 0x%04x (large-address-aware)" % (val, val | 0x20))
