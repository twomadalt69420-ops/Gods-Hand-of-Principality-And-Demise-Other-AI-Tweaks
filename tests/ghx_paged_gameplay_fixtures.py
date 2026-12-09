from pathlib import Path
import sys
from ghx_fixtures import archive
root=Path(sys.argv[1]);root.mkdir(parents=True,exist_ok=True)
notes=[]
for i in range(12000):
    t=(i//2)*8;lane=(i//2)%8
    length=22000 if i==0 else 420 if i%137==0 else 0
    note=[t,lane,length]
    if i%173==0:note.append("Alt Animation")
    elif i%199==0:note.append("Hurt Note")
    notes.append((0,note))
archive(root/"gameplay.ghx",notes,True,True,chunk=257)
