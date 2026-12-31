@echo off
setlocal
cd /d "%~dp0.."
if not exist build\tests mkdir build\tests
set "flags=/nologo /std:c++17 /EHsc /MT /O2 /IExtension /Ithird_party /Ithird_party\libwebm /Fo:build\tests\"
for %%T in (pcm_audio_trimmer pcm_speed_resampler) do (
    cl %flags% tests\%%T_test.cpp Extension\%%T.cpp /Fe:build\tests\%%T_test.exe || exit /b 1
    build\tests\%%T_test.exe || exit /b 1
)
cl %flags% tests\dll_load_smoke.cpp /Fe:build\tests\dll_load_smoke.exe || exit /b 1
cl %flags% tests\codec_smoke.cpp Extension\webm_reader.cpp Extension\WebMDemuxer.cpp ^
    Extension\audio_decoder.cpp Extension\pcm_audio_trimmer.cpp Extension\vpx_runtime.cpp ^
    Extension\vpx_decoder_runtime.cpp third_party\libwebm\mkvparser\mkvparser.cc ^
    /Fe:build\tests\codec_smoke.exe /link /LIBPATH:build\windows-deps ogg.lib opus.lib vorbis.lib || exit /b 1
copy /y build\windows-deps\vpx.dll build\tests\ >nul || exit /b 1
