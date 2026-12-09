"""Measure bounded disk vs resident section timeline on one verified chart."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--bin",type=Path,required=True)
    p.add_argument("--out",type=Path,required=True)
    p.add_argument("--sections",type=int,default=1000000)
    a=p.parse_args()
    if not 1<=a.sections<=10000000:
        p.error("synthetic section count must be 1..10000000")
    a.out.mkdir(parents=True,exist_ok=False)
    source=a.out/"chart.json"; archive=a.out/"chart.ghx"
    notes=0; at=0; bpm=120
    with source.open("w",encoding="utf-8") as out:
        out.write('{"song":{"song":"section scale","bpm":120,"keyCount":4,"notes":[')
        for i in range(a.sections):
            sec={"sectionNotes":[],"mustHitSection":bool(i%2),"sectionBeats":4}
            if i%16==0:
                bpm=120 if i%32==0 else 150
                sec.update(changeBPM=True,bpm=bpm)
            # Sparse individual notes isolate the section-index footprint.
            if i%1024==0 or i==a.sections-1:
                sec["sectionNotes"].append([at,i%8,0]);notes+=1
            if i: out.write(",")
            out.write(json.dumps(sec,separators=(",",":")))
            at+=240000//bpm
        out.write("]}}")
    report={"sections":a.sections,"notes":notes,"status":"incomplete","modes":{}}
    try:
        subprocess.run([str((a.bin/"ghx-edit").resolve()),str(source.resolve()),"import-json",str(archive.resolve()),"--profile","fast","--section-rows","128"],check=True)
        report["archive_bytes"]=archive.stat().st_size
        def file_hash():
            h=hashlib.sha256()
            with archive.open("rb") as f:
                for block in iter(lambda:f.read(1<<20),b""):h.update(block)
            return h.hexdigest()
        report["archive_sha256"]=file_hash()
        for name in ("resident","disk"):
            rss=a.out/(name+".rss")
            cmd=["/usr/bin/time","-f","%M","-o",str(rss),str((a.bin/"ghx-paged-play").resolve()),
                 str(archive.resolve()),"--admission-only","--verify-ordinals","--verify-timeline",
                 "--section-metadata-mib","2048" if name=="resident" else "1","--gameplay-index-bytes","0"]
            if name=="disk":cmd.append("--disk-sections")
            result=json.loads(subprocess.check_output(cmd,text=True))
            result["peak_rss_kib"]=int(rss.read_text().strip())
            report["modes"][name]=result
            assert result["verified_notes"]==notes and result["sections"]==a.sections
            assert result["disk_sections"]==(name=="disk")
            assert result["verified_ordinals"]==sorted({0,notes-1})
            assert result["timeline_samples"]>0 and len(result["timeline_sha256"])==64
            print(json.dumps({"mode":name,**result}),flush=True)
        r,d=report["modes"]["resident"],report["modes"]["disk"]
        assert r["timeline_samples"]==d["timeline_samples"] and r["timeline_sha256"]==d["timeline_sha256"]
        assert file_hash()==report["archive_sha256"]
        report["status"]="passed"
    finally:
        (a.out/"report.json").write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")

if __name__=="__main__":main()
