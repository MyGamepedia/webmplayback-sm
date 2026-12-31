"""Cross-build the native Black Mesa x86 client extension with the SourceMod Zig toolchain."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import zipfile

root = Path(__file__).resolve().parent
os.chdir(root)
parser = argparse.ArgumentParser()
parser.add_argument('--deps-root', type=Path, default=root.parent, help='Folder with sourcemod, metamod-source and hl2sdk-bms')
parser.add_argument('--zig', type=Path, default=shutil.which('zig') or 'zig')
parser.add_argument('--nasm', default=shutil.which('nasm') or 'nasm')
parser.add_argument('--spcomp', type=Path, help='SourcePawn compiler for the test plugin')
parser.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 2)//2))
parser.add_argument('--tests', action='store_true', help='Also build the native test programs')
args = parser.parse_args()
# Relative paths keep the command line short and user directories out of the build log.
deps = Path(os.path.relpath(args.deps_root, root)).as_posix()
sm, sdk, mm = (f'{deps}/{name}' for name in ('sourcemod', 'hl2sdk-bms', 'metamod-source'))
spcomp = args.spcomp or Path(sm, 'build/package/addons/sourcemod/scripting/spcomp.exe').resolve()
work = Path('build/linux')
objects = work/'obj'
objects.mkdir(parents=True, exist_ok=True)
os.environ['ZIG_GLOBAL_CACHE_DIR'] = str((work/'cache').resolve())

# The same codec releases as the Windows build. The Xiph hashes match the published SHA256SUMS files.
archives = {
    'libvpx-1.15.1': ('https://github.com/webmproject/libvpx/archive/refs/tags/v1.15.1.tar.gz',
                      '6cba661b22a552bad729bd2b52df5f0d57d14b9789219d46d38f73c821d3a990'),
    'opus-1.3.1': ('https://downloads.xiph.org/releases/opus/opus-1.3.1.tar.gz',
                   '65b58e1e25b2a114157014736a3d9dfeaad8d41be1c8179866f144a2fb44ff9d'),
    'libogg-1.3.5': ('https://downloads.xiph.org/releases/ogg/libogg-1.3.5.tar.gz',
                     '0eb4b4b9420a0f51db142ba3f9c64b333f826532dc0f48c6410ae51f4799b664'),
    'libvorbis-1.3.7': ('https://downloads.xiph.org/releases/vorbis/libvorbis-1.3.7.tar.gz',
                        '0e982409a9c3fc82ee06e08205b1355e5c6aa4c36bca58146ef399621b0ce5ab'),
}
codecs = work/'deps'
for name, (url, digest) in archives.items():
    archive = codecs/(name+'.tar.gz')
    if not archive.is_file():
        sys.exit(f'Save {url} as {archive}')
    if hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
        sys.exit(f'Unexpected contents of {archive}')
    if not (codecs/name).is_dir():
        with tarfile.open(archive) as tar:
            tar.extractall(codecs, filter='data')
vpx, opus, ogg, vorbis = ((codecs/name).as_posix() for name in archives)
vpx_config = 'third_party/libvpx-linux-x86'
upstream = 'third_party'

# Codec threads and engine callbacks may enter with a 4-byte aligned stack, while SSE spills need 16 bytes.
target = '''-target x86-linux-gnu.2.15 -O2 -fPIC -fvisibility=hidden -DNDEBUG -D_FILE_OFFSET_BITS=64
-fno-strict-aliasing -mstackrealign -ffunction-sections -fdata-sections'''.split()
simd = {'mmx': ['-mmmx'], 'sse2': ['-msse2'], 'ssse3': ['-mssse3'], 'sse4': ['-msse4.1'], 'avx': ['-mavx'], 'avx2': ['-mavx2']}
manifests = [json.loads(p.read_text()) for p in Path(sm, 'hl2sdk-manifests/manifests').glob('*.json')]
bms = next(m for m in manifests if m['name'] == 'bms')
flags = '''-std=gnu++17 -fvisibility-inlines-hidden -fno-threadsafe-statics -fno-delete-null-pointer-checks
-Wno-c++11-narrowing -Wno-date-time -Wno-inconsistent-missing-override -Wno-expansion-to-defined -Wno-deprecated-declarations
-Wno-register -Wno-invalid-offsetof -Wno-nonportable-include-path -DLINUX -D_LINUX -DPOSIX -DGNUC -DHAVE_STDINT_H
-DRAD_TELEMETRY_DISABLED -DCOMPILER_GCC -fdelayed-template-parsing'''.split()
flags += [f"-DSE_{m['define']}={m['code']}" for m in manifests]
flags += [f"-DSOURCE_ENGINE={bms['code']}"] + ['-D'+d for d in bms['linux']['defines']]
includes = ['Extension', mm+'/core', mm+'/core/sourcehook']
includes += [sm+'/'+d for d in ('public', 'public/amtl', 'public/amtl/amtl', 'public/extensions', 'sourcepawn/include')]
includes += [vpx, ogg+'/include', vorbis+'/include', upstream, upstream+'/libwebm']
includes += [sdk+'/'+d for d in bms['include_paths']]
flags += ['-I'+d for d in includes]

compiles = []


def add(group, sources, options, compiler='cc'):
    """Queue one object per source and return the object paths."""
    result = []
    for source in sources:
        obj = objects/(group+'-'+re.sub(r'\W', '_', source.replace('../', ''))[-90:]+'.o')
        if source.endswith('.asm'):
            command = [args.nasm, *options, '-o', obj, source]
        else:
            command = [args.zig, compiler, *target, *options, '-c', source, '-o', obj]
        compiles.append((source, [str(c) for c in command]))
        result.append(obj.as_posix())
    return result


def makefile_list(path, *variables):
    """Read source lists from the codec's own Makefile fragments."""
    text = Path(path).read_text().replace('\\\n', ' ')
    return [s for v in variables for s in re.search(rf'^{v}\s*=(.*)$', text, re.M)[1].split()]


codec_objects = []
vpx_sources = [s for s in Path(vpx_config, 'sources.txt').read_text().split() if not s.endswith('x86_abi_support.asm')]
vpx_includes = ['-I'+vpx_config, '-I'+vpx]
for source in vpx_sources:
    if source.endswith('.asm'):
        codec_objects += add('vpx', [vpx+'/'+source], ['-f', 'elf32', '-DPIC', '-I'+vpx_config+'/', '-I'+vpx+'/'])
    else:
        # The runtime CPU dispatch calls a file only when its instruction set is available.
        suffix = re.search(r'_(mmx|sse2|ssse3|sse4|avx2|avx)\.c$', source)
        codec_objects += add('vpx', [vpx+'/'+source], ['-std=gnu99', *vpx_includes, *(simd[suffix[1]] if suffix else [])])
codec_objects += add('vpx', [vpx_config+'/vpx_config.c'], ['-std=gnu99', *vpx_includes])

opus_sources = makefile_list(opus+'/opus_sources.mk', 'OPUS_SOURCES', 'OPUS_SOURCES_FLOAT')
opus_sources += makefile_list(opus+'/celt_sources.mk', 'CELT_SOURCES')
opus_sources += makefile_list(opus+'/silk_sources.mk', 'SILK_SOURCES', 'SILK_SOURCES_FLOAT')
codec_objects += add('opus', [opus+'/'+s for s in opus_sources],
                     ['-std=gnu99', '-DOPUS_BUILD', '-DVAR_ARRAYS', '-DHAVE_LRINT', '-DHAVE_LRINTF', '-DENABLE_HARDENING', '-DPACKAGE_VERSION="1.3.1"',
                      *('-I'+opus+'/'+d for d in ('include', 'celt', 'silk', 'silk/float', 'src'))])
codec_objects += add('ogg', [ogg+'/src/'+s for s in ('bitwise.c', 'framing.c')], ['-I'+ogg+'/include', '-I'+upstream])
unused = {'barkmel.c', 'psytune.c', 'tone.c', 'vorbisenc.c', 'vorbisfile.c'}
codec_objects += add('vorbis', sorted(p.as_posix() for p in Path(vorbis, 'lib').glob('*.c') if p.name not in unused),
                     ['-I'+ogg+'/include', '-I'+vorbis+'/include', '-I'+vorbis+'/lib', '-I'+upstream])

# AMBuilder remains the common list of extension sources.
builder = Path('AMBuilder').read_text()
decoder_names = ('webm_reader.cpp', 'audio_decoder.cpp', 'pcm_audio_trimmer.cpp', 'pcm_speed_resampler.cpp', 'vpx_runtime.cpp',
                 'vpx_decoder_runtime.cpp', 'WebMDemuxer.cpp')
names = re.findall(r"^\s*'Extension/([\w.]+\.cpp)',$", builder, re.M)
decoder = add('ext', ['Extension/'+n for n in names if n in decoder_names], flags, 'c++')
decoder += add('ext', [upstream+'/libwebm/mkvparser/mkvparser.cc'], flags, 'c++')
# Only the public PulseAudio declarations are needed. Never link a host library.
pulse = codecs/'libpulse-dev_16.1+dfsg1-2+b1_i386.deb'
if not pulse.is_file():
    sys.exit(f'Save https://deb.debian.org/debian/pool/main/p/pulseaudio/{pulse.name} as {pulse}')
package_bytes = pulse.read_bytes()
if hashlib.sha256(package_bytes).hexdigest() != '34421d8d5de1d5de3f08bf0fe38860e7f7fe6381a9bd473be2b3ed5b954a8456':
    sys.exit(f'Unexpected contents of {pulse}')
headers = codecs/'pulse-16.1'
if not (headers/'usr/include/pulse/stream.h').exists():
    offset = package_bytes.index(b'\xfd7zXZ', package_bytes.index(b'data.tar.xz'))
    with tarfile.open(fileobj=io.BytesIO(package_bytes[offset:]), mode='r:xz') as archive:
        archive.extractall(headers, members=[m for m in archive if m.name.endswith('.h')], filter='data')
platform = add('ext', ['Extension/sdl_runtime.cpp', 'Extension/sdl_sound_buffer.cpp', 'Extension/pulse_output.cpp'],
               flags+['-I'+(headers/'usr/include').as_posix()], 'c++')
extension = add('ext', ['Extension/'+n for n in names if n not in decoder_names], flags, 'c++')
extension += add('sdk', [sm+'/public/smsdk_ext.cpp', mm+'/support/linux-bms/finalize.cpp', sdk+'/public/materialsystem/MaterialSystemUtil.cpp']
                 + [sdk+'/tier1/'+s+'.cpp' for s in ('interface', 'convar', 'tier1', 'strtools', 'KeyValues', 'utlbuffer',
                                                    'utlstring', 'utlsymbol', 'characterset')]
                 # No game module exports vec3_origin and the other mathlib data.
                 + [sdk+'/mathlib/'+s+'.cpp' for s in ('mathlib_base', 'sse', 'sseconst', 'color_conversion')], flags, 'c++')
tests = {}
if args.tests:
    for name, extra in (('codec_smoke', decoder+codec_objects), ('sound_buffer_test', platform),
                        ('pcm_audio_trimmer_test', decoder[:]+codec_objects), ('pcm_speed_resampler_test', decoder[:]+codec_objects)):
        tests[name] = add('test', [f'tests/{name}.cpp'], flags, 'c++')+extra


def compile_one(job):
    """Compile when the command or a dependency recorded by the last successful run has changed."""
    source, command = job
    obj = Path(command[command.index('-o')+1])
    stamp, depfile = obj.with_suffix('.cmd'), obj.with_suffix('.d')
    asm = source.endswith('.asm')
    command = command[:1]+['-MD', str(depfile)]+command[1:] if asm else command+['-MD', '-MF', str(depfile)]
    text = '\n'.join(command)
    if obj.is_file() and stamp.is_file() and depfile.is_file() and stamp.read_text() == text:
        listed = re.sub(r'\\\r?\n', ' ', depfile.read_text(errors='replace')).split(': ', 1)[-1]
        paths = [Path(p.replace('\\ ', ' ')) for p in re.findall(r'(?:\\ |\S)+', listed)]
        if all(p.is_file() and p.stat().st_mtime <= obj.stat().st_mtime for p in paths):
            return source, 0, ''
    stamp.unlink(missing_ok=True)
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    if result.returncode == 0:
        stamp.write_text(text)
    return source, result.returncode, result.stdout


def link(output, inputs, *options):
    command = [args.zig, 'c++', '-target', 'x86-linux-gnu.2.15', '-O2', '-s', '-Wl,--gc-sections', *inputs, *options,
               '-ldl', '-lpthread', '-lrt', '-lm', '-o', output]
    subprocess.run([str(c) for c in command], check=True, stdout=log, stderr=subprocess.STDOUT)


binary = work/'webmplayer.ext.2.bms.so'
plugin = work/'webmplayer_test.smx'
with (work/'build.log').open('w', encoding='utf-8') as log:
    failed = []
    with ThreadPoolExecutor(args.jobs) as pool:
        for source, code, output in pool.map(compile_one, compiles):
            if output:
                log.write(f'== {source}\n{output}\n')
            if code:
                failed.append(source)
    log.flush()
    if failed:
        sys.exit('Failed: '+', '.join(failed)+f'. See {work/"build.log"}')
    script = work/'exports.map'
    script.write_text('{ global: GetSMExtAPI; CreateInterface_MMS; local: *; };\n')
    link(binary, extension+platform+decoder+codec_objects, '-shared', '-Wl,--version-script='+script.as_posix())
    for name, inputs in tests.items():
        link(work/name, inputs)
    subprocess.run([str(spcomp), 'scripting/webmplayer_test.sp', '-iscripting/include', '-i'+sm+'/plugins/include',
                    '-o'+plugin.as_posix()], check=True, stdout=log, stderr=subprocess.STDOUT)

package = work/'webmplayer-bms-linux-x86.zip'
with zipfile.ZipFile(package, 'w', zipfile.ZIP_DEFLATED) as archive:
    archive.write(binary, 'addons/sourcemod/extensions/'+binary.name)
    # The Workshop keeps the licenses of the bundled codecs in this folder.
    for path in ('third_party/video_services/LICENSE.md', 'third_party/video_services/thirdpartylegalnotices.txt',
                 'third_party/libvpx.LICENSE.txt'):
        archive.write(path, 'addons/sourcemod/copyrights/webmplayer/'+Path(path).name)
print(binary, plugin, package, sep='\n')
