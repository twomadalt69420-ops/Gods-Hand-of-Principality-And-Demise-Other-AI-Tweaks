#!/usr/bin/env python3
"""Fork native checkpoint conformance on all supported indexed layouts."""
import argparse
import json
import hashlib
import struct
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
            partial=Path(str(histogram_path)+".partial")
            p=json.loads(call(*args,"--force-models","--stop-after-histogram-blocks",2))
            assert p["paused"] and p["histogram_paused"] and p["histogram_blocks_scanned"]==2 and p["histogram_blocks_reused"]==0
            assert not out.exists() and not histogram_path.exists() and not trained_path.exists()
            original=partial.read_bytes()
            assert original[:8]==b"GXHP\x01\0\0\0" and len(original)==120+10288
            assert hashlib.sha256(original[:88]).digest()==original[88:120]
            assert struct.unpack_from("<Q",original,120)[0]==2
            assert hashlib.sha256(original[120:-32]).digest()==original[-32:]
            partial.write_bytes(original[:-1]+bytes([original[-1]^1]))
            call(*args,"--force-models",ok=False);assert not out.exists()
            partial.write_bytes(original+b"x")
            p=json.loads(call(*args,"--force-models","--stop-after-histogram-blocks",2))
            assert p["paused"] and p["histogram_paused"] and p["histogram_repaired_tail"]
            assert p["histogram_blocks_reused"]==2 and p["histogram_blocks_scanned"]==2
            assert partial.read_bytes().startswith(original)
            saved_partial=partial.read_bytes()
            first=json.loads(call(*args,"--force-models","--stop-after-blocks",3))
            assert not first["histogram_reused"] and first["histogram_blocks_reused"]==4
            assert first["histogram_blocks_reused"]+first["histogram_blocks_scanned"]>4 and not partial.exists()
            histogram=histogram_path.read_bytes()
            assert histogram[:8]==b"GXHT\x01\0\0\0" and len(histogram)==10360
            assert first["paused"] and not first["valid"] and first["training_started"] and first["new_blocks"]==0 and first["trained_new_blocks"]==3 and not out.exists()
            saved=trained_path.read_bytes();assert saved[:8]==b"GXNJ\x03\0\0\0"
            # Simulate the crash window after GXHT publication but before
            # retirement of the complete GXHP journal. Construct the final
            # snapshot independently from the completed histogram payload.
            total_notes,total_blocks=struct.unpack_from("<QQ",histogram,72)
            assert total_notes==limit and 4<total_blocks<=4+128
            assert saved_partial[:8]==b"GXHP\x01\0\0\0"
            assert saved_partial[8:88]==histogram[8:88]
            final_body=struct.pack("<QQ",total_blocks,total_notes)+histogram[88:-32]
            final_snapshot=final_body+hashlib.sha256(final_body).digest()
            complete_partial=saved_partial+final_snapshot
            # Valid checksum alone is insufficient: a contradictory final
            # histogram or impossible cursor must be rejected, not retired.
            wrong=bytearray(final_body)
            struct.pack_into("<Q",wrong,16,struct.unpack_from("<Q",wrong,16)[0]+1)
            bad_cursor=struct.pack("<QQ",total_blocks+1,total_notes)+final_body[16:]
            for body in (wrong,bad_cursor):
                malformed=saved_partial+body+hashlib.sha256(body).digest()
                partial.write_bytes(malformed)
                call(*args,"--force-models",ok=False)
                assert not out.exists() and partial.read_bytes()==malformed
                assert histogram_path.read_bytes()==histogram and trained_path.read_bytes()==saved
            # A matching journal survives a torn extra tail. On recovery it
            # is retired, with no additional physical histogram scans.
            partial.write_bytes(complete_partial+b"x")
            second=json.loads(call(*args,"--force-models","--stop-after-blocks",2))
            assert second["paused"] and second["trained_reused_blocks"]==3 and second["trained_new_blocks"]==2
            assert second["histogram_reused"] and second["histogram_blocks_scanned"]==0
            assert second["histogram_repaired_tail"] and not partial.exists()
            assert histogram_path.read_bytes()==histogram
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
        # GXST v1: independent canonical event bytes, native lexical preservation,
        # stage-bound v4 journals, and recovery with trained models.
        limit=2000
        src.write_bytes(source)
        stage=root/"chart.gxst";canonical=root/"canonical.gxst"
        built=json.loads(call(src,"stage-json",stage));assert built["valid"] and built["actual_notes"]==limit
        raw=stage.read_bytes()
        chart=json.loads(source);events=bytearray()
        for ordinal,section in enumerate(chart["song"]["notes"]):
            for note in section["sectionNotes"]:
                data=json.dumps(note,separators=(",",":")).encode()
                events+=struct.pack("<BIQ",0,ordinal,len(data))+data
            section["sectionNotes"]=[]
            data=json.dumps(section,separators=(",",":")).encode()
            events+=struct.pack("<BIQ",1,ordinal,len(data))+data
        sections=len(chart["song"]["notes"]);chart["song"]["notes"]=[]
        skeleton=json.dumps(chart,separators=(",",":")).encode()
        expected=b"GXST\x01\0\0\0"+hashlib.sha256(source).digest()+events+skeleton+struct.pack("<4sQQQQ32s32s",b"GXSE",40+len(events),len(skeleton),limit,sections,hashlib.sha256(events).digest(),hashlib.sha256(skeleton).digest())
        assert raw==expected
        canonical.write_bytes(expected)
        for trained in (False,True):
            flags=["--profile","fast","--block-size",8192,"--page-rows",4,"--section-rows",1,"--directory-groups",64,"--adaptive-blocks"]
            if trained:flags+=["--force-models"]
            args=[src,"import-json",out,*flags,"--checkpoint",journal,"--stage",canonical]
            first=json.loads(call(*args,"--workers",4,"--stop-after-blocks",2))
            assert first["paused"] and not out.exists() and journal.read_bytes()[:8]==b"GXNJ\x04\0\0\0"
            result=json.loads(call(*args,"--workers",1))
            assert result["valid"] and result["reused_blocks"]==2
            call(src,"import-json",plain,*flags,"--workers",1)
            ref=plain.read_bytes();assert out.read_bytes()==ref
            call(out,"export-json",export);assert export.read_bytes()==source;export.unlink();out.unlink()
            result=json.loads(call(*args,"--workers",2));assert result["new_blocks"]==0 and out.read_bytes()==ref;out.unlink()
            damaged=bytearray(expected);damaged[53]^=1;canonical.write_bytes(damaged)
            call(*args,ok=False);assert not out.exists();canonical.write_bytes(expected)
            call(src,"import-json",out,*flags,"--checkpoint",journal,ok=False)
            src.write_bytes(source+b"\n");call(*args,ok=False);src.write_bytes(source)
            journal.unlink();plain.unlink()
            if trained:
                Path(str(journal)+".trained").unlink();Path(str(journal)+".histogram").unlink()
            print(json.dumps({"stage":True,"trained":trained,"notes":limit,"verified":True}),flush=True)
        stage.unlink();canonical.unlink()
        # The native stage also preserves note whitespace and number lexemes.
        limit=3
        lexical=b'{"song":{"notes":[{"sectionNotes":[[0.00, 1, 0],[1E-2,2,0],[1,3,0]]}]}}'
        src.write_bytes(lexical)
        call(src,"stage-json",stage)
        call(src,"import-json",out,"--checkpoint",journal,"--stage",stage,"--page-rows",4)
        call(out,"export-json",export);assert export.read_bytes()==lexical
        # GXSI byte-exact independent table oracle and selective ordinal reads.
        limit=1100
        src.write_bytes(json.dumps({"song":{"notes":[
            {"sectionNotes":[],"padding":"y"*70000},
            {"sectionNotes":[],"padding":"y"*70000},
            {"sectionNotes":[[i,1,0,"x"*300] for i in range(800)]},
            {"sectionNotes":[],"padding":"y"*70000},
            {"sectionNotes":[[800+i,3,0] for i in range(300)]}
        ]}},separators=(",",":")).encode())
        ix=root/"chart.gxsi";records=root/"records.bin";stage=root/"indexed.gxst"
        call(src,"stage-json",stage)
        stage_bytes=stage.read_bytes();footer=stage_bytes[-100:]
        event_end=struct.unpack_from("<Q",footer,4)[0]
        header=struct.pack("<8sQ40s100s32sQ",b"GXSI\x01\0\0\0",len(stage_bytes),stage_bytes[:40],footer,hashlib.sha256(stage_bytes).digest(),65536)
        rows=[];expected_records=[];pos=start=40;seen=first=section=first_section=0;pending=initial=0
        while pos<event_end:
            kind,ordinal,n=struct.unpack_from("<BIQ",stage_bytes,pos);payload=stage_bytes[pos+13:pos+13+n]
            pos+=13+n
            if kind==0:
                expected_records.append(struct.pack("<II",ordinal,n)+payload);seen+=1;pending=1
            else:section+=1;pending=0
            if pos-start>=65536 or pos==event_end:
                rows.append(struct.pack("<QQQQQQBB32s",start,pos,first,seen,first_section,section,initial,pending,hashlib.sha256(stage_bytes[start:pos]).digest()))
                start=pos;first=seen;first_section=section;initial=pending
        body=header+b"".join(rows);oracle=body+struct.pack("<4sQ32s",b"GXIE",len(rows),hashlib.sha256(body).digest())
        built=json.loads(call(src,"stage-index",stage,ix,"--target-bytes",65536))
        assert built["chunks"]==len(rows)>4 and ix.read_bytes()==oracle
        assert json.loads(call(src,"verify-stage-index",stage,ix))["actual_notes"]==limit
        for trusted in (False,True):
            for a,b in ((0,1),(190,210),(799,801),(1099,1100),(0,1100),(1100,1100)):
                args=[src,"stage-records",stage,ix,a,b,records]+(["--trusted-index"] if trusted else [])
                report=json.loads(call(*args))
                assert report["actual_notes"]==b-a and records.read_bytes()==b"".join(expected_records[a:b])
                if a==0 and b==1:assert report["chunks_read"]<len(rows)
                if a==b:assert report["chunks_read"]==report["event_bytes_read"]==0
                records.unlink()
        call(src,"stage-records",stage,ix,0,1101,records,ok=False)
        bad=bytearray(oracle);bad[196+20]^=1;ix.write_bytes(bad)
        call(src,"verify-stage-index",stage,ix,ok=False);ix.write_bytes(oracle)
        first_note_row=next(row for row in rows if struct.unpack_from("<Q",row,24)[0]>0)
        damaged=bytearray(stage_bytes);damaged[struct.unpack_from("<Q",first_note_row)[0]+13]^=1
        stage.write_bytes(damaged);call(src,"stage-records",stage,ix,0,1,records,"--trusted-index",ok=False)
        assert not records.exists()
        stage.write_bytes(stage_bytes)
        # Native persistent prefix: independent chunks, including empty-section-only
        # chunks, no recompression on resume, and deterministic final bytes.
        for adaptive in (False,True):
            work=root/("prefix-adaptive" if adaptive else "prefix-fixed");fresh=root/("fresh-adaptive" if adaptive else "fresh-fixed")
            dst=root/"prefix.ghx";reference=root/"reference.ghx";expanded=root/"prefix.json"
            flags=["--stage",stage,"--stage-index",ix,"--profile","fast","--block-size",8192,"--page-rows",4,"--section-rows",1,"--directory-groups",64]
            if adaptive:flags.append("--adaptive-blocks")
            args=[src,"prefix-import",dst,*flags,"--workspace",work]
            first=json.loads(call(*args,"--workers",4,"--stop-after-chunks",2))
            assert first["paused"] and first["new_chunks"]==2 and not dst.exists()
            assert first["encoded_windows"]==first["worker_threads_started"]==0
            original={p.name:p.read_bytes() for p in work.glob("chunk-*.bin")}
            second=json.loads(call(*args,"--workers",2,"--stop-after-chunks",2))
            assert second["paused"] and second["reused_chunks"]==2 and second["new_chunks"]==2
            assert second["encoded_windows"]>2 and second["worker_threads_started"]==2
            assert all((work/name).read_bytes()==data for name,data in original.items())
            result=json.loads(call(*args))
            assert result["valid"] and result["actual_notes"]==limit and result["reused_chunks"]==4
            call(src,"prefix-import",reference,*flags,"--workspace",fresh)
            assert dst.read_bytes()==reference.read_bytes()
            call(dst,"export-json",expanded);assert expanded.read_bytes()==src.read_bytes();expanded.unlink()
            dst.unlink()
            result=json.loads(call(*args,"--workers",4));assert result["new_chunks"]==0 and result["reused_chunks"]==len(rows)
            assert result["encoded_windows"]==result["worker_threads_started"]==0
            assert dst.read_bytes()==reference.read_bytes();dst.unlink()
            # Page compression candidates can be added to an existing GXPF
            # workspace; the output must be identical to uncached finalization.
            page_first=json.loads(call(*args,"--persist-pages"))
            assert page_first["new_chunks"]==0 and page_first["new_page_candidates"]>0 and page_first["reused_page_candidates"]==0
            assert dst.read_bytes()==reference.read_bytes();dst.unlink()
            saved_pages={p.name:p.read_bytes() for p in (work/"pages").glob("*.bin")}
            assert len(saved_pages)==page_first["new_page_candidates"]
            assert {int(name.split("-")[0]) for name in saved_pages}=={0,1,2,3}
            page_again=json.loads(call(*args,"--persist-pages","--workers",4))
            assert page_again["new_page_candidates"]==0 and page_again["reused_page_candidates"]==len(saved_pages)
            assert dst.read_bytes()==reference.read_bytes();dst.unlink()
            victim=next(iter(saved_pages));page=work/"pages"/victim;original_page=saved_pages[victim]
            page.write_bytes(original_page[:-1]+bytes([original_page[-1]^1]))
            call(*args,"--persist-pages",ok=False);assert not dst.exists()
            page.unlink()
            repaired=json.loads(call(*args,"--persist-pages"))
            assert repaired["new_page_candidates"]==1 and repaired["reused_page_candidates"]==len(saved_pages)-1
            assert page.read_bytes()==original_page and dst.read_bytes()==reference.read_bytes();dst.unlink()
            assert all((work/"pages"/name).read_bytes()==data for name,data in saved_pages.items())
            pause=json.loads(call(*args,"--persist-pages","--persist-final","--stop-before-validation"))
            assert pause["paused"] and pause["final_candidate_saved"] and not dst.exists()
            final_dir=work/"final-candidate";sealed=final_dir/"chart.ghx";seal=final_dir/"seal"
            assert sealed.read_bytes()==reference.read_bytes() and len(seal.read_bytes())==112
            recovered=json.loads(call(*args,"--persist-pages","--persist-final","--workers",4))
            assert recovered["valid"] and recovered["final_candidate_reused"] and not recovered["final_candidate_saved"]
            assert recovered["new_page_candidates"]==recovered["reused_page_candidates"]==0
            assert dst.read_bytes()==reference.read_bytes()
            dst.write_bytes(b"modified");assert sealed.read_bytes()==reference.read_bytes();dst.unlink()
            saved_seal=seal.read_bytes();seal.write_bytes(saved_seal[:-1]+bytes([saved_seal[-1]^1]))
            call(*args,"--persist-final",ok=False);assert not dst.exists();seal.write_bytes(saved_seal)
            saved_archive=sealed.read_bytes();sealed.write_bytes(saved_archive[:-1]+bytes([saved_archive[-1]^1]))
            call(*args,"--persist-final",ok=False);assert not dst.exists();sealed.write_bytes(saved_archive)
            recovered=json.loads(call(*args,"--persist-final"))
            assert recovered["valid"] and recovered["final_candidate_reused"] and dst.read_bytes()==reference.read_bytes();dst.unlink()
            call(*args,"--stop-before-validation",ok=False);assert not dst.exists()
            chunk=work/"chunk-0.bin";original_chunk=chunk.read_bytes()
            chunk.write_bytes(original_chunk[:-1]+bytes([original_chunk[-1]^1]))
            call(*args,ok=False);assert not dst.exists();chunk.write_bytes(original_chunk)
            call(*args,"--block-size",8193,ok=False);assert not dst.exists()
            call(*args,"--workers",5,ok=False);assert not dst.exists()
            lock=work/"lock";lock.mkdir();call(*args,ok=False);lock.rmdir()
            reference.unlink()
            print(json.dumps({"prefix":True,"adaptive":adaptive,"notes":limit,"chunks":len(rows),"verified":True}),flush=True)
        # Exhaustive search checkpoint: ungrouped intermediates, grouped
        # candidates and trained layouts. Pause after atomic commits.
        opt=root/"opt.ghx";ref=root/"opt-reference.ghx";work=root/"optimizer"
        flags=["--block-sizes","8192","--page-targets","4","--section-targets","0,1","--group-targets","0,16","--profiles","fast","--train-models"]
        args=[src,"optimize-json",opt,*flags,"--checkpoint-workspace",work]
        p=json.loads(call(*args,"--stop-after-candidates",3))
        assert p["paused"] and p["checkpoint_saved"]==3 and not opt.exists()
        q=json.loads(call(*args,"--stop-after-candidates",2))
        assert q["paused"] and q["checkpoint_reused"]==3 and q["checkpoint_saved"]==2 and not opt.exists()
        result=json.loads(call(*args,"--workers",1))
        assert result["valid"] and result["checkpoint_reused"]==5 and result["notes"]==limit
        expected=json.loads(call(src,"optimize-json",ref,*flags,"--workers",1))
        keys=("notes","bytes","candidates","block_size","page_rows","section_rows","directory_groups","revision","base_revision","profile","adaptive","compressed_manifest")
        assert all(result[k]==expected[k] for k in keys) and opt.read_bytes()==ref.read_bytes()
        opt.unlink()
        all_cached=json.loads(call(*args))
        assert all_cached["checkpoint_saved"]==all_cached["compression_passes"]==all_cached["training_passes"]==0
        assert all_cached["checkpoint_reused"]==result["checkpoint_reused"]+result["checkpoint_saved"] and opt.read_bytes()==ref.read_bytes()
        opt.write_bytes(b"modified");opt.unlink()
        seal=work/"candidate-0"/"seal";original=seal.read_bytes()
        seal.write_bytes(original[:-1]+bytes([original[-1]^1]));call(*args,ok=False);assert not opt.exists();seal.write_bytes(original)
        stored=work/"candidate-0"/"chart.ghx";original=stored.read_bytes()
        stored.write_bytes(original[:-1]+bytes([original[-1]^1]));call(*args,ok=False);assert not opt.exists();stored.write_bytes(original)
        call(*args,"--block-sizes",8193,ok=False);assert not opt.exists()
        (work/"lock").mkdir();call(*args,ok=False);(work/"lock").rmdir()
        original=src.read_bytes();src.write_bytes(original+b"\n");call(*args,ok=False);src.write_bytes(original)
        call(*args);assert opt.read_bytes()==ref.read_bytes();opt.unlink();ref.unlink()
        print(json.dumps({"optimizer_checkpoint":True,"candidates":result["candidates"],"verified":True}),flush=True)
        # Fine-grained optimizer journals: pause within an independent
        # candidate, change worker count and recover exact bytes. Both ordinary
        # and forced trained candidates use stable GXNJ v2 at any worker count.
        for reuse in (True,False):
            opt=root/"opt-window.ghx";ref=root/"opt-window-reference.ghx";work=root/("opt-windows-reuse" if reuse else "opt-windows-independent")
            flags=["--block-sizes","8192","--page-targets","4","--section-targets","1","--group-targets","0,16","--profiles","fast","--train-models"]
            if not reuse:flags+=["--no-reuse"]
            args=[src,"optimize-json",opt,*flags,"--checkpoint-workspace",work,"--checkpoint-windows"]
            p=json.loads(call(*args,"--workers",4,"--stop-after-windows",3))
            assert p["paused"] and p["paused_inside_candidate"] and p["checkpoint_windows_saved"]==3 and p["checkpoint_saved"]==0 and not opt.exists()
            journal=work/"pending-0.native-journal"
            assert journal.read_bytes()[:8]==b"GXNJ\x02\0\0\0"
            q=json.loads(call(*args,"--workers",1,"--stop-after-windows",2))
            assert q["paused"] and q["paused_inside_candidate"] and q["checkpoint_windows_reused"]==3 and q["checkpoint_windows_saved"]==2
            assert not opt.exists()
            # Seal the conventional base and grouped candidate; then
            # pause in independent base or reused-base trained pass.
            p=json.loads(call(*args,"--workers",2,"--stop-after-candidates",2))
            assert p["paused"] and not p["paused_inside_candidate"] and p["checkpoint_saved"]==2
            p=json.loads(call(*args,"--workers",4,"--stop-after-windows",3))
            assert p["paused_inside_candidate"] and p["checkpoint_reused"]==2 and p["checkpoint_windows_saved"]==3
            if reuse:
                assert not (work/"pending-2.native-journal").exists()
                trained=work/"pending-2.native-journal.trained";histogram=work/"pending-2.native-journal.histogram"
                assert trained.is_file() and histogram.is_file()
                saved_histogram=histogram.read_bytes();saved_trained=trained.read_bytes()
                histogram.write_bytes(saved_histogram[:-1]+bytes([saved_histogram[-1]^1]))
                call(*args,ok=False);assert not opt.exists()
                histogram.write_bytes(saved_histogram)
                trained.write_bytes(saved_trained[:-1]+bytes([saved_trained[-1]^1]))
                call(*args,ok=False);assert not opt.exists()
                trained.write_bytes(saved_trained)
                p=json.loads(call(*args,"--workers",1,"--stop-after-windows",2))
                assert p["paused_inside_candidate"] and p["checkpoint_histograms_reused"]==1
                assert p["checkpoint_windows_reused"]==3 and p["checkpoint_windows_saved"]==2
            else:
                assert (work/"pending-2.native-journal").is_file()
            result=json.loads(call(*args,"--workers",2))
            assert result["valid"] and result["checkpoint_windows_reused"]>0
            call(src,"optimize-json",ref,*flags,"--workers",1)
            assert opt.read_bytes()==ref.read_bytes()
            assert (work/"pending-2.native-journal.trained").is_file()
            assert (work/"pending-2.native-journal.histogram").is_file()
            if reuse:
                assert result["checkpoint_histograms_reused"]==1
                assert not (work/"pending-2.native-journal").exists()
            opt.unlink()
            complete=json.loads(call(*args,"--workers",4))
            assert complete["valid"] and complete["checkpoint_windows_saved"]==complete["checkpoint_windows_reused"]==0
            assert complete["checkpoint_saved"]==complete["compression_passes"]==0 and opt.read_bytes()==ref.read_bytes()
            opt.unlink()
            # Opt-in migration of existing workspaces: only verified sealed
            # candidates can retire their exact journal sidecars.
            journals={p:p.read_bytes() for p in work.glob("pending-*.native-journal*") if p.is_file()}
            assert journals
            lock=Path(str(journal)+".lock");lock.mkdir()
            call(*args,"--prune-completed-journals",ok=False)
            assert not opt.exists() and all(p.read_bytes()==data for p,data in journals.items())
            lock.rmdir()
            seal=work/"candidate-0"/"seal";original_seal=seal.read_bytes()
            seal.write_bytes(original_seal[:-1]+bytes([original_seal[-1]^1]))
            call(*args,"--prune-completed-journals",ok=False)
            assert not opt.exists() and all(p.read_bytes()==data for p,data in journals.items())
            seal.write_bytes(original_seal)
            original_journal=journal.read_bytes()
            journal.write_bytes(b"not a journal")
            call(*args,"--prune-completed-journals",ok=False);assert not opt.exists()
            assert journal.read_bytes()==b"not a journal";journal.write_bytes(original_journal)
            unrelated=work/"user-data.bin";unrelated.write_bytes(b"keep")
            cleanup=json.loads(call(*args,"--prune-completed-journals"))
            assert cleanup["valid"] and cleanup["checkpoint_journals_pruned"]==len(journals)
            assert cleanup["checkpoint_journal_bytes_removed"]==sum(map(len,journals.values()))
            assert all(not p.exists() for p in journals) and unrelated.read_bytes()==b"keep"
            assert opt.read_bytes()==ref.read_bytes();opt.unlink()
            again=json.loads(call(*args,"--prune-completed-journals"))
            assert again["checkpoint_journals_pruned"]==again["checkpoint_journal_bytes_removed"]==0
            assert opt.read_bytes()==ref.read_bytes();opt.unlink();ref.unlink()
        # A histogram pause counts newly scanned physical blocks across the
        # optimizer invocation, independently of native window checkpoints.
        for reuse in (True,False):
            work=root/("opt-histogram-reuse" if reuse else "opt-histogram-independent")
            flags=["--block-sizes","8192","--page-targets","4","--section-targets","1","--group-targets","0","--profiles","fast","--train-models"]
            if not reuse:flags+=["--no-reuse"]
            args=[src,"optimize-json",opt,*flags,"--checkpoint-workspace",work,"--checkpoint-windows"]
            p=json.loads(call(*args,"--stop-after-histogram-blocks",1))
            assert p["paused"] and p["paused_inside_candidate"] and p["paused_inside_histogram"]
            assert not p["valid"] and not opt.exists()
            assert p["checkpoint_histogram_blocks_scanned"]==1 and p["checkpoint_histogram_blocks_reused"]==0
            journal=work/"pending-1.native-journal"
            partial=Path(str(journal)+".histogram.partial")
            saved=partial.read_bytes()
            assert saved[:8]==b"GXHP\x01\0\0\0" and not Path(str(journal)+".trained").exists()
            q=json.loads(call(*args,"--workers",1,"--stop-after-histogram-blocks",1))
            assert q["paused_inside_histogram"] and q["checkpoint_histogram_blocks_scanned"]==1
            assert q["checkpoint_histogram_blocks_reused"]==1 and partial.read_bytes().startswith(saved)
            assert not opt.exists()
            result=json.loads(call(*args,"--workers",4))
            assert result["valid"] and not result["paused_inside_histogram"]
            assert result["checkpoint_histogram_blocks_reused"]==2 and not partial.exists()
            call(src,"optimize-json",ref,*flags)
            assert opt.read_bytes()==ref.read_bytes()
            opt.unlink();ref.unlink()
        call(src,"optimize-json",opt,"--stop-after-histogram-blocks",1,ok=False)
        call(src,"optimize-json",opt,"--checkpoint-workspace",root/"invalid-hist-pause","--checkpoint-windows","--stop-after-histogram-blocks",1,ok=False)
        assert not opt.exists()
        # A partial candidate must retain its live journal despite cleanup.
        work=root/"opt-prune-partial";flags=["--block-sizes","8192","--page-targets","4","--section-targets","1","--group-targets","0","--profiles","fast","--no-reuse","--train-models"]
        args=[src,"optimize-json",opt,*flags,"--checkpoint-workspace",work,"--checkpoint-windows","--prune-completed-journals"]
        p=json.loads(call(*args,"--stop-after-windows",3))
        assert p["paused_inside_candidate"] and p["checkpoint_journals_pruned"]==0
        assert (work/"pending-0.native-journal").is_file()
        q=json.loads(call(*args,"--stop-after-candidates",1))
        assert q["paused"] and q["checkpoint_journals_pruned"]==1 and not (work/"pending-0.native-journal").exists()
        p=json.loads(call(*args,"--stop-after-windows",3))
        assert p["paused_inside_candidate"] and (work/"pending-1.native-journal").is_file() and not opt.exists()
        q=json.loads(call(*args))
        assert q["valid"] and q["checkpoint_journals_pruned"]==3 and not list(work.glob("pending-*.native-journal*"))
        call(src,"optimize-json",ref,*flags);assert opt.read_bytes()==ref.read_bytes()
        opt.unlink();ref.unlink()
        call(src,"optimize-json",opt,"--prune-completed-journals",ok=False)
        call(src,"optimize-json",opt,"--checkpoint-windows",ok=False)
        call(src,"optimize-json",opt,"--checkpoint-workspace",root/"invalid-window-pause","--stop-after-windows",1,ok=False)
        # Shared exact byte objects: mixed old/new workspaces, interrupted
        # save, reconstruct without the opt-in flag, and corruption rejection.
        opt=root/"shared.ghx";ref=root/"shared-reference.ghx";work=root/"optimizer-shared"
        flags=["--block-sizes","8192","--page-targets","4,8","--section-targets","1","--group-targets","0,16,64,256","--profiles","fast","--train-models"]
        args=[src,"optimize-json",opt,*flags,"--checkpoint-workspace",work]
        p=json.loads(call(*args,"--stop-after-candidates",1))
        assert p["paused"] and (work/"candidate-0"/"chart.ghx").is_file()
        p=json.loads(call(*args,"--share-candidate-objects","--stop-after-candidates",3))
        assert p["paused"] and p["checkpoint_reused"]==1 and p["checkpoint_objects_saved"]>0 and p["checkpoint_objects_reused"]>0
        assert not opt.exists()
        assert p["checkpoint_object_verify_only_passes"]==3 and p["checkpoint_object_verify_only_bytes"]>0
        assert p["checkpoint_object_inline_hash_passes"]==3
        assert p["checkpoint_object_inline_hash_bytes"]==p["checkpoint_object_verify_only_bytes"]
        first_recipes=set(work.glob("candidate-*/recipe"))
        assert len(first_recipes)==3
        assert p["checkpoint_object_inline_hash_bytes"]==sum(struct.unpack_from("<Q",r.read_bytes(),8)[0] for r in first_recipes)
        q=json.loads(call(*args,"--share-candidate-objects","--checkpoint-windows","--prune-completed-journals"))
        assert q["valid"] and q["checkpoint_object_candidates_restored"]==3 and q["checkpoint_object_bytes_reused"]>0
        assert q["checkpoint_object_verify_only_passes"]>=q["checkpoint_saved"]>0
        assert q["checkpoint_object_verify_only_bytes"]>0
        assert q["checkpoint_object_inline_hash_passes"]==q["checkpoint_saved"]
        assert q["checkpoint_object_inline_hash_bytes"]==sum(struct.unpack_from("<Q",r.read_bytes(),8)[0] for r in set(work.glob("candidate-*/recipe"))-first_recipes)
        call(src,"optimize-json",ref,*flags);assert opt.read_bytes()==ref.read_bytes()
        opt.unlink()
        recipes=sorted(work.glob("candidate-*/recipe"))
        assert recipes and all(not (p.parent/"chart.ghx").exists() for p in recipes)
        # Independent reconstruction of every GXOD byte recipe and GXOC seal.
        logical=0;refs=set()
        for recipe in recipes:
            data=recipe.read_bytes()
            assert data[:8]==b"GXOD\x01\0\0\0" and hashlib.sha256(data[:-32]).digest()==data[-32:]
            size,split=struct.unpack_from("<QQ",data,8)
            reconstructed=bytearray(data[24:32]);pos=32
            for extent in (split-8,size-split):
                while extent:
                    n=min(extent,1048576);digest=data[pos:pos+32];pos+=32
                    path=work/"objects"/(digest.hex()+".bin");chunk=path.read_bytes()
                    assert len(chunk)==n and hashlib.sha256(chunk).digest()==digest
                    reconstructed+=chunk;refs.add(path);logical+=n;extent-=n
            seal=(recipe.parent/"seal").read_bytes()
            assert pos==len(data)-32 and len(reconstructed)==size
            assert hashlib.sha256(reconstructed).digest()==seal[-64:-32]
        assert sum(p.stat().st_size for p in refs)<logical
        replay=json.loads(call(*args))
        assert replay["valid"] and replay["checkpoint_saved"]==replay["compression_passes"]==0
        assert replay["checkpoint_object_candidates_restored"]==len(recipes) and opt.read_bytes()==ref.read_bytes();opt.unlink()
        assert replay["checkpoint_object_verify_only_passes"]==replay["checkpoint_object_verify_only_bytes"]==0
        assert replay["checkpoint_object_inline_hash_passes"]==replay["checkpoint_object_inline_hash_bytes"]==0
        assert replay["checkpoint_restore_cache_hits"]==replay["checkpoint_restore_cache_peak_bytes"]==0
        for budget in (1,8<<20):
            cached=json.loads(call(*args,"--restore-object-cache-bytes",budget))
            assert cached["valid"] and cached["checkpoint_object_candidates_restored"]==len(recipes)
            assert opt.read_bytes()==ref.read_bytes() and cached["checkpoint_restore_cache_peak_bytes"]<=budget
            if budget==1:assert cached["checkpoint_restore_cache_hits"]==cached["checkpoint_restore_cache_hit_bytes"]==0
            else:assert cached["checkpoint_restore_cache_hits"]>0 and cached["checkpoint_restore_cache_hit_bytes"]>0
            opt.unlink()
        # Independent LRU/admission oracle for the real shared recipes.
        # The first grouped family has identical note-region bytes but
        # different directory suffixes. Use a deliberately small budget.
        ordered=sorted(recipes,key=lambda r:int(r.parent.name.split("-")[-1]))
        _,split=struct.unpack_from("<QQ",ordered[0].read_bytes(),8)
        budget=min(split-8,1048576)
        assert budget>0
        def cache_oracle(policy):
            retained={};held=peak=hits=hit_bytes=bypasses=bypass_bytes=0
            for recipe in ordered:
                data=recipe.read_bytes()
                size,split=struct.unpack_from("<QQ",data,8)
                offset=8;pos=32
                for extent in (split-8,size-split):
                    while extent:
                        n=min(extent,1048576);digest=data[pos:pos+32];pos+=32
                        admit=(policy=="lru" or size-8<=budget or
                               (offset+n<=split and offset-8+n<=budget))
                        if n<=budget and digest in retained:
                            assert retained.pop(digest)==n
                            retained[digest]=n;hits+=1;hit_bytes+=n
                        elif n>budget or not admit:
                            bypasses+=1;bypass_bytes+=n
                        else:
                            while retained and (held+n>budget or len(retained)>=4096):
                                held-=retained.pop(next(iter(retained)))
                            retained[digest]=n;held+=n;peak=max(peak,held)
                        offset+=n;extent-=n
                assert offset==size and pos==len(data)-32
            return hits,hit_bytes,peak,bypasses,bypass_bytes
        fields=("checkpoint_restore_cache_hits","checkpoint_restore_cache_hit_bytes","checkpoint_restore_cache_peak_bytes","checkpoint_restore_cache_bypasses","checkpoint_restore_cache_bypass_bytes")
        for policy in ("prefix","lru"):
            report=json.loads(call(*args,"--restore-object-cache-bytes",budget,"--restore-object-cache-policy",policy))
            assert report["valid"] and opt.read_bytes()==ref.read_bytes()
            assert tuple(report[k] for k in fields)==cache_oracle(policy)
            if policy=="prefix":assert report["checkpoint_restore_cache_hits"]>0 and report["checkpoint_restore_cache_bypasses"]>0
            opt.unlink()
        # Derive the exact shared leading objects independently from ordered
        # recipes. No RAM cache is required by disk-prefix recovery.
        def note_prefix(recipe):
            data=recipe.read_bytes()
            _,split=struct.unpack_from("<QQ",data,8)
            extent=split-8;pos=32;objects=[]
            while extent:
                n=min(extent,1048576)
                objects.append((data[pos:pos+32],n));pos+=32;extent-=n
            return objects
        expected_hits=expected_bytes=0;previous=[]
        for recipe in ordered:
            current=note_prefix(recipe)
            for a,b in zip(previous,current):
                if a!=b:break
                expected_hits+=1;expected_bytes+=a[1]
            previous=current
        assert expected_hits>0 and expected_bytes>0
        for cache_budget in (0,8<<20):
            report=json.loads(call(*args,"--restore-previous-prefix","--restore-object-cache-bytes",cache_budget))
            assert report["valid"] and opt.read_bytes()==ref.read_bytes()
            assert report["checkpoint_restore_prefix_hits"]==expected_hits
            assert report["checkpoint_restore_prefix_bytes"]==expected_bytes
            opt.unlink()
        call(*args,"--restore-previous-prefix","--prune-orphan-objects",ok=False)
        call(*args,"--restore-previous-prefix","--prune-completed-journals",ok=False)
        call(src,"optimize-json",opt,"--restore-previous-prefix",ok=False)
        assert not opt.exists()
        call(*args,"--restore-object-cache-policy","invalid",ok=False)
        call(src,"optimize-json",opt,"--restore-object-cache-bytes",1048576,ok=False)
        assert not opt.exists()
        recipe=recipes[0];saved=recipe.read_bytes();recipe.write_bytes(saved[:-1]+bytes([saved[-1]^1]))
        call(*args,ok=False);assert not opt.exists();recipe.write_bytes(saved)
        victim=work/"objects"/(saved[32:64].hex()+".bin");original=victim.read_bytes()
        victim.write_bytes(original[:-1]+bytes([original[-1]^1]));call(*args,ok=False);assert not opt.exists()
        call(*args,"--restore-object-cache-bytes",8<<20,ok=False);assert not opt.exists();victim.write_bytes(original)
        victim.unlink();call(*args,ok=False);assert not opt.exists()
        call(*args,"--restore-previous-prefix",ok=False);assert not opt.exists();victim.write_bytes(original)
        call(*args);assert opt.read_bytes()==ref.read_bytes();opt.unlink()
        # Safe mark/sweep: protect every referenced object and unknown file,
        # refuse corrupt or unknown candidate namespaces before deletion.
        objects=work/"objects"
        payloads=[b"unreferenced optimizer object A",b"unreferenced optimizer object B"]
        orphans=[objects/(hashlib.sha256(data).hexdigest()+".bin") for data in payloads]
        for path,data in zip(orphans,payloads):path.write_bytes(data)
        unrelated=objects/"user-data.bin";unrelated.write_bytes(b"keep")
        unknown=work/"candidate-999";unknown.mkdir()
        call(*args,"--prune-orphan-objects",ok=False);assert not opt.exists() and all(p.exists() for p in orphans)
        unknown.rmdir()
        recipe.write_bytes(saved[:-1]+bytes([saved[-1]^1]))
        call(*args,"--prune-orphan-objects",ok=False);assert not opt.exists() and all(p.exists() for p in orphans)
        recipe.write_bytes(saved)
        orphans[0].write_bytes(b"bad")
        call(*args,"--prune-orphan-objects",ok=False);assert not opt.exists() and all(p.exists() for p in orphans)
        orphans[0].write_bytes(payloads[0])
        cleaned=json.loads(call(*args,"--prune-orphan-objects"))
        assert cleaned["valid"] and cleaned["checkpoint_objects_pruned"]==2
        assert cleaned["checkpoint_object_bytes_removed"]==sum(map(len,payloads))
        assert not any(p.exists() for p in orphans) and all(p.is_file() for p in refs)
        assert unrelated.read_bytes()==b"keep" and opt.read_bytes()==ref.read_bytes();opt.unlink()
        cleaned=json.loads(call(*args,"--prune-orphan-objects"))
        assert cleaned["checkpoint_objects_pruned"]==cleaned["checkpoint_object_bytes_removed"]==0
        assert opt.read_bytes()==ref.read_bytes();opt.unlink()
        # Deliberate candidate pause must never sweep, even with the flag.
        paused=root/"optimizer-shared-paused";paused.mkdir();(paused/"objects").mkdir()
        orphan=paused/"objects"/orphans[0].name;orphan.write_bytes(payloads[0])
        p=json.loads(call(src,"optimize-json",opt,*flags,"--checkpoint-workspace",paused,"--share-candidate-objects","--prune-orphan-objects","--stop-after-candidates",1))
        assert p["paused"] and p["checkpoint_objects_pruned"]==0 and orphan.is_file() and not opt.exists()
        q=json.loads(call(src,"optimize-json",opt,*flags,"--checkpoint-workspace",paused,"--share-candidate-objects","--prune-orphan-objects"))
        assert q["valid"] and q["checkpoint_objects_pruned"]==1 and not orphan.exists()
        assert opt.read_bytes()==ref.read_bytes();opt.unlink();ref.unlink()
        call(src,"optimize-json",opt,"--prune-orphan-objects",ok=False)
        call(src,"optimize-json",opt,"--share-candidate-objects",ok=False)
        # A trusted immutable pair can read without the original source.
        src.unlink()
        call(src,"stage-records",stage,ix,1099,1100,records,"--trusted-index")
        assert records.read_bytes()==expected_records[-1];records.unlink()
        print(json.dumps({"stage_index":True,"notes":limit,"chunks":len(rows),"verified":True}),flush=True)
if __name__=="__main__":main()
