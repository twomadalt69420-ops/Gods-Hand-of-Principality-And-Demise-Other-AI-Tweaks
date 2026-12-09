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

def archive(path, notes, indexed=False, compact=False, corrupt=False, chunk=0, wrong_index=False, song_extra=None):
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
    if song_extra:manifest["chart"]["song"].update(song_extra)
    if indexed:
        if wrong_index:temporal[0]=["9999","9999","9999"]
        manifest["temporal"]=temporal
    data=json.dumps(manifest,separators=(",",":")).encode()
    if compact:data=struct.pack("<I",len(data))+zlib.compress(data)
    if corrupt:out[28]^=1
    offset=len(out);out+=data
    out+=struct.pack("<4sQQ32s",b"GHXZ" if compact else b"GHXE",offset,len(data),hashlib.sha256(data).digest())
    path.write_bytes(out)

def trained_zero_stream(size):
    # Independent rANS encoder for a zero-only column with frequencies
    # [3841, 1, ..., 1]. Every zero is encoded, not a run-length count.
    low=1<<23
    frequency=3841
    state=low
    stream=bytearray()
    for _ in range(size):
        while state>=((low>>12)<<8)*frequency:
            stream.append(state&255)
            state>>=8
        state=(state//frequency<<12)+state%frequency
    return struct.pack("<I",state)+bytes(reversed(stream))

def paged_archive(source, dest, rows=2, indexed=True, corrupt_bounds=False, revision=3, trained=False, bad_bank=False, entropy=False, wrong_bank=False, corrupt_section=False, group_width=0, corrupt_group=False):
    # Independent rev3 directory construction from a flat rev2 fixture.
    data=source.read_bytes()
    tag,offset,length,_=struct.unpack("<4sQQ32s",data[-52:])
    meta=data[offset:offset+length]
    if tag==b"GHXZ":meta=zlib.decompress(meta[4:])
    root=json.loads(meta)
    out=bytearray(data[:8])
    struct.pack_into("<I",out,4,8 if group_width else revision)
    new_offsets=[]
    for i, start in enumerate(root["blocks"]):
        end=root["blocks"][i+1] if i+1<len(root["blocks"]) else offset
        new_offsets.append(len(out))
        if revision==3:
            out+=data[start:end]
        else:
            _,codec,count,raw,stored,checksum=struct.unpack_from("<4sB3xIII32s",data,start)
            packed=data[start+52:end]
            assert len(packed)==stored
            if entropy:
                assert count>=128 and raw==15*count
                lengths=[count,2*count,2*count,2*count,count]
                streams=[trained_zero_stream(n) for n in lengths]
                assert all(len(p)<=n for p,n in zip(streams,lengths))
                packed=var(count)+b"".join(bytes([27])+var(n)+var(len(p)) for n,p in zip(lengths,streams))+b"".join(streams)
                codec=27
            elif trained:
                # Single explicit [0,0,0], section zero per block.
                # Codec 27 with independent raw column substreams.
                assert count==1 and raw==15
                cols=[b"\0",b"\0\0",b"\0\0",b"\0\0",b"\0"]
                packed=var(1)+b"".join(b"\0"+var(len(x)) for x in cols)+b"".join(cols)
                codec=27
            out+=bytes([codec])+var(count)+var(raw)+checksum+packed
    offset=len(out)
    root["blocks"]=new_offsets
    entries=[]
    for start in range(0,len(root["blocks"]),rows):
        block_offsets=root["blocks"][start:start+rows]
        bounds=root["temporal"][start:start+rows]
        if corrupt_bounds and start==0:bounds[0]=["9999","9999","9999"]
        payload=bytearray(b"PGD1")
        for a,b in zip(block_offsets,block_offsets[1:]):payload+=var(b-a)
        if indexed:
            for c in range(3):
                for b in bounds:
                    token=b[c].encode();payload+=var(len(token))+token
        packed=zlib.compress(payload)
        if len(packed)>=len(payload):packed=payload
        entries.append(struct.pack("<QQII32s",len(out),block_offsets[0],len(packed),len(payload),hashlib.sha256(packed).digest()))
        out+=packed
    directory=len(out)
    directory_bytes=b"".join(entries)
    if group_width:
        assert revision in (4,5,6,7) and group_width in (16,64,256)
        groups=[]
        for i in range(0,len(entries),group_width):
            data=bytearray()
            last=0
            for j,e in enumerate(entries[i:i+group_width]):
                pos,first,stored,raw,digest=struct.unpack("<QQII32s",e)
                if j==0:data+=var(pos)
                data+=var(first-last)+var(stored)+var(raw-stored)+digest
                last=first
            packed=zlib.compress(data)
            if len(packed)>=len(data):packed=bytes(data)
            groups.append((packed,len(data)))
        table=bytearray();relative=len(groups)*48
        for packed,raw in groups:
            table+=struct.pack("<QII32s",relative,len(packed),raw,hashlib.sha256(packed).digest())
            relative+=len(packed)
        directory_bytes=bytes(table)
        out+=table
        for i,(packed,raw) in enumerate(groups):
            if corrupt_group and i==len(groups)-1:packed=bytes([packed[0]^1])+packed[1:]
            out+=packed
    else:out+=directory_bytes
    manifest={"chart":root["chart"],"notes":root["notes"],"blocks":len(root["blocks"]),
              "page_rows":rows,"block_end":offset,"directory":directory,
              "directory_sha256":hashlib.sha256(directory_bytes).hexdigest(),"indexed":indexed}
    if group_width:manifest.update(base_revision=revision,directory_groups=group_width)
    if revision in (5,7):
        model=[3841]+[1]*255 if entropy and not wrong_bank else [1 if bad_bank else 16]*256
        manifest["models"]=[model[:] for _ in range(5)]
    if revision>=6:
        sections=manifest["chart"]["song"]["notes"]
        manifest["chart"]["song"]["notes"]=[]
        manifest["section_count"]=len(sections)
        manifest["section_rows"]=1
        manifest["section_start"]=len(out)
        section_entries=[]
        for i,section in enumerate(sections):
            raw=json.dumps([section],separators=(",",":")).encode()
            packed=zlib.compress(raw)
            if len(packed)>=len(raw):packed=raw
            section_entries.append(struct.pack("<QII32s",len(out),len(packed),len(raw),hashlib.sha256(packed).digest()))
            if corrupt_section and i==len(sections)-1:
                packed=bytes([packed[0]^1])+packed[1:]
            out+=packed
        manifest["section_directory"]=len(out)
        directory_bytes=b"".join(section_entries)
        manifest["section_directory_sha256"]=hashlib.sha256(directory_bytes).hexdigest()
        out+=directory_bytes
    raw=json.dumps(manifest,separators=(",",":")).encode()
    envelope=b"\0"+struct.pack("<Q",len(raw))+raw
    pos=len(out);out+=envelope
    out+=struct.pack("<4sQQ32s",f"GHP{8 if group_width else revision}".encode(),pos,len(envelope),hashlib.sha256(envelope).digest())
    dest.write_bytes(out)

def main():
    root=Path(sys.argv[1]);root.mkdir(parents=True,exist_ok=True)
    notes=[(0,[100,0,0]),(0,[100,0,0]),(0,[200,1,25,"Alt Animation"]),
           (2,[350,2,0]),(2,[500,4,0])]
    archive(root/"plain.ghx",notes)
    archive(root/"indexed.ghx",notes,True,True)
    archive(root/"spanning.ghx",notes,True,True,chunk=5)
    archive(root/"rev3-source.ghx",notes,True,True,chunk=1)
    paged_archive(root/"rev3-source.ghx",root/"rev3.ghx")
    paged_archive(root/"rev3-source.ghx",root/"rev4.ghx",revision=4)
    for base in (4,5,6,7):
        for width in (16,64,256):
            paged_archive(root/"rev3-source.ghx",root/f"rev8-base{base}-g{width}.ghx",revision=base,group_width=width,rows=1)
    paged_archive(root/"rev3-source.ghx",root/"rev8-corrupt-group.ghx",revision=4,group_width=16,corrupt_group=True)
    archive(root/"rev8-many-source.ghx",[(0,[i,0,0]) for i in range(70)],True,True,chunk=1)
    paged_archive(root/"rev8-many-source.ghx",root/"rev8-many.ghx",revision=4,rows=1,group_width=16)
    paged_archive(root/"rev8-many-source.ghx",root/"rev8-many-corrupt.ghx",revision=4,rows=1,group_width=16,corrupt_group=True)
    mapping=[(0,[100,0,50,"Hurt Note"]),(0,[100,4,0]),(0,[150,6,0,"Alt Animation"]),
             (1,[200,0,0]),(1,[250,4,300,"Mine"]),(1,[300,7,0,True]),
             (2,[350,1,100,"GF Sing"]),(2,[400,9,0,None])]
    for name,extra in (("normal",{}),("v1",{"format":"psych_v1"}),("asymmetric",{"keyCount":3,"playerKeyCount":5}),("inferred",{"keyCount":0})):
        archive(root/f"mapping-{name}.ghx",mapping,True,True,chunk=2,song_extra=extra)
        paged_archive(root/f"mapping-{name}.ghx",root/f"mapping-{name}-rev6.ghx",revision=6)
    rich=[{"sectionNotes":[],"mustHitSection":True,"sectionBeats":3,"altAnim":True,"foo":{"x":1}},
          {"sectionNotes":[],"mustHitSection":False,"changeBPM":True,"bpm":180,"lengthInSteps":12,"gfSection":True},
          {"sectionNotes":[],"mustHitSection":True,"sectionBeats":2.5,"changeBPM":True,"bpm":90}]
    archive(root/"mapping-rich.ghx",mapping,True,True,chunk=2,song_extra={"notes":rich,"events":[[100,[["Hey!","1",""]]]]})
    paged_archive(root/"mapping-rich.ghx",root/"mapping-rich-rev6.ghx",revision=6)
    archive(root/"mapping-native.ghx",mapping,True,True,chunk=2,song_extra={"notes":rich})
    paged_archive(root/"mapping-native.ghx",root/"mapping-native-rev6.ghx",revision=6)
    paged_archive(root/"rev3-source.ghx",root/"rev5.ghx",revision=5)
    paged_archive(root/"rev3-source.ghx",root/"rev5-bad-bank.ghx",revision=5,bad_bank=True)
    archive(root/"trained-source.ghx",[(0,[0,0,0])]*3,True,True,chunk=1)
    paged_archive(root/"trained-source.ghx",root/"rev5-trained.ghx",revision=5,trained=True)
    archive(root/"entropy-source.ghx",[(0,[0,0,0])]*384,True,True,chunk=128)
    paged_archive(root/"entropy-source.ghx",root/"rev5-entropy.ghx",revision=5,entropy=True)
    paged_archive(root/"entropy-source.ghx",root/"rev6.ghx",revision=6)
    paged_archive(root/"entropy-source.ghx",root/"rev7.ghx",revision=7,entropy=True)
    paged_archive(root/"entropy-source.ghx",root/"rev7-corrupt-unused.ghx",revision=7,entropy=True,corrupt_section=True)
    paged_archive(root/"entropy-source.ghx",root/"rev5-wrong-model.ghx",revision=5,entropy=True,wrong_bank=True)
    paged_archive(root/"rev3-source.ghx",root/"rev3-wrong-bounds.ghx",corrupt_bounds=True)
    paged_archive(root/"rev3-source.ghx",root/"rev3-unindexed.ghx",indexed=False)
    archive(root/"corrupt.ghx",notes,corrupt=True)
    archive(root/"unsupported.ghx",[(0,[100,0,0,"x",10])])
    archive(root/"wrong-index.ghx",notes,True,True,wrong_index=True)
    dense=[(0,[1000,0,0])]*10000+[(0,[999,1,100]),(0,[1100,2,0]),(2,[900,3,200])]
    archive(root/"dense.ghx",dense,True,True,chunk=257)
    archive(root/"empty.ghx",[],True,True)
    large=[(0,[1000,i%8,0]) for i in range(100000)]
    archive(root/"large.ghx",large,True,True,chunk=4096)
    archive(root/"adaptive.ghx",[(0,[1000*i,0,0]) for i in range(1,9)],True,True,chunk=2)
    song=root/"songs"/"ghx-fixture";song.mkdir(parents=True,exist_ok=True)
    shutil.copyfile(root/"indexed.ghx",song/"ghx-fixture.ghx")
    with wave.open(str(song/"Inst.wav"),"wb") as w:
        w.setnchannels(1);w.setsampwidth(1);w.setframerate(8000);w.writeframes(bytes([128])*8000)
    paged_song=root/"songs"/"ghx-sections";paged_song.mkdir(parents=True,exist_ok=True)
    paged_archive(root/"rev3-source.ghx",paged_song/"ghx-sections.ghx",revision=7)
    shutil.copyfile(song/"Inst.wav",paged_song/"Inst.wav")
    psych=root/"songs"/"ghx-psych";psych.mkdir(parents=True,exist_ok=True)
    archive(psych/"ghx-psych.ghx",notes,True,True,song_extra={
        "ghxPagedScripts":True,
        "events":[[50,[["Change Scroll Speed","0.5","0"]]],
                  [150,[["Change Scroll Speed","1","0.05"]]],
                  [250,[["Add Camera Zoom","0.01","0.02"]]]]
    })
    shutil.copyfile(song/"Inst.wav",psych/"Inst.wav")
    (psych/"events.json").write_text(json.dumps({"events":[[300,[["Change Song Name","GHX changed",""]]]]}))
    (psych/"paged.lua").write_text("""local checked = false
local diagnosed = false
local updateEntered = false
function onCreate()
    luaDebugMode = true
    if ghxPaged and ghxTotalRecords == '5' then debugPrint('GHX_LUA_ADMITTED') end
    assert(getProperty('notes.length') == 0, 'creation window must be empty')
end
function onUpdate(elapsed)
    local n = getProperty('notes.length')
    if not updateEntered then
        debugPrint('GHX_LUA_UPDATE_ENTER:', tostring(n))
        updateEntered = true
    end
    assert(type(n) == 'number', 'notes.length must be numeric')
    if not diagnosed and n ~= nil and n > 0 then
        debugPrint('GHX_LUA_WINDOW_COUNT:', tostring(n), ':', tostring(getPropertyFromGroup('notes', 0, 'ghxRecordId')))
        diagnosed = true
    end
    if checked or n == nil or n < 2 then return end
    local first, second = nil, nil
    for i = 0, getProperty('notes.length') - 1 do
        local id = getPropertyFromGroup('notes', i, 'ghxRecordId')
        if id == '0' then first = i end
        if id == '1' then second = i end
    end
    if first ~= nil and second ~= nil then
        local before = getPropertyFromGroup('notes', first, 'hitCausesMiss')
        setPropertyFromGroup('notes', first, 'hitCausesMiss', true)
        local after = getPropertyFromGroup('notes', first, 'hitCausesMiss')
        debugPrint('GHX_LUA_WINDOW_VALUES:', tostring(before), ':', tostring(after))
        if before == false and after == false and getProperty('unspawnNotes.length') == 0 then
            debugPrint('GHX_LUA_WINDOW_OK')
            checked = true
        end
    end
end
function onEvent(name, v1, v2)
    if name == 'Change Scroll Speed' then
        debugPrint('GHX_LUA_SPEED_EVENT')
        debugPrint('GHX_LUA_EVENT_WINDOW:', tostring(getProperty('notes.length')))
    end
    if name == 'Change Song Name' then debugPrint('GHX_LUA_EXTERNAL_EVENT') end
end
""",encoding="utf-8")
    # Same opt-in Psych song, now section-paged, with short sections
    # so the ordinary graphical test observes onSectionHit.
    disk_psych=root/"songs"/"ghx-disk-psych";disk_psych.mkdir(parents=True,exist_ok=True)
    sections=[{"sectionNotes":[],"mustHitSection":True,"sectionBeats":0.125,"crossFade":True},
              {"sectionNotes":[],"mustHitSection":False,"sectionBeats":0.125,"altAnim":True},
              {"sectionNotes":[],"mustHitSection":True,"sectionBeats":4,"gfSection":True}]
    archive(root/"disk-psych-source.ghx",notes,True,True,song_extra={
        "ghxPagedScripts":True,"notes":sections,
        "events":[[50,[["Change Scroll Speed","0.5","0"]]],
                  [150,[["Change Scroll Speed","1","0.05"]]],
                  [250,[["Add Camera Zoom","0.01","0.02"]]]]
    })
    paged_archive(root/"disk-psych-source.ghx",disk_psych/"ghx-disk-psych.ghx",revision=7)
    for name in ("Inst.wav","events.json"):
        shutil.copyfile(psych/name,disk_psych/name)
    script=(psych/"paged.lua").read_text(encoding="utf-8")
    (disk_psych/"paged.lua").write_text(script+"""
function onSectionHit()
    if curSection == 1 and mustHitSection == false and altAnim == true then
        debugPrint('GHX_DISK_SECTION_ONE')
    end
    if curSection == 2 and mustHitSection == true and gfSection == true then
        debugPrint('GHX_DISK_SECTION_TWO')
    end
end
""",encoding="utf-8")
    bad=root/"songs"/"ghx-multiplier";bad.mkdir(parents=True,exist_ok=True)
    archive(bad/"ghx-multiplier.ghx",notes,True,True,song_extra={
        "events":[[50,[["Change Note Multiplier","100",""]]]]
    })
    shutil.copyfile(song/"Inst.wav",bad/"Inst.wav")
if __name__=="__main__":main()
