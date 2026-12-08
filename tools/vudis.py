"""Disassemble a VU microcode dump: python -I tools/vudis.py FILE [START [END]]"""
import sys,struct
def upper(u):
    d=''.join(c for c,b in zip('xyzw',(8,4,2,1)) if (u>>21&15)&b); ft,fs,fd=u>>16&31,u>>11&31,u>>6&31; op=u&63
    N={0:'ADD',4:'SUB',8:'MADD',12:'MSUB',16:'MAX',20:'MINI',24:'MUL'}
    X={0x1c:'MULq',0x1d:'MAXi',0x1e:'MULi',0x1f:'MINIi',0x20:'ADDq',0x21:'MADDq',0x22:'ADDi',0x23:'MADDi',0x24:'SUBq',0x25:'MSUBq',0x26:'SUBi',0x27:'MSUBi',0x28:'ADD',0x29:'MADD',0x2a:'MUL',0x2b:'MAX',0x2c:'SUB',0x2d:'MSUB',0x2e:'OPMSUB',0x2f:'MINI'}
    if op<0x1c: return f"{N[op&~3]}{'xyzw'[op&3]}.{d} f{fd},f{fs},f{ft}"
    if op<0x30: return f"{X[op]}.{d} f{fd},f{fs},f{ft}"
    if op<0x3c: return f"?{u:08x}"
    s=(u&3)|(u>>4&0x7c)
    if s<16 or 24<=s<28: return f"{N[s&~3]}A{'xyzw'[s&3]}.{d} f{fs},f{ft}"
    if s<0x18: return f"{'ITOF' if s<0x14 else 'FTOI'}{(0,4,12,15)[s&3]}.{d} f{ft},f{fs}"
    if s==0x1d: return f"ABS.{d} f{ft},f{fs}"
    if s==0x1f: return f"CLIP f{fs},f{ft}"
    if s in(0x2f,0x30): return "NOP"
    return f"{X.get(s,'?')}A.{d} f{fs},f{ft}"
def lower(l,pc):
    d=''.join(c for c,b in zip('xyzw',(8,4,2,1)) if (l>>21&15)&b); t,s,D=l>>16&31,l>>11&31,l>>6&31
    i11=(l&0x7ff)-(0x800 if l&0x400 else 0); i15=(l&0x7ff)|(l>>10&0x7800); o=l>>25; b=f"{pc+8+i11*8:x}"
    if l in(0,0x8000033c): return 'NOP'
    T={0:f"LQ.{d} f{t},{i11}(i{s&15})",1:f"SQ.{d} f{s},{i11}(i{t&15})",4:f"ILW.{d} i{t&15},{i11}(i{s})",5:f"ISW.{d} i{t&15},{i11}(i{s})",8:f"IADDIU i{t},i{s},{i15}",9:f"ISUBIU i{t},i{s},{i15}",0x10:'FCEQ',0x11:'FCSET',0x12:f'FCAND {l&0xffffff:x}',0x13:f'FCOR {l&0xffffff:x}',0x14:'FSEQ',0x15:'FSSET',0x16:f'FSAND i{t},{l&0x7ff:x}',0x17:'FSOR',0x18:f'FMEQ i{t},i{s}',0x1a:f'FMAND i{t},i{s}',0x1b:'FMOR',0x1c:'FCGET',0x20:'B '+b,0x21:f'BAL i{t},{b}',0x24:f'JR i{s}',0x25:f'JALR i{t},i{s}',0x28:f'IBEQ i{t},i{s},{b}',0x29:f'IBNE i{t},i{s},{b}',0x2c:f'IBLTZ i{s},{b}',0x2d:f'IBGTZ i{s},{b}',0x2e:f'IBLEZ i{s},{b}',0x2f:f'IBGEZ i{s},{b}'}
    if o!=0x40: return T.get(o,f'?{l:08x}')
    f=l&63
    if f<0x3c: return {0x30:f'IADD i{D},i{s},i{t}',0x31:f'ISUB i{D},i{s},i{t}',0x32:f'IADDI i{t},i{s},{D-(32 if D&16 else 0)}',0x34:f'IAND i{D},i{s},i{t}',0x35:f'IOR i{D},i{s},i{t}'}.get(f,'?')
    k=(l&3)|(l>>4&0x7c); a,e='xyzw'[l>>21&3],'xyzw'[l>>23&3]
    return {0x30:f'MOVE.{d} f{t},f{s}',0x31:f'MR32.{d} f{t},f{s}',0x34:f'LQI.{d} f{t},(i{s}++)',0x35:f'SQI.{d} f{s},(i{t}++)',0x36:f'LQD.{d} f{t},(--i{s})',0x37:f'SQD.{d} f{s},(--i{t})',0x38:f'DIV f{s}{a}/f{t}{e}',0x39:f'SQRT f{t}{e}',0x3a:f'RSQRT f{s}{a},f{t}{e}',0x3b:'WAITQ',0x3c:f'MTIR i{t},f{s}{a}',0x3d:f'MFIR.{d} f{t},i{s}',0x3e:f'ILWR.{d} i{t},(i{s})',0x3f:f'ISWR.{d} i{t},(i{s})',0x40:'RNEXT',0x41:'RGET',0x42:'RINIT',0x43:'RXOR',0x64:f'MFP.{d} f{t}',0x68:f'XTOP i{t}',0x69:f'XITOP i{t}',0x6c:f'XGKICK i{s}',0x7b:'WAITP'}.get(k,f'E{k:x} f{s}')
if __name__=='__main__':
    c=open(sys.argv[1],'rb').read(); a=int(sys.argv[2],16) if len(sys.argv)>2 else 0; b=int(sys.argv[3],16) if len(sys.argv)>3 else len(c)
    for pc in range(a,b,8):
        l,u=struct.unpack_from('<II',c,pc)
        fl=''.join(n for n,k in zip('IEMDT',range(31,26,-1)) if u>>k&1)
        print(f"{pc:4x} {fl:2} {upper(u):26} {'I='+str(struct.unpack('<f',struct.pack('<I',l))[0]) if u>>31 else lower(l,pc)}")
