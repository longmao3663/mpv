#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Read-only NVIDIA TV-led preflight on Windows. No SET, no display change.
See NVIDIA/nvapi nvapi.h + nvapi_interface.h; purposefully not a playback switch.
A positive result identifies a candidate sink, never a measured HDMI signal."""
import argparse
import ctypes as C
import json
import os
import sys
from ctypes import wintypes as W


class Caps(C.Structure):
    _fields_ = [('version', C.c_uint32), ('flags', C.c_uint32),
                ('type', C.c_uint32), ('display_data', C.c_uint16 * 11),
                ('dv_flags', C.c_uint32), ('dv_data', C.c_uint16 * 10),
                ('hdr10plus', C.c_uint16)]


class Hdr(C.Structure):
    _fields_ = [('version', C.c_uint32), ('cmd', C.c_uint32),
                ('mode', C.c_uint32), ('type', C.c_uint32),
                ('meta', C.c_uint16 * 12), ('format', C.c_uint32),
                ('range', C.c_uint32), ('bpc', C.c_uint32)]


def classify(caps_status, hdr_status, cap, hdr):
    """Unknown/future versions do not imply standard (non-LLDV) support.
    VSVDB v2 Standard+LL support test matches the Kodi DV implementation;
    use the documented vendor values, never infer standard from the OUI alone."""
    out = {'production_enabled': False, 'transport_verified': False,
           'get_caps_status': caps_status, 'get_hdr_status': hdr_status,
           'candidate_standard_sink': None, 'issues': []}
    if caps_status == 0:
        dv = bool(cap.flags & (1 << 5))
        ver, interface = cap.dv_flags & 7, (cap.dv_flags >> 19) & 3
        standard = False if not dv else ((ver <= 1 or interface >= 2)
                                         if ver <= 2 else None)
        out.update(driver_reports_dv=dv, driver_reports_pq=bool(cap.flags & 1),
                   dv_vsvdb_version=ver if dv else None,
                   dv_interface=interface if dv and ver == 2 else None,
                   candidate_standard_sink=standard)
        if standard is not True:
            out['issues'].append('standard-tv-led-sink-not-established')
    else:
        out['issues'].append('nvapi-capability-query-failed')
    if hdr_status == 0:
        out.update(nv_hdr_mode=hdr.mode, nv_hdr_color_format=hdr.format,
                   nv_hdr_range=hdr.range, nv_hdr_bpc_code=hdr.bpc,
                   mode_name={0:'off', 2:'UHDA/HDR10', 3:'EDR', 4:'SDR', 5:'UHDA-passthrough',
                              6:'UHDA-NB', 7:'experimental-Dolby-Vision'}.get(hdr.mode, 'unknown'),
                   encoding={0:'RGB', 1:'YCbCr422', 2:'YCbCr444', 3:'YCbCr420'}.get(hdr.format, 'unknown'),
                   range_name={0:'full', 1:'limited'}.get(hdr.range, 'unknown'),
                   bpc={1:6, 2:8, 3:10, 4:12, 5:16}.get(hdr.bpc))
        if hdr.mode != 0:
            out['issues'].append('driver-not-in-sdr-baseline')
    else:
        out['issues'].append('nvapi-hdr-state-query-failed')
    out['issues'].append('application-carrier-presentation-not-verified')
    return out


class Adapter(C.Structure):
    _fields_ = [('cb', W.DWORD), ('name', C.c_wchar * 32),
                ('desc', C.c_wchar * 128), ('state', W.DWORD),
                ('dev', C.c_wchar * 128), ('key', C.c_wchar * 128)]


def displays():
    fn = C.WinDLL('user32', winmode=0x800).EnumDisplayDevicesW
    fn.argtypes = [W.LPCWSTR, W.DWORD, C.POINTER(Adapter), W.DWORD]
    fn.restype = W.BOOL
    for idx in range(128):
        a = Adapter()
        a.cb = C.sizeof(a)
        if not fn(None, idx, C.byref(a), 0):
            break
        if a.state & 1:
            names = []
            for j in range(64):
                m = Adapter()
                m.cb = C.sizeof(m)
                if not fn(a.name, j, C.byref(m), 0):
                    break
                if m.state & 1:
                    names.append(m.desc)
            yield a.name, a.desc, names


def query(which):
    assert C.sizeof(Caps) == 64 and Caps.dv_flags.offset == 36
    assert C.sizeof(Hdr) == 52 and Hdr.format.offset == 40
    nv = C.WinDLL('nvapi64.dll', winmode=0x800)  # Windows System32 only
    lookup = nv.nvapi_QueryInterface
    lookup.argtypes, lookup.restype = [C.c_uint32], C.c_void_p
    def fn(number, *args):
        address = lookup(number)
        if not address:
            raise RuntimeError('public NVIDIA API unavailable: 0x%08x' % number)
        return C.CFUNCTYPE(C.c_int, *args)(address)
    init, unload = fn(0x0150e828), fn(0xd22bdd7e)
    get_id = fn(0xae457190, C.c_char_p, C.POINTER(C.c_uint32))
    get_caps = fn(0x84f2a8df, C.c_uint32, C.POINTER(Caps))
    get_hdr = fn(0x351da224, C.c_uint32, C.POINTER(Hdr))
    status = init()
    if status != 0:
        raise RuntimeError('NvAPI_Initialize: %d' % status)
    try:
        rows = []
        for name, adapter, monitors in displays():
            if which and which.casefold() != name.casefold():
                continue
            did = C.c_uint32()
            status = get_id(name.encode('ascii'), C.byref(did))
            row = dict(gdi=name, adapter=adapter, monitors=monitors, id_status=status)
            if status == 0:
                caps, hdr = Caps(), Hdr()
                caps.version = C.sizeof(caps) | (3 << 16)
                hdr.version = C.sizeof(hdr) | (2 << 16)
                hdr.cmd = 0  # NV_HDR_CMD_GET; this tool never sends SET
                row.update(display_id=did.value,
                           **classify(get_caps(did, C.byref(caps)),
                                      get_hdr(did, C.byref(hdr)), caps, hdr))
            rows.append(row)
        return rows
    finally:
        unload()


if __name__ == '__main__':
    arg = argparse.ArgumentParser(description=__doc__)
    arg.add_argument('--gdi', help='limit results to the exact GDI display name')
    args = arg.parse_args()
    if os.name != 'nt' or C.sizeof(C.c_void_p) != 8:
        sys.exit('Requires 64-bit Windows and an NVIDIA driver')
    try:
        rows = query(args.gdi)
    except (OSError, RuntimeError) as exc:
        sys.exit(str(exc))
    print(json.dumps(rows, ensure_ascii=False, indent=2))
    sys.exit(0 if any(r.get('get_caps_status') == 0 for r in rows) else 2)
