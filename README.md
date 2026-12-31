# SourceMod Webm Playback

`SourceMod Webm Playback` is a SourceMod extension for Windows x86 and native Linux x86 Black
Mesa client/listen-server processes. It refuses to load on a dedicated server. The extension adds
a separate WebM playback path and does not replace or hook the game's original
`IVideoServices002`/Bink implementation.

The decoder is adapted from `video_services`: libwebm demuxing, libvpx
VP8/VP9 decoding, optional Opus/Vorbis decoding, DirectSound output (SDL2 audio
on Linux), and the existing Black Mesa `Bik` shader fed by procedural Y/Cb/Cr textures. Normal
playback uses a temporary PRE hook on the public `IMaterialSystem::SwapBuffers()`
method. The hook exists only while a non-blocking video is active; no private
`CEngineVGui` slot, gamedata, or server/game-frame callback is used.

## Installation

Copy the package contents into the game directory, preserving the
`addons/sourcemod` layout. On Windows keep `vpx.dll` beside the extension.
Place loose WebM files under the GAME search path, for example
`bms/media/video.webm`. Use lower-case directory names on Linux.
VPK-only files are unsupported. Use 8-bit YUV420 VP8 or VP9 video with
optional mono or stereo Opus or Vorbis audio.

## Command

```text
playwebmvideo <path> [fill_x=1] [fill_y=1] [origin_x=0] [origin_y=0] [sound=1] [speed=1] [blocking=0] [can_be_skipped=0]
```

All four rectangle values are normalized viewport coordinates in `[0, 1]`.
The video is stretched into that rectangle. `origin_x=0.5` starts drawing at
the horizontal midpoint; it does not automatically subtract half the video's
width. Speed must be finite and greater than zero. Audio is resampled in
software and DirectSound stays at the stream's original sample rate. Changing
speed changes pitch as well as duration; this is not pitch-preserving time
stretching.

The demuxer preserves Matroska `CodecDelay` and
`DiscardPadding`; decoded PCM is trimmed before speed resampling. At natural
audio EOF the unused part of the looping DirectSound ring is explicitly zeroed,
so cursor polling cannot expose stale PCM from an earlier ring-buffer lap.

Playback first primes about one second of output audio and six owned decoded
video frames, uploads the first frame, and only starts the media clock after
that frame has had a presentation pass. While audio is active, cumulative
DirectSound play-cursor consumption is the master clock; video presentation is
selected against that clock. An underrun freezes media time, rebases the sound
ring, refills it, and then resumes instead of letting video run ahead. Silent
playback (and the short tail after audio ends) uses a monotonic fallback clock.
The DirectSound ring is approximately three seconds long.

With `blocking=1`, the command/native owns the main thread until playback exits.
It pumps window messages (SDL events on Linux) and presents each iteration with
`IMaterialSystem::SwapBuffers()`, preventing later startup/background-map work
from competing with the video. With `can_be_skipped=1`, a new Esc, Space, or
Return/Enter press aborts playback. The blocking loop uses short message-aware
waits between presentations so a non-blocking graphics driver cannot turn it
into a busy spin.

Set `webmplayer_debug 1` to print one end-of-playback summary containing prime,
update/draw/upload/swap timings, underruns, controlled video drops, buffered
audio, master time, last video PTS, and the final A/V delta. It is disabled by
default and does not log once per frame.

Starting a second video first prepares the new player and only then replaces the
active non-blocking video. If preparation fails, the old video continues. A
successful replacement reports the old end before the new start. Lifecycle
callbacks are `OnWebmVideoEnd(path, false)` for natural EOF and
`OnWebmVideoEnd(path, true)` for skip, replacement, window quit, or runtime
failure. Extension shutdown intentionally emits no end forward. Reentrant
playback attempts are rejected while a blocking loop is active. Pause/unpause
is supported for non-blocking playback.

## SourcePawn API

See `scripting/include/webmplayer.inc` for `PlayWebmVideo`,
`PauseCurrentWebmVideo`, `UnpauseCurrentWebmVideo`, `OnWebmVideoStart`, and
`OnWebmVideoEnd`. `scripting/webmplayer_test.sp` is a small smoke-test plugin.

## Building from source

Place this checkout beside `sourcemod`, `metamod-source` and `hl2sdk-bms`.
Initialize their submodules, including SourcePawn, AMTL and the HL2SDK manifests.
Use the Black Mesa branches with the matching SDK manifests. The Linux build
also uses `metamod-source/support/linux-bms/finalize.cpp`.

- `Extension/` contains the C++ implementation and SourceMod configuration.
- `scripting/` contains the public include and an optional test plugin.
- `tests/` contains standalone checks. Test movies are supplied by the caller.
- `third_party/` contains the required headers, libwebm parser, Linux libvpx
  configuration and upstream notices. Local binaries and archives stay in
  the ignored `build/` tree.

### Windows x86

Use Python 3, AMBuild 2.2, MSVC with x86 tools and the Windows SDK.
Before configuring, put the x86 static libraries `ogg.lib`, `opus.lib`,
`vorbis.lib` and the x86 runtime `vpx.dll` in `build/windows-deps/`.
Use release libraries compatible with the static MSVC runtime and the
bundled headers. The original video_services SDK provides the three
libraries in its lib directory. The tested libvpx runtime is 1.15.1.

From the repository root in PowerShell run

```powershell
$deps = (Resolve-Path ..).Path
python configure.py --hl2sdk-root $deps --hl2sdk-manifest-path "$deps/sourcemod/hl2sdk-manifests" `
  --sm-path "$deps/sourcemod" --mms-path "$deps/metamod-source" -s bms --targets x86 --enable-optimize
ambuild objdir
```

The install tree is `objdir/package/`. To build the standalone checks and
run both PCM tests, run `tests\build-windows.cmd` from an x86 Visual Studio
developer prompt. Additional checks accept your own game and movie paths.

```bat
build\tests\codec_smoke.exe movie.webm
build\tests\dll_load_smoke.exe "<game-bin-directory>" "<absolute-path-to-extension.dll>"
```

### Linux x86 cross-build on Windows

Use Python 3.12 or newer, Zig 0.15.2 and NASM. Put the tools on PATH or pass
`--zig` and `--nasm`. The default SourcePawn compiler comes from the SourceMod
build package and can be overridden with `--spcomp`.

Place the source archives for libvpx 1.15.1, Opus 1.3.1, libogg 1.3.5 and
libvorbis 1.3.7 in `build/linux/deps/` along with the i386 libpulse-dev
16.1 package. The script prints the required URL and filename for a missing
archive and checks each SHA-256 before extraction.

```powershell
python build-bms-linux.py --tests
python tests/check_linux_binary.py --game "<Linux game directory containing bin>"
```

The install archive is `build/linux/webmplayer-bms-linux-x86.zip`.
The test executables and compiled SourcePawn example stay in `build/linux/`.
Run the native tests on a compatible 32-bit Linux environment.
The codecs are linked statically. Playback uses the game's SDL2 instance
and falls back to a separate PulseAudio stream if the device is busy.

## Credits

The decoder is adapted from video_services and libsimplewebm.
See `third_party/video_services/`, `third_party/libvpx.LICENSE.txt` and
the notices in the source headers for upstream authors and license terms.
