# pack.py OUT.h ASK.png F0.png .. FN.png (ASK: F0 with its prompt, the others without): the title's lower screen (drawn by title.swift, its emblem's way up in N + 1 steps) as RGB565 for host/n3ds/title.c: the first whole, of the others the parts that move, each LZ-packed
import sys,zlib,struct
W,H=320,240
def png(f):
    b=open(f,'rb').read(); p=8; d=b''; 
    while p<len(b):
        n,t=struct.unpack('>I4s',b[p:p+8]); c=b[p+8:p+8+n]; p+=12+n
        if t==b'IHDR': w,h,bd,ct=struct.unpack('>IIBB',c[:10])
        if t==b'IDAT': d+=c
    assert (w,h,bd)==(W,H,8),(w,h,bd); s={2:3,6:4}[ct]; d=zlib.decompress(d); o=[]; prev=bytearray(w*s)
    for y in range(h):
        k=d[y*(w*s+1)]; r=bytearray(d[y*(w*s+1)+1:(y+1)*(w*s+1)])
        for i in range(w*s):
            a=r[i-s] if i>=s else 0; u=prev[i]; e=prev[i-s] if i>=s else 0
            if k==1: r[i]=r[i]+a&255
            elif k==2: r[i]=r[i]+u&255
            elif k==3: r[i]=r[i]+(a+u>>1)&255
            elif k==4:
                q=a+u-e; x,yy,z=abs(q-a),abs(q-u),abs(q-e); r[i]=r[i]+(a if x<=yy and x<=z else u if yy<=z else e)&255
        o.append([tuple(r[x*s:x*s+3]) for x in range(w)]); prev=r
    return o
B=[[0,8,2,10],[12,4,14,6],[3,11,1,9],[15,7,13,5]]
def to565(im):  # an ordered dither: 32 steps of blue show as bands in so dark a glow
    out=[]
    for y in range(H):
        for x in range(W):
            t=(B[y&3][x&3]+0.5)/16; c=im[y][x]; r=min(31,int(c[0]*31/255+t)); g=min(63,int(c[1]*63/255+t)); b=min(31,int(c[2]*31/255+t)); out.append(r<<11|g<<5|b)
    return out
def lz(b):  # a flag byte, then 8 of: a byte, or 2 bytes (length - 3 in the high 4 bits, 15: one more byte of length; distance - 1 in 12)
    o=bytearray(); i=0; n=len(b); at={}
    while i<n:
        fp=len(o); o.append(0)
        for k in range(8):
            if i>=n: break
            best=0; bd=0
            for j in reversed(at.get(bytes(b[i:i+3]),())[-64:]):
                if i-j>4096: break
                l=3; m=min(n-i,3+15+255)
                while l<m and b[j+l]==b[i+l]: l+=1
                if l>best: best,bd=l,i-j
                if best>=60: break
            if best>=3:
                o[fp]|=1<<k; l=best-3; v=(min(l,15)<<12)|(bd-1); o+=bytes((v>>8,v&255))
                if l>=15: o.append(l-15)
                step=best
            else: o.append(b[i]); step=1
            for q in range(i,i+step): at.setdefault(bytes(b[q:q+3]),[]).append(q)
            i+=step
    return bytes(o)
im=[png(f) for f in sys.argv[3:]]; ask=png(sys.argv[2])
for m in im[1:]:  # what moves by less than can be seen stays the first's
    for y in range(H):
        for x in range(W):
            if max(abs(p-q) for p,q in zip(m[y][x],im[0][y][x]))<=3: m[y][x]=im[0][y][x]
fr=[to565(m) for m in im]
def box(same):
    c=[(x,y) for y in range(H) for x in range(W) if not same(x,y)]; return min(x for x,_ in c),min(y for _,y in c),max(x for x,_ in c)+1,max(y for _,y in c)+1
logo=box(lambda x,y: all(f[y*W+x]==fr[0][y*W+x] for f in fr)); ab=box(lambda x,y: y<208 or max(abs(p-q) for p,q in zip(ask[y][x],im[0][y][x]))<=6) # (its own strip: the credits' edges differ a little from render to render)
top=max((ask[y][x] for y in range(ab[1],ab[3]) for x in range(ab[0],ab[2])),key=sum)  # the prompt's colour; how much of it each pixel has, in 16 steps
cover=[max(0,min(15,round(15*sum(a-b for a,b in zip(ask[y][x],im[0][y][x]))/max(1,sum(a-b for a,b in zip(top,im[0][y][x])))))) for y in range(ab[1],ab[3]) for x in range(ab[0],ab[2])]
cut=lambda f,b: b''.join(struct.pack('<%dH'%(b[2]-b[0]),*f[y*W+b[0]:y*W+b[2]]) for y in range(b[1],b[3]))
def step(f,b):  # only what is not the first's: 0 where it is (no pixel of the logo is black)
    v=[0 if f[y*W+x]==fr[0][y*W+x] else (f[y*W+x] or 1) for y in range(b[1],b[3]) for x in range(b[0],b[2])]; return struct.pack('<%dH'%len(v),*v)
parts=[('title_whole',lz(struct.pack('<%dH'%(W*H),*fr[0])))]+[('title_step%d'%i,lz(step(f,logo))) for i,f in enumerate(fr) if i]+[('title_ask',lz(bytes(cover)))]
if sys.argv[1].endswith('.bin'):  # for the card (title.c): its own picture in place of the program's
    at=92; where=[]; body=b''
    for _,b in parts: where.append(at+len(body)); body+=b
    d=struct.pack('<12I',len(fr),logo[0],logo[1],logo[2]-logo[0],logo[3]-logo[1],ab[0],ab[1],ab[2]-ab[0],ab[3]-ab[1],*top[:3])+struct.pack('<9I',*where)+body; h=0
    for c in d: h=(h*31+c)&0xffffffff
    open(sys.argv[1],'wb').write(b'KHT1'+struct.pack('<I',h)+d); print('title.bin',len(d)+8); sys.exit()
o=open(sys.argv[1],'w'); o.write('/* tools/n3ds/title/pack.py: made, not written */\nenum { TITLE_STEPS = %d, LOGO_X = %d, LOGO_Y = %d, LOGO_W = %d, LOGO_H = %d, ASK_X = %d, ASK_Y = %d, ASK_W = %d, ASK_H = %d, ASK_R = %d, ASK_G = %d, ASK_B = %d };\n'%(len(fr),logo[0],logo[1],logo[2]-logo[0],logo[3]-logo[1],ab[0],ab[1],ab[2]-ab[0],ab[3]-ab[1],*top))
for n,b in parts: o.write('static const unsigned char %s[%d] = {%s};\n'%(n,len(b),','.join(map(str,b))))
o.write('static const unsigned char *const title_step[] = {0,%s};\n'%','.join('title_step%d'%i for i in range(1,len(fr))))
print('logo',logo,'prompt',ab,'colour',top,'| KiB:',' '.join('%s %.1f'%(n[6:],len(b)/1024) for n,b in parts),'| in all %.0f KiB'%(sum(len(b) for _,b in parts)/1024))
