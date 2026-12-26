#!/usr/bin/env python3
"""Windows production dual-layer decode regression using a supplied synthetic P7 FEL clip.

No window, display change, screenshot, movie data, or proprietary SDK concerns.
Use a candidate mpv executable with matched runtime libraries on PATH.
"""
import argparse
import ctypes
import json
import msvcrt
import os
import pathlib
import re
import subprocess
import time
import uuid

P = "dolby-vision-"

class Session:
    def __init__(self, mpv, clip, out, extra):
        self.mpv = str(mpv)
        self.clip = str(clip)
        self.out = out
        self.extra = extra
        self.proc = self.pipe = self.log = None
        self.buf = b""
        self.seq = 0

    def __enter__(self):
        self.out.mkdir()
        self.name = r"\\.\pipe\mpv-dv-test-" + uuid.uuid4().hex
        self.log = (self.out / "console.log").open("wb")
        cmd = [
            self.mpv, "--no-config", "--load-scripts=no", "--vo=null",
            "--force-window=no", "--ao=null", "--aid=no", "--sid=no",
            "--pause=yes", "--keep-open=yes", "--terminal=no",
            "--cb1-reference=off", "--osc=no", "--save-position-on-quit=no",
            "--msg-level=all=v,enhancement_pair=trace",
            "--log-file=" + str(self.out / "engine.log"),
            "--input-ipc-server=" + self.name,
            *self.extra, "--", self.clip
        ]
        self.proc = subprocess.Popen(cmd, cwd=self.out, stdout=self.log,
                                     stderr=subprocess.STDOUT,
                                     creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            limit = time.monotonic() + 15
            while self.pipe is None:
                try:
                    self.pipe = open(self.name, "r+b", buffering=0)
                except OSError:
                    if self.proc.poll() is not None or time.monotonic() > limit:
                        raise RuntimeError("mpv IPC unavailable")
                    time.sleep(.04)
            self.peek = ctypes.WinDLL("kernel32", use_last_error=True).PeekNamedPipe
            self.peek.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32,
                                  ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32),
                                  ctypes.c_void_p]
            self.peek.restype = ctypes.c_int
            self.handle = ctypes.c_void_p(msvcrt.get_osfhandle(self.pipe.fileno()))
            return self
        except BaseException:
            self.__exit__(None, None, None)
            raise

    def __exit__(self, *unused):
        if self.proc:
            if self.pipe:
                try:
                    self.pipe.write(b'{"command":["quit"]}\n')
                except OSError:
                    pass
            try:
                self.proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                self.proc.terminate()
                self.proc.wait(timeout=8)
        if self.pipe:
            self.pipe.close()
        if self.log:
            self.log.close()

    def cmd(self, *args, allow_error=False):
        self.seq += 1
        self.pipe.write((json.dumps({"command":args, "request_id":self.seq}) + "\n").encode())
        limit = time.monotonic() + 15
        while time.monotonic() < limit:
            while b"\n" in self.buf:
                raw, self.buf = self.buf.split(b"\n",1)
                row = json.loads(raw)
                if row.get("request_id") == self.seq:
                    if row.get("error") != "success" and not allow_error:
                        raise RuntimeError((args,row))
                    return row.get("data")
            n = ctypes.c_uint32()
            if not self.peek(self.handle,None,0,None,ctypes.byref(n),None):
                raise RuntimeError("mpv IPC disconnected")
            if n.value:
                self.buf += self.pipe.read(min(n.value,8192))
            else:
                time.sleep(.01)
        raise TimeoutError(args)

    def get(self, k):
        return self.cmd("get_property",k,allow_error=True)

    def wait(self, fn, seconds=25):
        limit = time.monotonic()+seconds
        while time.monotonic() < limit:
            if self.proc.poll() is not None:
                raise RuntimeError("mpv exited unexpectedly")
            v = fn()
            if v is not None:
                return v
            time.sleep(.04)
        raise RuntimeError(("missing receipt", self.get("video-frame-info")))

    def sample(self, at, decoder, associated=True):
        def check():
            t = self.get("time-pos")
            if t is None or abs(t-at)>1e-5 or self.get("seeking"):
                return None
            f = self.get("video-frame-info") or {}
            if (f.get(P+"el-associated") is not associated or
                not f.get(P+"mapped-metadata") or not f.get(P+"bl-rpu-buffer") or
                f.get(P+"el-type-signaled")!="FEL" or
                f.get(P+"bl-decoder")!=decoder or
                f.get(P+"el-decoder")!=(decoder if associated else None)):
                return None
            fmt="p010le" if decoder=="d3d11va-copy" else "yuv420p10le"
            assert f.get(P+"bl-decoder-surface")==fmt, f
            assert f.get(P+"el-decoder-surface")== (fmt if associated else None), f
            return {"pts":t,"frame":f,"preference":self.get("hwdec")}
        return self.wait(check)

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--mpv",type=pathlib.Path,required=True)
    p.add_argument("--fixture",type=pathlib.Path,required=True,
                   help="provided synthetic single-track P7 FEL (10-bit), duration > 3s")
    p.add_argument("--output",type=pathlib.Path,required=True,help="fresh log directory")
    a=p.parse_args()
    if os.name!="nt": raise SystemExit("Windows only")
    mpv=a.mpv.resolve(strict=True)
    clip=a.fixture.resolve(strict=True)
    out=a.output.resolve()
    if out.exists():raise FileExistsError(out)
    out.mkdir()
    cases=[
      ("software",["--hwdec=no"],"software"),
      ("hardware",["--hwdec=d3d11va-copy"],"d3d11va-copy"),
      ("disabled-hevc",["--hwdec=d3d11va-copy","--hwdec-codecs=av1"],"software"),
    ]
    receipt=[]
    def save(case,r):
        receipt.append({"case":case,**r})
        (out/"receipt.json").write_text(json.dumps(receipt,indent=2),encoding="utf8")
        print(case,r["pts"],r["frame"][P+"bl-decoder"],r["frame"].get(P+"el-decoder"),flush=True)
    for name,opts,d in cases:
        with Session(mpv,clip,out/name,opts) as s:
            s.wait(lambda: True if s.get("vo-configured") else None)
            for at in (1.,2.,3.):
                s.cmd("seek",at,"absolute+exact")
                save(name,s.sample(at,d))
        pairs=re.findall(r"associated BL/EL au=(\d+)/(\d+) pts=([\d.\-]+)/([\d.\-]+)",
                         (out/name/"engine.log").read_text(errors="replace"))
        assert pairs and all(a==b and float(c)==float(d) for a,b,c,d in pairs),pairs
    with Session(mpv,clip,out/"switch",["--hwdec=no"]) as s:
        s.wait(lambda: True if s.get("vo-configured") else None)
        s.cmd("seek",2,"absolute+exact")
        save("switch-software",s.sample(2,"software"))
        s.cmd("set_property","hwdec","d3d11va-copy")
        save("switch-hardware",s.sample(2,"d3d11va-copy"))
        s.cmd("set_property","hwdec","no")
        save("switch-software-restored",s.sample(2,"software"))
        s.cmd("vf","add","@qa-el-off:format=dolbyvision=yes:enhancement-layer=no")
        s.cmd("seek",2,"absolute+exact")
        save("el-disabled",s.sample(2,"software",False))
    print("PASS 13 exact frame samples (offscreen decode receipt; no display)")
if __name__=="__main__":
    main()
