#!/usr/bin/env python3
"""Insert an LC_LOAD_DYLIB load command into an arm64 Mach-O thin binary.
Requires free zero padding after the existing load commands (before first section).
Usage: add_load_dylib.py <macho> <dylib_install_name>
"""
import struct, sys, os, shutil

def main():
    path, dylib = sys.argv[1], sys.argv[2]
    data = bytearray(open(path, 'rb').read())
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved = struct.unpack_from('<IiiIIIII', data, 0)
    if magic != 0xfeedfacf:
        sys.exit(f"not a thin arm64 Mach-O (magic={magic:#x})")
    if cputype != 0x0100000c:
        sys.exit(f"unexpected cputype {cputype:#x}")
    end = 32 + sizeofcmds
    if end + 24 > len(data):
        sys.exit("bad sizeofcmds")
    # find first section file offset across segments
    off = 32
    first_sect = None
    for _ in range(ncmds):
        cmd, cmdsz = struct.unpack_from('<II', data, off)
        if cmdsz < 8 or off + cmdsz > end:
            sys.exit(f"bad load command at {off:#x}")
        if cmd == 0x19:  # LC_SEGMENT_64
            nsects = struct.unpack_from('<I', data, off + 64)[0]
            so = off + 72
            for _j in range(nsects):
                sname = bytes(data[so:so+16]).split(b'\0')[0].decode(errors='replace')
                saddr, ssize, soff = struct.unpack_from('<QQI', data, so + 32)
                if soff and soff < (first_sect or 1 << 60):
                    first_sect = soff
                so += 80
        off += cmdsz
    if off != end:
        sys.exit(f"load commands end {off:#x} != sizeofcmds end {end:#x}")
    name_b = dylib.encode() + b'\0'
    cmdsize = (24 + len(name_b) + 7) & ~7
    # space check: padding to first section
    limit = first_sect if first_sect else 0x4000
    if end + cmdsize > limit:
        sys.exit(f"no space: end={end:#x} cmdsize={cmdsize} first_sect={limit:#x}")
    if any(data[end:end + cmdsize]):
        sys.exit(f"padding at {end:#x} is not zero, refusing")
    cmd = struct.pack('<IIIIII', 0xC, cmdsize, 24, 0, 0x10000, 0x10000) + name_b
    cmd += b'\0' * (cmdsize - len(cmd))
    data[end:end + cmdsize] = cmd
    struct.pack_into('<I', data, 16, ncmds + 1)
    struct.pack_into('<I', data, 20, sizeofcmds + cmdsize)
    bak = path + '.pre_dylib.bak'
    if not os.path.exists(bak):
        shutil.copy2(path, bak)
        print(f"backup -> {bak}")
    open(path, 'wb').write(data)
    print(f"OK: added LC_LOAD_DYLIB {dylib!r} at {end:#x} (cmdsize={cmdsize}); ncmds {ncmds}->{ncmds+1}, sizeofcmds {sizeofcmds}->{sizeofcmds+cmdsize}")

if __name__ == '__main__':
    main()
