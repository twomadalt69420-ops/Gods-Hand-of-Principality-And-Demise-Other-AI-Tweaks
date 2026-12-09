"""Independent GHX fixture generation (standard library only)."""
import hashlib
import json
from pathlib import Path
import struct
import sys
import zlib
import wave
import shutil

def var(n):
    out=bytearray()
    while n>=128:out.append((n&127)|128);n>>=7
    out.append(n)
    return bytes(out)

def zig(n):
    return 2*n if n>=0 else -2*n-1

def cross_payload(group):
    # Independent codec-19 fixture, mode 0, all numeric scales zero.
    cols=[bytearray() for _ in range(5)]
    prev_section=prev_lane=0
    prev_time=[0]*16
    for section,note in group:
        time,lane,length=note[:3]
        ctx=0
        for b in str(lane).encode():ctx=(31*ctx+b)%16
        cols[0]+=var(zig(section-prev_section));prev_section=section
        cols[1]+=b"\0"+var(zig(time-prev_time[ctx]));prev_time[ctx]=time
        cols[2]+=b"\0"+var(zig(lane-prev_lane));prev_lane=lane
        cols[3]+=b"\0"+var(zig(length))
        tail=b"" if len(note)==3 else b","+json.dumps(note[3],separators=(",",":")).encode()
        cols[4]+=var(len(tail))+tail
    header=bytearray(b"\0"+var(len(group)))
    body=bytearray()
    for col in cols:
        packed=zlib.compress(col)
        codec=1 if len(packed)<len(col) else 0
        if not codec:packed=col
        header+=bytes([codec])+var(len(col))+var(len(packed));body+=packed
    return bytes(header+body)

def archive(path, notes, indexed=False, compact=False, corrupt=False, chunk=0, wrong_index=False):
    sections=[{"sectionNotes":[],"mustHitSection":True},
              {"sectionNotes":[],"mustHitSection":False},
              {"sectionNotes":[],"mustHitSection":True}]
    out=bytearray(struct.pack("<4sI",b"GHX1",2 if indexed else 1))
    offsets=[];temporal=[]
    groups=(notes[i:i+chunk] for i in range(0,len(notes),chunk)) if chunk else (notes[:3],notes[3:])
    for group in groups:
        if not group:continue
        raw=bytearray()
        for section,note in group:
            data=json.dumps(note,separators=(",",":")).encode()
            raw+=struct.pack("<II",section,len(data))+data
        codec=19 if indexed else 1
        packed=cross_payload(group) if indexed else zlib.compress(raw)
        offsets.append(len(out))
        out+=struct.pack("<4sB3sIII32s",b"BLK1",codec,b"\0"*3,len(group),
                         len(raw),len(packed),hashlib.sha256(raw).digest())
        out+=packed
        temporal.append([str(min(n[0] for _,n in group)),str(max(n[0] for _,n in group)),
                         str(max(n[0]+max(0,n[2]) for _,n in group))])
    manifest={"chart":{"song":{"song":"GHX fixture","bpm":120,"keyCount":4,"notes":sections}},
              "blocks":offsets,"notes":len(notes)}
    if indexed:
        if wrong_index:temporal[0]=["9999","9999","9999"]
        manifest["temporal"]=temporal
    data=json.dumps(manifest,separators=(",",":")).encode()
    if compact:data=struct.pack("<I",len(data))+zlib.compress(data)
    if corrupt:out[28]^=1
    offset=len(out);out+=data
    out+=struct.pack("<4sQQ32s",b"GHXZ" if compact else b"GHXE",offset,len(data),hashlib.sha256(data).digest())
    path.write_bytes(out)

def main():
    root=Path(sys.argv[1]);root.mkdir(parents=True,exist_ok=True)
    notes=[(0,[100,0,0]),(0,[100,0,0]),(0,[200,1,25,"Alt Animation"]),
           (2,[350,2,0]),(2,[500,4,0])]
    archive(root/"plain.ghx",notes)
    archive(root/"indexed.ghx",notes,True,True)
    archive(root/"corrupt.ghx",notes,corrupt=True)
    archive(root/"unsupported.ghx",[(0,[100,0,0,"x",10])])
    archive(root/"wrong-index.ghx",notes,True,True,wrong_index=True)
    dense=[(0,[1000,0,0])]*10000+[(0,[999,1,100]),(0,[1100,2,0]),(2,[900,3,200])]
    archive(root/"dense.ghx",dense,True,True,chunk=257)
    archive(root/"empty.ghx",[],True,True)
    large=[(0,[1000,i%8,0]) for i in range(100000)]
    archive(root/"large.ghx",large,True,True,chunk=4096)
    song=root/"songs"/"ghx-fixture";song.mkdir(parents=True,exist_ok=True)
    shutil.copyfile(root/"indexed.ghx",song/"ghx-fixture.ghx")
    with wave.open(str(song/"Inst.wav"),"wb") as w:
        w.setnchannels(1);w.setsampwidth(1);w.setframerate(8000);w.writeframes(bytes([128])*8000)
if __name__=="__main__":main()
