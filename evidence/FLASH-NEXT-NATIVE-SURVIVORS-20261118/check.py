import hashlib,json,struct,subprocess,sys,tempfile,os
from pathlib import Path
erc_path, model, results = (Path(arg).resolve(strict=True) for arg in sys.argv[1:])
work = tempfile.TemporaryDirectory()
os.chdir(work.name)
count = 0
for p in sorted(results.glob("*.jsonl")):
    failed=[r for line in p.open() if (r:=json.loads(line)).get("flip_detected")==0]
    if not failed: continue
    shard=model/p.name[:-6]
    with shard.open("rb") as f:
        hsize=struct.unpack("<Q",f.read(8))[0]
        header=json.loads(f.read(hsize))
        for row in failed:
            name=row["name"]
            rows,cols=row["rows"],row["cols"]
            lo,hi=header[name]["data_offsets"]
            offset=8+hsize+lo
            f.seek(offset)
            original=f.read(hi-lo)
            def erc(*args):
                return subprocess.run([erc_path,*map(str,args)],capture_output=True)
            assert erc("encode",shard,offset,rows,cols,"tmp.erc").returncode==0,name
            packed=bytearray(Path("tmp.erc").read_bytes())
            assert len(packed)==row["coded"]+40+2*rows,name
            assert erc("decode","tmp.erc","clean").returncode==0,name
            assert Path("clean").read_bytes()==original,name
            start=552+6*rows
            packed[start+(len(packed)-start)//2]^=16
            Path("corrupt").write_bytes(packed)
            rc=erc("decode","corrupt","out")
            assert rc.returncode!=0,name
            count+=1
            print(name,hashlib.sha256(original).hexdigest(),rc.returncode,(rc.stderr+rc.stdout).decode().strip(),flush=True)
assert count==104,count
print("PASS native clean byte comparison and corrupted stream refusal for all 104 prototype survivors")
