#!/bin/bash
# tools/build.sh [clean] -- builds build/treadmill.asi: a 32-bit MSVC-ABI DLL for GTA San Andreas 1.0 US, cross-built on Linux
# with clang-cl against the MSVC SDK in /opt/msvc (MSVC_ROOT) and plugin-sdk (deps/plugin-sdk, compiled once into build/sdk/sdk.lib).
set -e
root="$(cd "$(dirname "$0")/.." && pwd)"; sdk="$root/deps/plugin-sdk"; out="$root/build"
[ "$1" = clean ] && rm -rf "$out"
msvc="${MSVC_ROOT:-/opt/msvc}"
v=$(ls "$msvc/vc/tools/msvc" | sort -V | tail -1); k=$(ls "$msvc/kits/10/include" | sort -V | tail -1)
inc=(/imsvc "$msvc/vc/tools/msvc/$v/include" /imsvc "$msvc/kits/10/include/$k/ucrt" /imsvc "$msvc/kits/10/include/$k/um" /imsvc "$msvc/kits/10/include/$k/shared")
lib=("/libpath:$msvc/vc/tools/msvc/$v/lib/x86" "/libpath:$msvc/kits/10/lib/$k/ucrt/x86" "/libpath:$msvc/kits/10/lib/$k/um/x86")
def=(/DGTASA /DPLUGIN_SGV_10US /DRW /D_DX9_SDK_INSTALLED /D_CRT_NON_CONFORMING_SWPRINTFS /D_SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING /D_CRT_SECURE_NO_WARNINGS /D_USE_MATH_DEFINES /DNOMINMAX)
sdkinc=(/I "$sdk/plugin_sa" /I "$sdk/plugin_sa/game_sa" /I "$sdk/plugin_sa/game_sa/rw" /I "$sdk/safetyhook" /I "$sdk/shared" /I "$sdk/shared/game" /imsvc "$sdk/shared/dxsdk")
cc=(clang-cl --target=i686-pc-windows-msvc /nologo /O2 /Oy- /MT /EHsc /GS- /std:c++latest -w -fuse-ld=lld "${inc[@]}" "${def[@]}" "${sdkinc[@]}")
mkdir -p "$out/sdk"
# clang's inline assembler wants lower-case "dword ptr" (MSVC takes any case): the one line of plugin-sdk that stops 267 files
sed -i 's/__asm FLD DWord Ptr\[x\];/__asm fld dword ptr[x];/; s/__asm FISTP DWord Ptr\[res\];/__asm fistp dword ptr[res];/' "$sdk/plugin_sa/game_sa/rw/rwplcore.h"
if [ ! -f "$out/sdk/sdk.lib" ]; then
	echo "building plugin-sdk (once)..."
	mapfile -t srcs < <(find "$sdk/plugin_sa" "$sdk/shared" "$sdk/hooking" "$sdk/safetyhook" \( -name '*.cpp' -o -name '*.c' \) | sort)
	fail="$out/sdk/failed.txt"; : > "$fail"
	printf '%s\n' "${srcs[@]}" | xargs -P "$(nproc)" -I{} bash -c '
		s="$1"; o="'"$out"'/sdk/$(echo "${s#'"$sdk"'/}" | tr / _ | sed "s/\.[a-z]*$//").obj"; shift
		std=/std:c++latest; case "$s" in *.c) std=;; esac
		"$@" /c "$s" /Fo:"$o" > "$o.log" 2>&1 || echo "$s" >> "'"$fail"'"' _ {} "${cc[@]}"
	if [ -s "$fail" ]; then echo "plugin-sdk: $(wc -l < "$fail") files failed, see $fail"; fi
	llvm-lib /nologo /out:"$out/sdk/sdk.lib" "$out"/sdk/*.obj
fi
cd "$out"
"${cc[@]}" /W3 /I "$root/src" /LD "$root"/src/*.cpp /Fe:treadmill.asi /link "${lib[@]}" "/libpath:$sdk/shared/dxsdk" sdk/sdk.lib ws2_32.lib user32.lib /nologo /map:treadmill.map
g++ -O2 -std=c++20 -static -pthread -Wall -o treadmill_sensor "$root/helper/runn_helper.cpp"	# the Linux side: reads the sensor
echo "BUILD OK (build/treadmill.asi, $(stat -c %s treadmill.asi) bytes)"
