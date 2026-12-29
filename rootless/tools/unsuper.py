# unsuper.py DISK OUTDIR: writes the logical partitions of an emulator's system.img
import struct,sys
f=open(sys.argv[1],'rb'); out=sys.argv[2]
f.seek(1024); e=f.read(128*128); base=None
for i in range(128):
    p=e[i*128:i*128+128]; a,b=struct.unpack_from('<QQ',p,32); n=p[56:128].decode('utf-16le').strip('\0')
    if n: print(n,a,b)
    if n=='super': base=a*512
f.seek(base+4096); g=f.read(52); magic,_,_,mx,slots,_=struct.unpack_from('<II32sIII',g); assert magic==0x616c4467
f.seek(base+4096+8192); h=f.read(256); assert struct.unpack_from('<I',h)[0]==0x414C5030
hs=struct.unpack_from('<I',h,8)[0]
t=[struct.unpack_from('<III',h,80+12*i) for i in range(2)]
f.seek(base+4096+8192+hs); T=f.read(65536)
for i in range(t[0][1]):
    p=T[t[0][0]+i*t[0][2]:]; n=p[:36].split(b'\0')[0].decode(); _,first,cnt,_=struct.unpack_from('<IIII',p,36)
    print(n,cnt)
    if not cnt: continue
    with open(f'{out}/{n}.img','wb') as o:
        for j in range(first,first+cnt):
            ns,ty,da,_=struct.unpack_from('<QIQI',T,t[1][0]+j*t[1][2])
            if ty==0:
                f.seek(base+da*512); left=ns*512
                while left: b=f.read(min(left,1<<24)); o.write(b); left-=len(b)
            else: o.write(bytes(ns*512))
