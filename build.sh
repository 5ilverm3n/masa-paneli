#!/bin/sh
# Builds MasaPaneli.exe on Linux, macOS or MSYS2. Needs the mingw-w64 compiler.
set -e
cd "$(dirname "$0")"
x86_64-w64-mingw32-gcc -Wall -Wextra -Os -s -municode -mwindows masa-paneli.c -o MasaPaneli.exe \
  -lgdi32 -lpdh -ladvapi32 -lws2_32 -liphlpapi -lole32 -lbcrypt -lshell32 -luuid
