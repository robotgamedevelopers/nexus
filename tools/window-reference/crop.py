#!/usr/bin/env python3
"""Sets one place of two pictures side by side, enlarged: the first on the left, the second on the right.

  crop.py <v1.png> <v2.png> <left,top,right,bottom> <out.png> [<times larger, 4>] [<scale of the pictures, 1>]

The place is in logical px, as the referee and not-yet.txt give it. Needs Python alone.
"""
import struct, sys, zlib

def rd(p):
    b=open(p,'rb').read(); i=8; d=b''
    while i<len(b):
        n,t=struct.unpack('>I4s',b[i:i+8]); c=b[i+8:i+8+n]; i+=12+n
        if t==b'IHDR': w,h,bd,ct,_,_,il=struct.unpack('>IIBBBBB',c)
        if t==b'IDAT': d+=c
    assert bd==8 and il==0 and ct in(2,6),(bd,ct,il)
    n=3 if ct==2 else 4; r=zlib.decompress(d); s=w*n; prev=bytearray(s); rows=[]
    for y in range(h):
        f=r[y*(s+1)]; l=bytearray(r[y*(s+1)+1:(y+1)*(s+1)])
        if f==1:
            for x in range(n,s): l[x]=(l[x]+l[x-n])&255
        elif f==2:
            for x in range(s): l[x]=(l[x]+prev[x])&255
        elif f==3:
            for x in range(s): l[x]=(l[x]+(((l[x-n] if x>=n else 0)+prev[x])>>1))&255
        elif f==4:
            for x in range(s):
                a=l[x-n] if x>=n else 0; b_=prev[x]; c=prev[x-n] if x>=n else 0; q=a+b_-c
                pa,pb,pc=abs(q-a),abs(q-b_),abs(q-c)
                l[x]=(l[x]+(a if pa<=pb and pa<=pc else b_ if pb<=pc else c))&255
        rows.append(l); prev=l
    return w,h,n,rows
def cut(img,box,z,s):
    w,h,n,rows=img; l,t,r,b=[v*s for v in box]; out=[]
    for y in range(t,min(b,h)):
        o=bytearray()
        for x in range(l,min(r,w)): o+=bytes(rows[y][x*n:x*n+3])*z
        out+= [o]*z
    return out
if __name__=='__main__':
    if len(sys.argv)<5: sys.exit(__doc__)
    one,two,box,to=sys.argv[1:5]; z=int(sys.argv[5]) if len(sys.argv)>5 else 4; s=int(sys.argv[6]) if len(sys.argv)>6 else 1
    box=[int(v) for v in box.split(',')]
    a=cut(rd(one),box,z,s); b=cut(rd(two),box,z,s)
    rows=[bytes(x)+b'\xff\x00\xff'*8+bytes(y) for x,y in zip(a,b)]
    w=len(rows[0])//3; raw=b''.join(b'\0'+r for r in rows)
    ch=lambda t,d: struct.pack('>I',len(d))+t+d+struct.pack('>I',zlib.crc32(t+d))
    open(to,'wb').write(b'\x89PNG\r\n\x1a\n'+ch(b'IHDR',struct.pack('>IIBBBBB',w,len(rows),8,2,0,0,0))+ch(b'IDAT',zlib.compress(raw))+ch(b'IEND',b''))
