"""Register liveness across VU1 programs. python -I tools/vu1live.py DUMP
Prints what is live at each native builder's end: anything else can hold any value there."""
import sys,struct
code=open(sys.argv[1],'rb').read(); N=len(code)//8
NATIVE=[0x1428,0x1618,0xb38,0x400,0x840,0xdb0,0x24c0]
def W(pc): l,u=struct.unpack_from('<II',code,pc); return u,l
def lanes(d): return [c for c in range(4) if d&(8>>c)]
def V(r,d): return {('vf',r,c) for c in lanes(d)} if r else set()
ACC=lambda d:{('acc',0,c) for c in lanes(d)}
def upper(u):
    """reads, writes"""
    op=u&63; d=u>>21&15; ft=u>>16&31; fs=u>>11&31; fd=u>>6&31; R=set(); X=set()
    if op<0x3c:
        bc=1<<(3-(u&3))
        if op<=0x1b:
            R|=V(fs,d)|V(ft,bc); X|=V(fd,d)
            if 8<=op<=0xf: R|=ACC(d)
        elif op<=0x27:
            k={0x1c:'q',0x1d:'i',0x1e:'i',0x1f:'i',0x20:'q',0x21:'q',0x22:'i',0x23:'i',0x24:'q',0x25:'q',0x26:'i',0x27:'i'}[op]
            R|=V(fs,d)|{(k,)}; X|=V(fd,d)
            if op in(0x21,0x23,0x25,0x27): R|=ACC(d)
        elif op==0x2e: R|=V(fs,14)|V(ft,14)|ACC(14); X|=V(fd,14)
        elif op<=0x2f:
            R|=V(fs,d)|V(ft,d); X|=V(fd,d)
            if op in(0x29,0x2d): R|=ACC(d)
        else: raise SystemExit('upper %x'%u)
        if op<=0xf or 0x18<=op<=0x1c or op==0x1e or 0x20<=op<=0x2a or op in(0x2c,0x2d,0x2e): X|={('mac',)}
        return R,X
    a=u&3|u>>4&0x7c; bc=1<<(3-(u&3))
    if a<=0xf or 0x18<=a<=0x1b:
        R|=V(fs,d)|V(ft,bc); X|=ACC(d)|{('mac',)}
        if 8<=a<=0xf: R|=ACC(d)
    elif 0x10<=a<=0x17: R|=V(fs,d); X|=V(ft,d)
    elif a==0x1c or a==0x1e or 0x20<=a<=0x27:
        R|=V(fs,d)|{('q',) if a in(0x1c,0x20,0x21,0x24,0x25) else ('i',)}; X|=ACC(d)|{('mac',)}
        if a in(0x21,0x23,0x25,0x27): R|=ACC(d)
    elif a==0x1d: R|=V(fs,d); X|=V(ft,d)
    elif a==0x1f: R|=V(fs,14)|V(ft,1)|{('clip',)}; X|={('clip',)}
    elif a in(0x28,0x29,0x2a,0x2c,0x2d):
        R|=V(fs,d)|V(ft,d); X|=ACC(d)|{('mac',)}
        if a in(0x29,0x2d): R|=ACC(d)
    elif a==0x2e: R|=V(fs,14)|V(ft,14); X|=ACC(14)|{('mac',)}
    elif a in(0x2f,0x30): pass
    else: raise SystemExit('upper special %x'%u)
    return R,X
def lower(l):
    R=set();X=set(); o=l>>25; d=l>>21&15; ft=l>>16&31; fs=l>>11&31; it=ft&15; is_=fs&15; id_=l>>6&15
    I=lambda r:{('vi',r)} if r else set()
    if l in(0,0x8000033c): return R,X
    if o==0: return I(is_),V(ft,d)
    if o==1: return I(it)|V(fs,d),X
    if o==4: return I(is_),I(it)
    if o==5: return I(is_)|I(it),X
    if o in(8,9): return I(is_),I(it)
    if o==0x11: return R,{('clip',)}
    if o in(0x10,0x12,0x13): return {('clip',)},I(1)
    if o==0x1c: return {('clip',)},I(it)
    if o in(0x14,0x16,0x17): return {('status',)},I(it)
    if o in(0x18,0x1a,0x1b): return {('mac',)}|I(is_),I(it)
    if o==0x20: return R,X
    if o==0x21: return R,I(it)
    if o==0x24: return I(is_),X
    if o==0x25: return I(is_),I(it)
    if o in(0x28,0x29): return I(is_)|I(it),X
    if o in(0x2c,0x2d,0x2e,0x2f): return I(is_),X
    if o!=0x40: raise SystemExit('lower %x'%l)
    q=l&63
    if q in(0x30,0x31,0x34,0x35): return I(is_)|I(it),I(id_)
    if q==0x32: return I(is_),I(it)
    a=l&3|l>>4&0x7c; fsf=8>>(l>>21&3); ftf=8>>(l>>23&3)
    if a==0x30: return V(fs,d),V(ft,d)
    if a==0x31: return V(fs,15),V(ft,d)
    if a in(0x34,0x36): return I(is_),V(ft,d)|I(is_)
    if a in(0x35,0x37): return I(it)|V(fs,d),I(it)
    if a==0x38: return V(fs,fsf)|V(ft,ftf),{('q',)}
    if a==0x39: return V(ft,ftf),{('q',)}
    if a==0x3a: return V(fs,fsf)|V(ft,ftf),{('q',)}
    if a==0x3b: return R,X
    if a==0x3c: return V(fs,fsf),I(it)
    if a==0x3d: return I(is_),V(ft,d)
    if a==0x3e: return I(is_),I(it)
    if a==0x3f: return I(is_)|I(it),X
    if 0x40<=a<=0x43: return {('r',)}|V(fs,15),{('r',)}|V(ft,d)
    if a==0x64: return {('p',)},V(ft,d)
    if a in(0x68,0x69): return R,I(it)
    if a==0x6c: return I(is_),X
    if a in(0x70,0x71,0x72,0x73,0x74,0x75,0x76,0x78,0x79,0x7a,0x7c,0x7d,0x7e): return V(fs,15),{('p',)}
    if a==0x7b: return R,X
    raise SystemExit('lower special %x'%l)
def flow(entries):
    """reachable pairs: pc -> (reads,writes,successors); None successor = program end"""
    g={}; todo=list(entries)
    while todo:
        pc=todo.pop()
        if pc in g or pc>=len(code): continue
        g[pc]=None; u,l=W(pc); r,w=upper(u); targets=None
        if u>>31: w=w|{('i',)}
        else:
            a,b=lower(l); r=r|a; w=w|b; o=l>>25
            i=l&0x7ff; i-=0x800 if i&0x400 else 0; t=(pc+8+i*8)&0x3fff
            if o in(0x20,0x21): targets=[t]
            elif o in(0x24,0x25): targets='any'
            elif 0x28<=o<=0x2f: targets=[t,pc+16]
        g[pc]=(r,w,targets,bool(u&0x40000000)); todo.append(pc+8)
        if targets and targets!='any': todo+=targets
    return g
if __name__=='__main__':
    jal=[pc+16 for pc in range(0,len(code),8) if not W(pc)[0]>>31 and W(pc)[1]>>25 in(0x21,0x25)]
    ends=[pc+16 for pc in range(0,len(code),8) if W(pc)[0]&0x40000000 and W(pc)[0]!=0xffffffff]
    entries=sorted(set(NATIVE+[e for e in ends if e<len(code)]+[0x20,0x3e0,0x5c0,0x1258,0x2030,0x2a28,0x2248,0x1408,0x13a0,0x2228,0x27c8]+list(map(lambda x:int(x,16),sys.argv[2:]))))
    g=flow(entries)
    live={pc:frozenset() for pc in g}
    def succ(pc): # delay slots: a branch (or E bit) at pc-8 decides where pc goes
        p=g.get(pc-8); out=[]
        if p and p[3]: return ['end']
        if p and p[2]=='any': return [j for j in jal if j in g]
        if p and p[2]: return [x for x in p[2] if x in g]+([pc+8] if pc in entries and pc+8 in g else [])
        return [pc+8] if pc+8 in g else ['end']
    changed=True; atEnd=frozenset()
    while changed:
        changed=False
        atEnd=frozenset().union(*(live[e] for e in entries if e in live))
        for pc in sorted(g,reverse=True):
            r,w,_,_=g[pc]; o=set()
            for s in succ(pc): o|=atEnd if s=='end' else live[s]
            n=frozenset((o-w)|r)
            if n!=live[pc]: live[pc]=n; changed=True
    def show(s):
        d={}
        for x in sorted(s): d.setdefault(x[0]+(str(x[1]) if len(x)>1 and x[0]!='acc' else ''),[]).append('xyzw'[x[2]] if len(x)>2 else '')
        return ' '.join(k+('.'+''.join(v) if ''.join(v) else '') for k,v in d.items())
    print('entries',' '.join(map(hex,entries))); print('LIVE at any program end:',show(atEnd))
    for e in entries: print(hex(e),show(live[e]))
