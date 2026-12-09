from pathlib import Path
import sys
fixtures,root=map(Path,sys.argv[1:])
(root/"archive").mkdir(parents=True,exist_ok=True)
(root/"json").mkdir(parents=True,exist_ok=True)
for path in fixtures.glob("*.ghx"):
    if path.stat().st_size>131071:continue
    data=path.read_bytes()
    for mode in (0,1):(root/"archive"/f"{path.stem}-{mode}").write_bytes(bytes([mode])+data)
for mode in range(5):
    for i,token in enumerate([b"[0,0,0]",b"[-1e20,2,1.25e-10]",b"[1,0,0,{\"x\":[1,2]}]",b"[[0,[[\"Hey!\",\"1\",\"\"]]]]",b"{\"x\":1,\"x\":2}",b"[0,0,0,\"\\uD800\"]",b"[1e9999,0,0]"]):
        (root/"json"/f"{mode}-{i}").write_bytes(bytes([mode])+token)
