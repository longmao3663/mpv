"""Exercise installed hdr210.lua without opening video, a server or a display.

Run: python3 test/hdr210_lua_policy.py [mpv-src checkout]
The only test dependencies are a Lua 5.2+ shared library and Python 3.
"""
import ctypes as ct
from ctypes.util import find_library
import json
from pathlib import Path
import sys


def to_lua(value):
    if isinstance(value, str):
        return '"' + "".join(f"\\{byte:03d}" for byte in value.encode()) + '"'
    if isinstance(value, bool):
        return "true" if value else "false"
    if value is None:
        return "nil"
    if isinstance(value, (int, float)):
        return repr(value)
    if isinstance(value, list):
        return "{" + ",".join(map(to_lua, value)) + "}"
    if isinstance(value, dict):
        return "{" + ",".join(f"[{to_lua(k)}]={to_lua(v)}" for k, v in value.items()) + "}"
    raise TypeError(type(value))


def run(test):
    for api in ("lua5.4", "lua5.3", "lua5.2"):
        library = find_library(api)
        if library:
            break
    if not library:
        raise SystemExit("A Lua 5.2+ shared library is required")
    lua = ct.CDLL(library)
    ptr, number, string = ct.c_void_p, ct.c_int, ct.c_char_p

    def declare(name, result, *args):
        fn = getattr(lua, name)
        fn.restype, fn.argtypes = result, args
        return fn

    new = declare("luaL_newstate", ptr)
    libraries = declare("luaL_openlibs", None, ptr)
    load = declare("luaL_loadbufferx", number, ptr, string, ct.c_size_t, string, string)
    call = declare("lua_pcallk", number, ptr, number, number, number, ct.c_ssize_t, ptr)
    err = declare("lua_tolstring", string, ptr, number, ptr)
    close = declare("lua_close", None, ptr)
    state = new()
    if not state:
        raise SystemExit("Failed to create Lua state")
    try:
        libraries(state)
        if load(state, test, len(test), b"hdr210-lua-policy", None) or call(state, 0, 0, 0, 0, None):
            raise SystemExit(err(state, -1, None).decode(errors="replace"))
    finally:
        close(state)


if __name__ == "__main__":
    here = Path(__file__).resolve().parent
    checkout = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else here.parent
    remote = checkout / "player/hdr210_remote"
    schema = remote / "menu.json"
    inputs = [str(remote / "hdr210.lua"), str(schema), json.loads(schema.read_text(encoding="utf8"))]
    header = "local script, schema_path, schema = " + ",".join(map(to_lua, inputs)) + "\n"
    harness = (here / "hdr210_lua_policy.lua").read_text(encoding="utf8")
    run((header + harness).encode())
