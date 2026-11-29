# Vendored: LuaJ 3.0.1 (pure-JVM Lua)

Source: `org.luaj:luaj-jse:3.0.1` sources jar (Maven Central), vendored
2026-10-22 for the Expansions platform (docs/APPS.md Part 5.3). License:
LuaJ is distributed under a BSD-style license (see the header in each
file; `LICENSE` in the upstream distribution).

Vendored subset: the interpreter core (`org.luaj.vm2`), the Lua-source
compiler (`compiler`, `parser`, `ast`), and the standard-library package
(`lib`). NOT vendored: `lib.jse` (JSE platform glue — the app builds its
own restricted Globals), `luajc` (bytecode compiler, needs ASM), `script`
(javax.script — absent on Android), `server`.

The app never opens `os`/`io` to expansion apps; which libraries a
sandbox Globals gets is decided in LuaHost.kt, not by this tree.
