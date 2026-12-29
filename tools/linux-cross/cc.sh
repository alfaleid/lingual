#!/bin/bash
# Cross toolchain adapter: Blood's Windows (MSVC-ABI) objects, linked with MinGW-w64's UCRT import libs.
D=$(dirname "$(readlink -f "$0")")
win=0; link=1; src=0; args=()
for a in "$@"; do
  case "$a" in --target=*windows-msvc) win=1;; -c|-E|-S|-v|-dumpmachine|--version|-###|-print-*) link=0;; *.c) src=1;; esac
done
if [ $win = 0 ]; then exec clang-19 "$@"; fi
if [ $link = 0 ] && [ $src = 0 ]; then exec clang-19 "$@"; fi
if [ $link = 0 ]; then
  for a in "$@"; do case "$a" in --target=*) a=--target=x86_64-w64-windows-gnu;; -fms-runtime-lib=*) continue;; esac; args+=("$a"); done
  exec clang-19 -isystem "${MINGW_HEADERS:?set it to the lib/libc/include/any-windows-any folder of a Zig 0.15+ download}" -D_UCRT -D__MSVCRT_VERSION__=0xE00 "${args[@]}"
fi
skip=0
for a in "$@"; do
  case "$a" in
    -ldcomp) late=-ldcomp; continue;; # after dwmapi, which exports DwmFlush too
    --target=*) a=--target=x86_64-w64-windows-gnu;;
    -fms-runtime-lib=*|-Wl,/Brepro|-Wl,/NODEFAULTLIB*|-Wl,/OPT*|-Wl,/DEBUG*|-Wl,/MANIFEST*) continue;;
    -Wl,/STACK:*) a=-Wl,--stack,${a#-Wl,/STACK:};;
    -Wl,/SUBSYSTEM:WINDOWS*) a=-mwindows;;
    -Wl,/DELAYLOAD*) continue;;
    -llegacy_stdio_definitions|-lmsvcrt|-lucrt|-lvcruntime|-ldelayimp) continue;;
  esac; args+=("$a")
done
exec clang-19 "${args[@]}" $late -nodefaultlibs "$D/shim.o" "$D/shim_c.o" -Wl,--gc-sections,-s -Wl,-Xlink=/nodefaultlib:msvcrt,-Xlink=/nodefaultlib:oldnames,-Xlink=/ignore:4217 \
  -Wl,--start-group -lmingw32 -lgcc -lmoldname -lmingwex -lucrt -luser32 -lkernel32 -ladvapi32 -lshell32 -Wl,--end-group
