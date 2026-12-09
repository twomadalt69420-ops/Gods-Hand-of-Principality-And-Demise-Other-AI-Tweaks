"""Independent GHX fixture generation (standard library only)."""
import hashlib
import json
from pathlib import Path
import struct
import sys
import zlib

def archive(path, notes, indexed=False, compact=False, corrupt=False):
    sections=[{"sectionNotes":[],"mustHitSection":True},
              {"sectionNotes":[],"mustHitSection":False},
              {"sectionNotes":[],"mustHitSection":True}]
    out=bytearray(struct.pack("<4sI",b"GHX1",2 if indexed else 1))
    offsets=[];temporal=[]
    for group in (notes[:3],notes[3:]):
        if not group:continue
        raw=bytearray()
        for section,note in group:
            data=json.dumps(note,separators=(",",":")).encode()
            raw+=struct.pack("<II",section,len(data))+data
        packed=zlib.compress(raw)
        offsets.append(len(out))
        out+=struct.pack("<4sB3sIII32s",b"BLK1",1,b"\0"*3,len(group),
                         len(raw),len(packed),hashlib.sha256(raw).digest())
        out+=packed
        temporal.append([str(min(n[0] for _,n in group)),str(max(n[0] for _,n in group)),
                         str(max(n[0]+max(0,n[2]) for _,n in group))])
    manifest={"chart":{"song":{"song":"GHX fixture","bpm":120,"keyCount":4,"notes":sections}},
              "blocks":offsets,"notes":len(notes)}
    if indexed:manifest["temporal"]=temporal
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
if __name__=="__main__":main()
