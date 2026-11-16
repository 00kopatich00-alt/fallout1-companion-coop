# Fallout 1 .DAT reader (MASTER.DAT, CRITTER.DAT, the demo's FALLDEMO.DAT): list files or pull one out.
#   python dat1.py <file.dat> list [filter]
#   python dat1.py <file.dat> get <PATH\IN\DAT> <out file>
import struct
import sys


def lzss(data, size):
    out = bytearray()
    pos = 0
    while pos + 2 <= len(data) and len(out) < size:
        n = struct.unpack_from('>h', data, pos)[0]
        pos += 2
        if n == 0:
            break
        if n < 0:  # a block stored as is
            out += data[pos:pos - n]
            pos -= n
            continue
        end = pos + n
        ring = bytearray(b' ' * 4096)
        r = 4096 - 18
        while pos < end:
            flags = data[pos]
            pos += 1
            for bit in range(8):
                if pos >= end:
                    break
                if flags & (1 << bit):
                    c = data[pos]
                    pos += 1
                    out.append(c)
                    ring[r] = c
                    r = (r + 1) & 4095
                else:
                    lo, hi = data[pos], data[pos + 1]
                    pos += 2
                    offset = lo | ((hi & 0xF0) << 4)
                    length = (hi & 0x0F) + 3
                    for k in range(length):
                        c = ring[(offset + k) & 4095]
                        out.append(c)
                        ring[r] = c
                        r = (r + 1) & 4095
    return bytes(out[:size])


def entries(dat):
    count = struct.unpack_from('>I', dat, 0)[0]
    pos = 16
    dirs = []
    for _ in range(count):
        n = dat[pos]
        dirs.append(dat[pos + 1:pos + 1 + n].decode('ascii'))
        pos += 1 + n
    for d in dirs:
        files = struct.unpack_from('>I', dat, pos)[0]
        pos += 16
        for _ in range(files):
            n = dat[pos]
            name = dat[pos + 1:pos + 1 + n].decode('ascii')
            pos += 1 + n
            attr, offset, size, packed = struct.unpack_from('>IIII', dat, pos)
            pos += 16
            path = name if d == '.' else d + '\\' + name
            yield path.upper(), attr, offset, size, packed


def main():
    dat = open(sys.argv[1], 'rb').read()
    if sys.argv[2] == 'list':
        want = sys.argv[3].upper() if len(sys.argv) > 3 else ''
        for path, attr, offset, size, packed in entries(dat):
            if want in path:
                print(path, size)
    else:
        want = sys.argv[3].upper()
        for path, attr, offset, size, packed in entries(dat):
            if path == want:
                raw = dat[offset:offset + (packed if attr == 0x40 else size)]
                body = lzss(raw, size) if attr == 0x40 else raw
                open(sys.argv[4], 'wb').write(body)
                print('wrote', sys.argv[4], len(body), 'bytes')
                return
        print('not found:', want)


if __name__ == '__main__':
    main()
