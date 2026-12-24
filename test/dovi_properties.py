#!/usr/bin/env python3
"""Linux IPC smoke check for DV declarations and VO-input frame observations.

Provide a local, caller-authorized fixture (or generated test stream), expected
property values as JSON, and an existing writable scratch directory. Playback
uses null audio/video outputs. This checks observable metadata, not rendering,
the physical display, FEL reconstruction, or TV-led signaling.

Example using a synthesized non-DV video:
  python3 test/dovi_properties.py build/mpv /path/sdr.mp4 /path/scratch \
    '{"current-tracks/video/dolby-vision-profile": null,
      "video-frame-info/dolby-vision-bl-rpu-buffer": false,
      "video-frame-info/dolby-vision-el-associated": false,
      "video-frame-info/dolby-vision-residual-signaled": null}'
"""
import json
import pathlib
import socket
import subprocess
import sys
import tempfile
import time


def main():
    if len(sys.argv) != 5:
        raise SystemExit("usage: dovi_properties.py MPV MEDIA SCRATCH EXPECTED_JSON")
    mpv = str(pathlib.Path(sys.argv[1]).resolve(strict=True))
    media = str(pathlib.Path(sys.argv[2]).resolve(strict=True))
    scratch = pathlib.Path(sys.argv[3]).resolve(strict=True)
    expected = json.loads(sys.argv[4])
    if not isinstance(expected, dict) or not expected:
        raise SystemExit("expected nonempty JSON property map")

    with tempfile.TemporaryDirectory(prefix="dv-", dir=scratch) as tmp:
        sockpath = str(pathlib.Path(tmp) / "ipc")
        if len(sockpath.encode()) >= 108:
            raise SystemExit("scratch path too long for Linux Unix socket")
        result = {}
        with subprocess.Popen([
            mpv, "--no-config", "--load-scripts=no", "--terminal=no",
            "--ao=null", "--vo=null", "--audio=no", "--pause=yes",
            "--keep-open=yes", "--hwdec=no", "--start=0",
            "--input-ipc-server=" + sockpath, "--", media,
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as proc:
            try:
                with socket.socket(socket.AF_UNIX) as conn:
                    conn.settimeout(10)
                    deadline = time.monotonic() + 15
                    while True:
                        try:
                            conn.connect(sockpath)
                            break
                        except (FileNotFoundError, ConnectionRefusedError):
                            if proc.poll() is not None or time.monotonic() >= deadline:
                                raise RuntimeError("mpv did not start its IPC server")
                            time.sleep(0.05)
                    with conn.makefile("rwb") as stream:
                        req = 0

                        def query(prop):
                            nonlocal req
                            req += 1
                            stream.write((json.dumps({
                                "command": ["get_property", prop],
                                "request_id": req,
                            }) + "\n").encode())
                            stream.flush()
                            for line in stream:
                                reply = json.loads(line)
                                if reply.get("request_id") != req:
                                    continue
                                if reply["error"] == "success":
                                    return reply.get("data")
                                if reply["error"] == "property unavailable":
                                    return None
                                raise RuntimeError(f"{prop}: {reply['error']}")
                            raise RuntimeError("IPC closed")

                        while query("video-frame-info") is None:
                            if time.monotonic() >= deadline:
                                raise RuntimeError("no frame reached VO")
                            time.sleep(0.1)
                        for prop, value in expected.items():
                            observed = query(prop)
                            result[prop] = observed
                            if type(observed) is not type(value) or observed != value:
                                raise AssertionError(
                                    f"{prop}: expected {value!r}, got {observed!r}")
            finally:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()

    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
