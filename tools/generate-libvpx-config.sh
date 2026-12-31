#!/bin/bash
# Regenerates third_party/libvpx-linux-x86 from an unpacked libvpx source tree.
# Needed only after a libvpx update. Run it in WSL Debian (gcc-multilib, make, perl):
#   wsl -d Debian -- bash tools/generate-libvpx-config.sh <libvpx source> <nasm or nasm.exe>
set -e
source=$(realpath "$1")
nasm=$(realpath "$2")
output=$(realpath "$(dirname "$0")/../third_party/libvpx-linux-x86")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# The Linux file system is much faster than /mnt/c for the many small files.
cp -r "$source" "$work/src"
mkdir "$work/bin" "$work/build"
cat > "$work/bin/nasm" <<SHIM
#!/bin/bash
# nasm.exe needs Windows paths for files that live inside WSL.
args=()
for a in "\$@"; do
	case "\$a" in /*) [[ "$nasm" == *.exe ]] && a=\$(wslpath -w "\$a");; esac
	args+=("\$a")
done
exec "$nasm" "\${args[@]}"
SHIM
chmod +x "$work/bin/nasm" "$work/src/configure"
export PATH="$work/bin:/usr/bin:/bin"
cd "$work/build"
../src/configure --target=x86-linux-gcc --as=nasm --enable-pic --enable-runtime-cpu-detect \
	--disable-vp8-encoder --disable-vp9-encoder --disable-examples --disable-tools --disable-docs \
	--disable-unit-tests --disable-webm-io --disable-libyuv --disable-avx512 --disable-install-bins
# The dependency scan compiles nothing. It lists every source of the selected features.
make -s libvpx_srcs.txt vp8_rtcd.h vp9_rtcd.h vpx_dsp_rtcd.h vpx_scale_rtcd.h vpx_version.h vpx_config.asm
rm -f "$output"/*
cp vpx_config.h vpx_config.asm vpx_version.h vp8_rtcd.h vp9_rtcd.h vpx_dsp_rtcd.h vpx_scale_rtcd.h "$output"
# The absolute temporary paths in the configure line carry no information.
sed "s#$work/##g" vpx_config.c > "$output/vpx_config.c"
grep -E '\.(c|asm)$' libvpx_srcs.txt | grep -vE '^(vpx_config|.*rtcd\.h)' | sort -u > "$output/sources.txt"
wc -l "$output/sources.txt"
