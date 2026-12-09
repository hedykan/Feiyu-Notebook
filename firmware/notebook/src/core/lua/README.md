# Lua 5.4.7

Lua by Lua.org, PUC-Rio, MIT licence (the notice is at the end of `lua.h`).
Source: https://www.lua.org/ftp/lua-5.4.7.tar.gz, sha256 `9fbf5e28ef86c69858f6d3d34eccc32e911c1a28b4120ff3e84aaa70cfbf1e30`.

Kept: the VM and the libraries a cartridge may use (base, coroutine, math, string, table, utf8).
Left out: `lua.c` `luac.c` (programs), `liolib.c` `loslib.c` `loadlib.c` `ldblib.c` (io, os, package,
debug: a cartridge never gets them, D33/acceptance 4.7) and `linit.c` (the runtime opens libraries
itself, core/run/run.cpp).

One change: `luaconf.h` sets `LUA_32BITS 1` (32-bit integers and floats, D15).
