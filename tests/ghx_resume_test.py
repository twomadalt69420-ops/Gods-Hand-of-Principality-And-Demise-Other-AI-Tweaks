#!/usr/bin/env python3
"""Fork native checkpoint conformance on all supported indexed layouts."""
import argparse
import json
import random
from pathlib import Path
import subprocess
import tempfile

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--bin",type=Path,required=True)
    a=p.parse_args()
    exe=a.bin.resolve()
    limit=400
    def call(*args,ok=True):
        r=subprocess.run([str(exe),"--max-notes",str(limit),*map(str,args)],capture_output=True,timeout=120)
        if (r.returncode==0)!=ok:
            raise RuntimeError(f"unexpected status {r.returncode}: {r.stderr!r}")
        return r.stdout
    with tempfile.TemporaryDirectory() as tmp:
        root=Path(tmp);src=root/"chart.json";out=root/"out.ghx";plain=root/"plain.ghx";journal=root/"state";export=root/"export.json"
        source=json.dumps({"song":{"song":"resume","bpm":120,"notes":[{"sectionNotes":[[i*4,i%8,i%5] for i in range(200)]},{"sectionNotes":[]},{"sectionNotes":[[800+i*4,i%8,0] for i in range(200)]}]}},separators=(",",":")).encode()
        src.write_bytes(source)
        for rev,layout in ((2,[]),(3,["--page-rows",4]),(4,["--page-rows",4,"--compact-blocks"]),(6,["--section-rows",1,"--page-rows",4]),(8,["--page-rows",4,"--directory-groups",16]),(8,["--page-rows",4,"--section-rows",1,"--directory-groups",64])):
            flags=["--profile","fast","--block-size",240,*layout]
            args=[src,"import-json",out,*flags,"--checkpoint",journal]
            first=json.loads(call(*args,"--stop-after-blocks",3))
            assert first["paused"] and not first["valid"] and first["new_blocks"]==3 and not out.exists()
            saved=journal.read_bytes()
            second=json.loads(call(*args,"--stop-after-blocks",2))
            assert second["paused"] and second["reused_blocks"]==3 and second["new_blocks"]==2
            result=json.loads(call(*args))
            assert result["valid"] and result["actual_notes"]==400 and result["reused_blocks"]==5
            call(src,"import-json",plain,*flags,"--workers",1)
            ref=plain.read_bytes()
            assert out.read_bytes()==ref and int.from_bytes(ref[4:8],"little")==rev
            call(out,"export-json",export);assert export.read_bytes()==source;export.unlink()
            call(*args,ok=False)
            out.unlink()
            result=json.loads(call(*args));assert result["new_blocks"]==0 and out.read_bytes()==ref;out.unlink()
            for truncated,reused in ((saved[:-1],2),(saved[:144]+b"\x00",0)):
                journal.write_bytes(truncated);result=json.loads(call(*args))
                assert result["reused_blocks"]==reused and result["repaired_tail"] and out.read_bytes()==ref
                out.unlink()
            journal.write_bytes(saved[:-1]+bytes([saved[-1]^1]));call(*args,ok=False);assert not out.exists()
            journal.write_bytes(saved)
            call(*args,"--workers",2,ok=False)
            call(*args,"--profile","balanced",ok=False)
            call(*args,"--block-size",241,ok=False)
            lock=root/"state.lock";lock.mkdir();call(*args,ok=False);assert lock.is_dir();lock.rmdir()
            src.write_bytes(source+b"\n");call(*args,ok=False);src.write_bytes(source)
            assert not out.exists()
            journal.unlink();plain.unlink()
            print(json.dumps({"revision":rev,"layout":layout,"notes":400,"verified":True}),flush=True)
        call(src,"import-json",out,"--checkpoint",src,ok=False)
        call(src,"import-json",out,"--stop-after-blocks",1,ok=False)
        assert not out.exists() and src.read_bytes()==source
        # V2 whole-window recovery: variable partitions, ordered commits and worker switches.
        limit=2000
        rng=random.Random(855)
        notes=[[0,1,0,"Normal"] if i//180%2==0 else [i*7,rng.randrange(4),rng.randrange(500),rng.randbytes(32).hex()] for i in range(limit)]
        source=json.dumps({"song":{"song":"resume v2","bpm":120,"notes":[{"sectionNotes":notes}]}},separators=(",",":")).encode()
        src.write_bytes(source)
        for adaptive in (False,True):
            for layout in (["--page-rows",4],["--page-rows",4,"--compact-blocks"],["--page-rows",4,"--section-rows",1,"--directory-groups",64]):
                flags=["--profile","fast","--block-size",8192,*layout]
                if adaptive:flags.append("--adaptive-blocks")
                args=[src,"import-json",out,*flags,"--checkpoint",journal]
                first=json.loads(call(*args,"--workers",4,"--stop-after-blocks",3))
                assert first["paused"] and first["new_blocks"]==3 and not out.exists()
                saved=journal.read_bytes();assert saved[:8]==b"GXNJ\x02\0\0\0"
                second=json.loads(call(*args,"--workers",2,"--stop-after-blocks",2))
                assert second["paused"] and second["reused_blocks"]==3 and second["new_blocks"]==2
                workers=1 if adaptive else 4
                result=json.loads(call(*args,"--workers",workers))
                assert result["valid"] and result["actual_notes"]==limit and result["reused_blocks"]==5
                call(src,"import-json",plain,*flags,"--workers",4)
                ref=plain.read_bytes()
                assert out.read_bytes()==ref
                call(out,"export-json",export);assert export.read_bytes()==source;export.unlink();out.unlink()
                result=json.loads(call(*args,"--workers",2))
                assert result["new_blocks"]==0 and out.read_bytes()==ref;out.unlink()
                for truncated,reused in ((saved[:-1],2),(saved[:152]+b"\x00",0)):
                    journal.write_bytes(truncated);result=json.loads(call(*args,"--workers",4))
                    assert result["reused_blocks"]==reused and result["repaired_tail"] and out.read_bytes()==ref;out.unlink()
                journal.write_bytes(saved[:-1]+bytes([saved[-1]^1]))
                call(*args,"--workers",4,ok=False);assert not out.exists()
                journal.unlink();plain.unlink()
                print(json.dumps({"adaptive":adaptive,"layout":layout,"notes":limit,"verified":True}),flush=True)

        # Complete base journal first, then interrupt the separate trained pass.
        limit=2000
        src.write_bytes(source)
        for layout in (["--page-rows",4,"--compact-blocks"],["--page-rows",4,"--section-rows",1],["--page-rows",4,"--section-rows",1,"--directory-groups",64]):
            flags=["--profile","fast","--block-size",8192,*layout]
            args=[src,"import-json",out,*flags,"--checkpoint",journal]
            base=json.loads(call(*args))
            assert base["valid"] and base["new_blocks"]>3
            out.unlink()
            trained_path=Path(str(journal)+".trained")
            histogram_path=Path(str(journal)+".histogram")
            first=json.loads(call(*args,"--force-models","--stop-after-blocks",3))
            assert not first["histogram_reused"] and first["histogram_blocks_scanned"]>3
            histogram=histogram_path.read_bytes()
            assert histogram[:8]==b"GXHT\x01\0\0\0" and len(histogram)==10360
            assert first["paused"] and not first["valid"] and first["training_started"] and first["new_blocks"]==0 and first["trained_new_blocks"]==3 and not out.exists()
            saved=trained_path.read_bytes();assert saved[:8]==b"GXNJ\x03\0\0\0"
            second=json.loads(call(*args,"--force-models","--stop-after-blocks",2))
            assert second["paused"] and second["trained_reused_blocks"]==3 and second["trained_new_blocks"]==2
            assert second["histogram_reused"] and second["histogram_blocks_scanned"]==0
            result=json.loads(call(*args,"--force-models"))
            assert result["valid"] and result["trained_reused_blocks"]==5 and result["actual_notes"]==limit
            assert result["histogram_reused"] and result["histogram_blocks_scanned"]==0
            call(src,"import-json",plain,*flags,"--force-models","--workers",1)
            ref=plain.read_bytes();assert out.read_bytes()==ref
            call(out,"export-json",export);assert export.read_bytes()==source;export.unlink();out.unlink()
            result=json.loads(call(*args,"--force-models"))
            assert result["trained_new_blocks"]==0 and out.read_bytes()==ref;out.unlink()
            trained_path.write_bytes(saved[:-1]);result=json.loads(call(*args,"--force-models"))
            assert result["repaired_tail"] and result["trained_reused_blocks"]==2 and out.read_bytes()==ref;out.unlink()
            for invalid in (histogram[:-1],histogram[:-1]+bytes([histogram[-1]^1])):
                histogram_path.write_bytes(invalid)
                call(*args,"--force-models",ok=False);assert not out.exists()
            histogram_path.unlink()
            result=json.loads(call(*args,"--force-models"))
            assert not result["histogram_reused"] and result["histogram_blocks_scanned"]>3
            assert out.read_bytes()==ref and histogram_path.read_bytes()==histogram;out.unlink()
            trained_path.write_bytes(saved[:-1]+bytes([saved[-1]^1]))
            call(*args,"--force-models",ok=False);assert not out.exists()
            histogram_path.unlink();trained_path.unlink();journal.unlink();plain.unlink()
            print(json.dumps({"trained":True,"layout":layout,"notes":limit,"verified":True}),flush=True)
if __name__=="__main__":main()
