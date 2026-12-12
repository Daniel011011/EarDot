@echo off
zig rc /fo icons.res icons.rc || exit /b 1
zig cc -target x86_64-windows-gnu main.cpp icons.res -fno-exceptions -fno-rtti -Os -s -Wl,--subsystem,windows -luser32 -lgdi32 -lshell32 -lole32 -luuid -ladvapi32 -lapi-ms-win-core-winrt-l1-1-0 -lapi-ms-win-core-winrt-string-l1-1-0 -o EarDot.exe


