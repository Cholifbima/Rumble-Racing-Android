"""VU0 microcode dump -> native NEON C++ (straight-line programs, static pipeline timing).
python -I tools/vu0gen.py DUMP OUT.inl   (output holds translated game code: do not commit or share)"""
import sys,struct,copy
code=open(sys.argv[1],'rb').read()
ENTRIES=[0,0x80,0x100,0x160,0x1a8,0x228,0x2c0,0x318,0x358,0x3b8,0x848,0xa00,0xad0]
class No(Exception): pass
n=0; out=[]; ind=1
def emit(s): out.append('    '*ind+s)
def new(expr,t='F'):
    global n; n+=1; emit(f'const {t} v{n} = {expr};'); return f'v{n}'
class S:
    def __init__(s): s.r={};s.clean={0};s.norm={};s.dirty=set();s.vi={0:0};s.vid=set();s.ready={};s.cyc=0;s.fm=[];s.q=None;s.pend=None;s.qd=False
    def copy(s): return copy.deepcopy(s)
def raw(s,r):
    if r not in s.r: s.r[r]='ONE' if r==0 else new('c->vu0_acc' if r=='acc' else f'c->vu0_vf[{r}]')
    return s.r[r]
def op(s,r):
    x=raw(s,r)
    if r in s.clean: return x
    if r not in s.norm: s.norm[r]=new(f'norm({x})')
    return s.norm[r]
def put(s,r,v,dest,clean):
    if r==0 or not dest: return
    if dest!=15:
        old=raw(s,r); clean=clean and r in s.clean
        v=new(f'sel<{dest}>({v}, {old})')
    s.r[r]=v; s.norm.pop(r,None); s.dirty.add(r); (s.clean.add if clean else s.clean.discard)(r)
def qval(s):
    if s.pend and s.pend[0]<=s.cyc: s.q=s.pend[1]; s.pend=None; s.qd=True
    if s.q is None: s.q=new('vdupq_n_f32(normq(c->vu0_q))')
    return s.q
L=lambda c:1<<(3-c)
def udec(u):
    """-> kind, dest, fs, ft, target reg, rhs, reads"""
    o=u&63; d,ft,fs,fd=u>>21&15,u>>16&31,u>>11&31,u>>6&31
    if o<0x3c: a,tgt=o,fd
    else:
        a=(u&3)|(u>>4&0x7c); tgt='acc'
        if a in(0x2f,0x30): return None
        if a==0x1d: return ('ABS',d,fs,ft,ft,None,[(fs,d)])
        if 0x10<=a<0x18 or a==0x1f: raise No('upper')
    if a<0x1c: k=['ADD','SUB','MADD','MSUB','MAX','MINI','MUL'][a>>2]; rhs=('bc',a&3); rd=[(fs,d),(ft,L(a&3))]
    elif a>=0x28: k={0x28:'ADD',0x29:'MADD',0x2a:'MUL',0x2b:'MAX',0x2c:'SUB',0x2d:'MSUB',0x2e:'OP',0x2f:'MINI'}[a]; rhs=('v',); rd=[(fs,d),(ft,14 if a==0x2e else d)]
    else:
        k={0x1c:'MUL',0x20:'ADD',0x21:'MADD',0x24:'SUB',0x25:'MSUB'}.get(a)
        if not k: raise No('upper i')
        rhs=('q',); rd=[(fs,d)]
    if k=='OP': k='OPMULA' if tgt=='acc' else 'OPMSUB'
    return k,d,fs,ft,tgt,rhs,rd
def ldec(l):
    if l in(0,0x8000033c): return ('NOP',)
    o=l>>25; t,s,d=l>>16&31,l>>11&31,l>>21&15
    if o==8: return ('IADDIU',t&15,s&15,(l&0x7ff)|(l>>10&0x7800))
    if o==0x1a: return ('FMAND',t&15,s&15)
    if o==0x29: i=l&0x7ff; return ('IBNE',t&15,s&15,i-(0x800 if i&0x400 else 0))
    if o==0x40 and l&63>=0x3c:
        k=(l&3)|(l>>4&0x7c)
        if k==0x30: return ('MOVE',t,s,d)
        if k==0x31: return ('MR32',t,s,d)
        if k==0x38: return ('DIV',s,l>>21&3,t,l>>23&3)
        if k==0x3b: return ('WAITQ',)
    raise No(f'lower {l:08x}')
def pair(s,pc):
    """executes one pair; returns (branch target or None, condition)"""
    l,u=struct.unpack_from('<II',code,pc)
    if u>>31 or u&0x18000000: raise No('bits')
    U=udec(u); W=ldec(l); reads=list(U[6]) if U else []
    if W[0] in('MOVE','MR32'): reads.append((W[2],W[3] if W[0]=='MOVE' else 15))
    if W[0]=='DIV': reads+=[(W[1],L(W[2])),(W[3],L(W[4]))]
    for r,m in reads:
        for c in range(4):
            if m&L(c): s.cyc=max(s.cyc,s.ready.get((r,c),0))
    if W[0] in('DIV','WAITQ') and s.pend: s.cyc=max(s.cyc,s.pend[0])
    br=None; uw=None; lw=None
    if U:
        k,d,fs,ft,tgt,rhs,_=U
        if d:
            a=op(s,fs)
            flags=k not in('MAX','MINI','ABS')
            if k=='ABS': v=new(f'vabsq_f32({a})')
            elif k in('OPMULA','OPMSUB'):
                v=new(f'vmulq_f32(yzx({a}), zxy({op(s,ft)}))')
                if k=='OPMSUB': v=new(f'vsubq_f32({op(s,"acc")}, {v})')
            else:
                b=op(s,ft) if rhs[0]=='v' else qval(s) if rhs[0]=='q' else f'vdupq_laneq_f32({op(s,ft)}, {rhs[1]})'
                if k in('MADD','MSUB'):
                    p=new(f'vmulq_f32({a}, {b})'); v=new(f'v{"add" if k=="MADD" else "sub"}q_f32({op(s,"acc")}, {p})')
                elif k in('MAX','MINI'): v=new(f'pick{k}({a}, {b})')
                else: v=new(f'v{k.lower()}q_f32({a}, {b})')
            uw=(tgt,v,d)
            if flags:
                ex=None
                if k=='OPMSUB': ex=lambda c,A=op(s,'acc'),X=a,Y=op(s,ft):(A,f'-{X}[{(1,2,0)[c]}]',f'{Y}[{(2,0,1)[c]}]')
                elif k in('MADD','MSUB'): ex=lambda c,A=op(s,'acc'),X=a,Y=b,m='-' if k=='MSUB' else '':(A,f'{m}{X}[{c}]',f'{Y}[{c}]')
                s.fm.append((s.cyc,v,d,ex))
    up=uw[0] if uw else None
    if W[0] in('MOVE','MR32'):
        x=raw(s,W[2]); cl=W[2] in s.clean
        if W[0]=='MR32': x=new(f'vextq_f32({x}, {x}, 1)')
        if W[1]!=up: lw=(W[1],x,W[3],cl)
    elif W[0]=='DIV':
        if s.pend: qval(s)
        x=new(f'divide({op(s,W[1])}, {W[2]}, {op(s,W[3])}, {W[4]})'); s.pend=(s.cyc+7,x)
    elif W[0]=='WAITQ' and s.pend: qval(s)
    elif W[0]=='IADDIU':
        if W[2]!=0: raise No('iaddiu')
        s.vi[W[1]]=W[3]; s.vid.add(W[1]); s.lastvi=(W[1],s.cyc)
    elif W[0]=='FMAND':
        m=s.vi.get(W[2]); f=[x for x in s.fm if x[0]+4<=s.cyc]
        if not isinstance(m,int) or m&~255 or not f: raise No('fmand')
        _,v,d,ex=f[-1]; t=[]
        for c in range(4):
            if ex and d&L(c) and m&(L(c)*17):
                A,X,Y=ex(c); t.append(f'(mac({A}[{c}], {X}, {Y}, {L(c)}u) & {m}u)'); continue
            if d&L(c) and m&L(c): t.append(f'(vgetq_lane_f32({v}, {c}) == 0.0f ? {L(c)}u : 0u)')
            if d&L(c) and m&L(c)<<4: t.append(f'(vgetq_lane_u32(vreinterpretq_u32_f32({v}), {c}) >> 31 << {4+3-c})')
        s.vi[W[1]]=new(' | '.join(t) or '0u','uint32_t'); s.vid.add(W[1])
    elif W[0]=='IBNE':
        if getattr(s,'lastvi',(0,-9))[1]==s.cyc-1 and s.lastvi[0] in W[1:3]: raise No('branch backup')
        a,b=s.vi.get(W[1]),s.vi.get(W[2])
        if a is None or b is None: raise No('vi')
        br=((pc+8+W[3]*8)&0xfff,f'{a} != {b}')
    done=s.cyc+4
    def wr(x):
        if x[0] not in(0,'acc'):
            for c in range(4):
                if x[2]&L(c): s.ready[(x[0],c)]=done
    if lw: put(s,*lw); wr(lw)
    if uw: put(s,uw[0],uw[1],uw[2],True); wr(uw)
    s.cyc+=1
    return br,u>>30&1
def finish(s,pc):
    for r in sorted(s.dirty,key=str): emit(('c->vu0_acc' if r=='acc' else f'c->vu0_vf[{r}]')+f' = {s.r[r]};')
    for r in sorted(s.vid):
        if r: emit(f'c->vi[{r}] = uint16_t({s.vi[r]});')
    if s.pend: s.q=s.pend[1]; s.qd=True
    if s.qd: emit(f'c->vu0_q = vgetq_lane_f32({s.q}, 0);')
    emit(f'return 0x{pc&0xfff:x};')
def trace(s,pc,depth=0):
    global ind
    for _ in range(600):
        if pc>=len(code): pc=0
        br,e=pair(s,pc); pc+=8
        if e:
            if br: raise No('e+b')
            b2,_=pair(s,pc&0xfff); 
            if b2: raise No('b in e')
            return finish(s,pc+8)
        if br:
            b2,e2=pair(s,pc); pc+=8
            if b2 or e2: raise No('delay slot')
            if br[0]<pc: raise No('loop')
            if depth>24: raise No('depth')
            emit(f'if ({br[1]})'); emit('{'); ind+=1; trace(s.copy(),br[0],depth+1); ind-=1; emit('}')
    raise No('long')
h=1469598103934665603
for b in code: h=(h^b)*1099511628211&(1<<64)-1
final=['// Generated by tools/vu0gen.py from the game\'s own microcode. Do not commit or share.',f'constexpr uint64_t kCodeHash = 0x{h:016x}ull;']
ok=[]
for e in ENTRIES:
    out=[];n=0;ind=1
    try: trace(S(),e)
    except No as x: print(f'{e:x}: skipped, {x}'); continue
    final+=[f'__attribute__((noinline)) uint32_t program_{e:x}(R5900Context *c)','{']+out+['}']; ok.append(e); print(f'{e:x}: {len(out)} lines')
final+=['constexpr Program kPrograms[] = {']+[f'    {{0x{e:x}, program_{e:x}}},' for e in ok]+['};']
open(sys.argv[2],'w',newline='\n').write('\n'.join(final)+'\n')
