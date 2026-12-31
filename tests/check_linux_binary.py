"""Check the packaged Linux extension without running it."""
import argparse
import hashlib
from pathlib import Path
import re
import struct
import zipfile

root = Path(__file__).resolve().parents[1]
work = root/'build/linux'
parser = argparse.ArgumentParser()
parser.add_argument('--game', type=Path, required=True)
args = parser.parse_args()
lines = []


def check(passed, text):
    lines.append(('PASS ' if passed else 'FAIL ')+text)


class Elf32:
    """Read the few i386 ELF tables that matter here."""

    def __init__(self, path):
        self.data = path.read_bytes()
        if self.data[:6] != b'\x7fELF\x01\x01':
            raise ValueError(f'{path} is not a little-endian ELF32 file')
        self.type, self.machine = struct.unpack_from('<HH', self.data, 16)
        programs, sections = struct.unpack_from('<II', self.data, 28)
        size, count, section_size, section_count = struct.unpack_from('<4H', self.data, 42)
        # Type, offset, address, physical address, file size, memory size, flags, alignment.
        self.segments = [struct.unpack_from('<8I', self.data, programs+i*size) for i in range(count)]
        # Name, type, flags, address, offset, size, link, info, alignment, entry size.
        self.sections = [struct.unpack_from('<10I', self.data, sections+i*section_size) for i in range(section_count)]

    def section(self, kind):
        return next(s for s in self.sections if s[1] == kind)

    def text(self, section, offset):
        start = self.sections[section[6]][4]+offset
        return self.data[start:self.data.index(b'\0', start)].decode()

    def dynamic(self):
        section = self.section(6)
        entries = [struct.unpack_from('<iI', self.data, section[4]+i) for i in range(0, section[5], 8)]
        return [(tag, self.text(section, value) if tag in (1, 15, 29) else value) for tag, value in entries]

    def symbols(self):
        """Return (name, is defined, version index) for each dynamic symbol."""
        section = self.section(11)
        versions = next((s for s in self.sections if s[1] == 0x6fffffff), None)
        result = []
        for i in range(1, section[5]//16):
            name, index = struct.unpack_from('<I10xH', self.data, section[4]+i*16)
            version = struct.unpack_from('<H', self.data, versions[4]+i*2)[0] & 0x7fff if versions else 1
            result.append((self.text(section, name), index != 0, version))
        return result

    def needed_versions(self):
        section = self.section(0x6ffffffe)
        group, result = section[4], set()
        while True:
            count, first, following = struct.unpack_from('<2xH4xII', self.data, group)
            entry = group+first
            for _ in range(count):
                name, step = struct.unpack_from('<8xII', self.data, entry)
                result.add(self.text(section, name))
                entry += step
            if not following:
                return result
            group += following


def exports(path):
    return {name for name, defined, _ in Elf32(path).symbols() if defined}


binary = work/'webmplayer.ext.2.bms.so'
elf = Elf32(binary)
data = elf.data
check(elf.type == 3 and elf.machine == 3, 'ELF32 i386 shared object')
tags = elf.dynamic()
needed = [value for tag, value in tags if tag == 1]
system = {'libc.so.6', 'libm.so.6', 'libdl.so.2', 'libpthread.so.0', 'librt.so.1', 'ld-linux.so.2'}
check(set(needed) <= system, 'only glibc libraries are needed: '+', '.join(needed))
check(not {tag for tag, _ in tags} & {15, 22, 29}, 'no text relocations or library paths')
stack = [s for s in elf.segments if s[0] == 0x6474e551]
check(len(stack) == 1 and not stack[0][6] & 1, 'stack is not executable')
check(not any(s[0] == 1 and s[6] & 3 == 3 for s in elf.segments), 'no writable code')
versions = elf.needed_versions()
newest = max((tuple(map(int, v[6:].split('.'))) for v in versions if v.startswith('GLIBC_')))
check(all(v.startswith('GLIBC_') for v in versions) and newest <= (2, 15), 'newest glibc version is '+'.'.join(map(str, newest)))
check(exports(binary) == {'GetSMExtAPI', 'CreateInterface_MMS'}, 'only the SourceMod and Metamod entry points are exported')
game = exports(args.game/'bin/libtier0.so') | exports(args.game/'bin/libvstdlib.so')
# Versions 0 and 1 mean that the symbol is not bound to a glibc version.
from_game = {name for name, defined, version in elf.symbols() if not defined and version < 2}
check(from_game <= game, 'libtier0 and libvstdlib provide: '+', '.join(sorted(from_game)))
missing = from_game-game
if missing:
    lines.append('     missing: '+', '.join(sorted(missing)))
private = re.findall(rb'(?:[A-Za-z]:[\\/]Users[\\/]|/home/|/mnt/[a-z]/)[^\0]{0,60}', data)
check(not private, 'no private build paths')

with zipfile.ZipFile(work/'webmplayer-bms-linux-x86.zip') as archive:
    names = archive.namelist()
    member = 'addons/sourcemod/extensions/'+binary.name
    check(archive.testzip() is None and member in names and archive.read(member) == data, 'the ZIP contains this binary')
    legal = 'addons/sourcemod/copyrights/webmplayer/'
    check(all(n == member or n.startswith(legal) for n in names), 'the ZIP contains nothing else but licenses')
    lines += [f'     {archive.getinfo(n).file_size:>8} {n}' for n in names]
lines.append('SHA-256 '+hashlib.sha256(data).hexdigest())
(work/'static.log').write_text('\n'.join(lines)+'\n', encoding='utf-8')
print('\n'.join(lines))
if any(line.startswith('FAIL') for line in lines):
    raise SystemExit(1)
