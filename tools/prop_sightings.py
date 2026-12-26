# SPDX-License-Identifier: GPL-3.0-only
"""Where the props of recorded clips are in the recorded picture.

Used to find out by eye which thing a model hash is, before it goes into
src/director/prop_catalog.inc:

    py -I tools/prop_sightings.py --height 1440 CLIP.vclip ...

prints, for the first sample of each two-second block, one line per prop in view:
seconds, x and y in pixels from the middle of the picture (y up), distance, model hash.
Save the picture of the same second with `clip_inspect --dump-dir DIR --times SECONDS CLIP`
and look at that spot. One sighting is a guess; two in different places are a name.
"""
import math
import sys
from struct import unpack_from as U

def paint_len(b,o):
    n=b[o+4+1+1+1+1+2]
    return 4+4+2+1+1+16+4+12+12+4+n*4


def entity(b,o,app,paint,wheels):
    sid,mh,kind,of,ef,par,seat=U('<QQIIIQi',b,o);o+=40
    f=U('<12f',b,o);o+=48
    lay,bc=U('<QH',b,o);o+=10
    if bc:
        fb=(bc+3)//4;fl=b[o:o+fb];o+=fb
        for i in range(bc):
            x=(fl[i>>2]>>((i&3)*2))&3
            o+=5+(12 if x&1 else 6)+(12 if x&2 else 0)
    if app:
        h=b[o];o+=1
        if h:o+=4+4+4+4+24+8
    if paint:
        h=b[o];o+=1
        if h:o+=paint_len(b,o)
    if wheels:
        h=b[o];o+=1
        if h:o+=2+4+8*b[o]
    return (sid,mh,kind,ef,par,f),o


def clip(path):
    b=open(path,'rb').read();p=b.find(b'ETK4')
    if p<0:return []
    tag,ver,fl,gen,dur,kf,ac,lc,bc,tf=U('<IHHQQIIIII',b,p);o=p+44
    o+=ac*28+lc*22
    # layout: 8+2+2+ five i16
    blocks=[U('<QII',b,o+i*16) for i in range(bc)]
    out=[]
    for t,off,size in blocks:
        q=p+off;cnt=U('<I',b,q)[0];q+=4
        key,time,g,tick,sf=U('<BQQQI',b,q);q+=29
        q+=12
        h=b[q];q+=1
        if h:q+=32
        h=b[q];q+=1;cam=None
        if h:cam=U('<13f',b,q);q+=52
        n=U('<I',b,q)[0];q+=4;E=[]
        for i in range(n):
            e,q=entity(b,q,fl&1,fl&2,fl&4);E.append(e)
        out.append((time,cam,E))
    return out


def main(argv):
    height = 1440
    if argv[:1] == ["--height"]:
        height, argv = int(argv[1]), argv[2:]
    for path in argv:
        print(path)
        for time, cam, entities in clip(path):
            if not cam:
                continue
            right, up, back, pos, fov = cam[0:3], cam[3:6], cam[6:9], cam[9:12], cam[12]
            focal = height / 2 / math.tan(math.radians(fov) / 2)
            for _, model, kind, _, _, tf in entities:
                if kind != 3:
                    continue
                d = [tf[9 + k] - pos[k] for k in range(3)]
                depth = -sum(d[k] * back[k] for k in range(3))
                if depth < 0.7:
                    continue
                x = focal * sum(d[k] * right[k] for k in range(3)) / depth
                y = focal * sum(d[k] * up[k] for k in range(3)) / depth
                if abs(x) < height * 8 / 9 and abs(y) < height / 2:
                    print(f"{time / 1e6:8.2f} {x:7.0f} {y:7.0f} {depth:6.1f} m  0x{model:016x}")


if __name__ == "__main__":
    main(sys.argv[1:])
