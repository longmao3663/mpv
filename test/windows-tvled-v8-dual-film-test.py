"""Compare a local Dolby FEL movie in a DISARMED V8 build (no window, HDMI or Present).

Run beside the renderer source:
  python test/windows-tvled-v8-dual-film-test.py --root D:/code/yu-build/br_dev_dv --exe windows-tvled-v8-disarmed-dualfilm03.exe --film E:/BDMV/STREAM/00294.m2ts --skip 240
Only the checksum of carrier pixels/metadata is printed; no movie frames are exported.
"""
import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess

def main():
    a=argparse.ArgumentParser(description=__doc__)
    a.add_argument("--root",type=Path,required=True)
    a.add_argument("--exe",required=True,help="Basename of an already-built disarmed executable in qa")
    a.add_argument("--film",type=Path,required=True)
    a.add_argument("--skip",type=int,default=240)
    a.add_argument("--frames",type=int,default=4)
    args=a.parse_args()
    if not 0<=args.skip<=2880 or not 1<=args.frames<=6: a.error("skip=0..2880, frames=1..6")
    if not re.fullmatch(r"windows-tvled-v8-disarmed(?:-[A-Za-z0-9-]+)?\.exe",args.exe):a.error("disarmed QA basename required")
    root=args.root.resolve(strict=True)
    qa=root/"qa"; exe=(qa/args.exe).resolve(strict=True)
    if exe.parent!=qa.resolve(strict=True):a.error("binary must be within qa")
    shader=(Path(__file__).resolve().parent.parent/"video/out/d3d11/tvled_carrier.hlsl").resolve(strict=True)
    film=args.film.resolve(strict=True)
    sdk=(qa/"win-dv-sony-hdr-sdk/bin").resolve(strict=True)
    env=dict(os.environ); env["PATH"]=os.pathsep.join(map(str,(sdk,Path(os.environ["SystemRoot"])/"System32",os.environ["SystemRoot"])))
    print("binary",exe,"sha256",hashlib.sha256(exe.read_bytes()).hexdigest(),flush=True)
    wanted=None
    for name in ("software","d3d11va","d3d11va-copy"):
        p=subprocess.run([str(exe),"--offscreen-film-verify",str(shader),str(film),str(args.frames),
                          "--audit-skip-pairs",str(args.skip),"--film-decode",name],cwd=qa,env=env,
                         capture_output=True,timeout=135,encoding="utf8",errors="replace")
        result=p.stdout+"\n"+p.stderr
        def require(check,message):
            if not check: raise RuntimeError(name+": "+message+"\n"+result[-5000:])
        require(p.returncode==0,"offscreen render failed")
        require("PASS V8 FILM OFFSCREEN verified=%d NO HDMI NO PRESENT"%args.frames in result,"missing offscreen completion")
        rx=r"OFFSCREEN RGB8=([0-9a-f]{16}) pts=(-?\d+) packets=(\d+) Y12=(\d+)\.\.(\d+)"
        pixels=re.findall(rx,result)
        meta=re.findall(r"OFFSCREEN DM=([0-9a-f]{16}) RPU=([0-9a-f]{16}) pts=(-?\d+)",result)
        require(len(pixels)==len(meta)==args.frames,"incomplete RGB8/RPU/DM receipts")
        pts=[int(row[1]) for row in pixels]
        require(pts==[int(row[2]) for row in meta] and all(y>x for x,y in zip(pts,pts[1:])),"PTS mismatch")
        m=re.search(r"V8 BL/EL requested=(\S+) paired=(\d+) gpu_direct=(\d+)/(\d+) gpu_copy=(\d+)/(\d+) cpu_download=(\d+)/(\d+) cpu_upload=(\d+)/(\d+)",result)
        require(m and m[1]==name and int(m[2])==args.frames,"wrong decoder receipt")
        direct=tuple(map(int,m.group(3,4))); copy=tuple(map(int,m.group(5,6)))
        download=tuple(map(int,m.group(7,8))); upload=tuple(map(int,m.group(9,10)))
        both=(args.frames,args.frames);zero=(0,0)
        require(download==(both if name=="d3d11va-copy" else zero) and
                upload==(zero if name=="d3d11va" else both) and
                tuple(x+y for x,y in zip(direct,copy))==(both if name=="d3d11va" else zero),"incorrect per-layer transport")
        require(wanted is None or wanted==(pixels,meta),"per-frame RGB8/PTS/RPU/DM differs")
        wanted=(pixels,meta)
        print(name,"matched",pts,"Y12",pixels[0][3:],m.group(0),flush=True)
    print("PASS cross-mode packed-pixel/metadata/transport comparison (not HDMI)")
if __name__=="__main__":main()
