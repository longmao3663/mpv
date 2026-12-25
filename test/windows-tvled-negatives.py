#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Negative tests for TV-led preflight and a synthetic reconstructed sequence.
Usage: python -B test/windows-tvled-negatives.py path/to/warp.exe path/to/sequence.bin
Test mutations live only next to the supplied synthetic QA capture and are removed.
"""
import importlib.util
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('read_only', root/'TOOLS/windows-tvled-preflight.py')
probe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(probe)
for flags, version, interface, status, sink in [
        (0, 0, 0, 0, False), (32, 1, 0, 0, True), (32, 2, 1, 0, False),
        (32, 2, 2, 0, True), (32, 2, 3, 0, True), (32, 5, 2, 0, None),
        (32, 2, 2, -1, None)]:
    cap, hdr = probe.Caps(), probe.Hdr()
    cap.flags, cap.dv_flags = flags, version | (interface << 19)
    r = probe.classify(status, 0, cap, hdr)
    assert r['candidate_standard_sink'] is sink and not r['production_enabled'] and not r['transport_verified']
hdr.mode = 7
assert not probe.classify(0, 0, cap, hdr)['transport_verified']
assert 'nvapi-hdr-state-query-failed' in probe.classify(0, -1, cap, hdr)['issues']
print('PASS: 9 sink/query classification cases; no mode is treated as proof of a signal.')

if len(sys.argv) != 3:
    sys.exit('requires warp executable and a synthetic sequence fixture')
exe, src = map(lambda s: Path(s).resolve(), sys.argv[1:])
data = src.read_bytes()
_, _, _, _, _, _, _, w, h, count = struct.unpack_from('<10I', data)
end = 40 + count*128 + 4*w*h
def mutate_word(where, n):
    return data[:where]+struct.pack('<I', n)+data[where+4:]
cases = {
    'bad-metadata-bit': (data[:41]+bytes([data[41]^1])+data[42:], 'CRC'),
    'stale-picture': (mutate_word(end+8, 0), 'invalid frame'),
    'stale-PTS': (mutate_word(end+12, 0), 'invalid frame'),
    'stale-epoch': (mutate_word(3*end+4, 1), 'invalid frame'),
    'mismatched-pixels-after-seek': (data[:3*end+40+128*count]+bytes([
        data[3*end+40+128*count]^1])+data[3*end+41+128*count:], 'seek/redecode'),
    'truncated-frame': (data[:-1], 'truncated frame'),
    'trailing-data': (data+b'!', 'trailing data'),
    'missing-packets': (mutate_word(36, 0), 'invalid frame')}
for name, (invalid, message) in cases.items():
    with tempfile.NamedTemporaryFile(dir=src.parent, prefix='tvled-negative-', delete=False) as f:
        f.write(invalid)
        path=Path(f.name)
    try:
        res=subprocess.run([str(exe), str(root/'video/out/d3d11/tvled_carrier.hlsl'), '--sequence', str(path)],
                           capture_output=True, text=True, timeout=20)
        assert res.returncode and message in res.stderr and 'Adapter:' not in res.stdout, (name,res)
    finally:
        path.unlink(missing_ok=True)
print('PASS: 8 invalid sequences rejected before D3D initialization.')
