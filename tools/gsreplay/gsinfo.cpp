// Summarise a GS capture: merged draw states and transfers in order.
#include "runtime/gs/gs_types.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
int main(int c,char**v){FILE*f=fopen(v[1],"rb");uint32_t h[2];std::string last;int n=0;float x0=0,y0=0,x1=0,y1=0;double z0=0,z1=0;size_t up=0;int ups=0;
auto flush=[&]{if(n)printf("D%5d %s box %.0f,%.0f-%.0f,%.0f z %.0f..%.0f\n",n,last.c_str(),x0,y0,x1,y1,z0,z1);n=0;last.clear();if(ups)printf("U bytes %zu in %d\n",up,ups);up=0;ups=0;};
while(fread(h,1,8,f)==8){std::vector<char>b(h[1]);fread(b.data(),1,h[1],f);char t[600];
 if(h[0]==1){auto*p=(GSPrimitiveBatch*)b.data();for(size_t i=0;i<h[1]/sizeof*p;++i){auto&s=p[i].state;auto&k=s.context;
  int m=snprintf(t,600,"pt%d fb %x w%u p%u m%x z %x p%u%s ts%llx sc%u,%u-%u,%u",s.prim.type,k.frame.fbp,k.frame.fbw,k.frame.psm,k.frame.fbmsk,k.zbuf.zbp,k.zbuf.psm,k.zbuf.zmask?"m":"",(unsigned long long)k.test,k.scissor.x0,k.scissor.y0,k.scissor.x1,k.scissor.y1);
  if(s.prim.tme)m+=snprintf(t+m,600-m," TEX %x w%u p%u %dx%d cb %x p%u csm%u csa%u tfx%u tcc%u cl%llx lin%d fst%d t1%llx",k.tex0.tbp0,k.tex0.tbw,k.tex0.psm,s.textureWidth,s.textureHeight,k.tex0.cbp,k.tex0.cpsm,k.tex0.csm,k.tex0.csa,k.tex0.tfx,k.tex0.tcc,(unsigned long long)k.clamp,s.linearFilter,s.prim.fst,(unsigned long long)k.tex1);
  if(s.prim.abe)m+=snprintf(t+m,600-m," AB %llx%s",(unsigned long long)k.alpha,s.pabe?"P":"");
  if(s.prim.fge)m+=snprintf(t+m,600-m," FOG");
  m+=snprintf(t+m,600-m," ta%u,%u,%u dth%llx cc%llx fba%llx iip%d scm%llx",s.texa.ta0,s.texa.aem,s.texa.ta1,(unsigned long long)s.dthe,(unsigned long long)s.colclamp,(unsigned long long)k.fba,s.prim.iip,(unsigned long long)s.scanmsk);
  if(last!=t||ups){flush();last=t;x0=y0=1e9;x1=y1=-1e9;z0=1e18;z1=-1e18;}
  if(!n&&c>2){for(int j=0;j<p[i].vertexCount;++j){auto&q=p[i].vertices[j];printf("   v %.2f,%.2f z%.0f rgba %d,%d,%d,%d st %f,%f q %f uv %d,%d fog %d\n",q.x-k.xyoffset.ofx/16.f,q.y-k.xyoffset.ofy/16.f,q.z,q.r,q.g,q.b,q.a,q.s,q.t,q.q,q.u,q.v,q.fog);}}++n;for(int j=0;j<p[i].vertexCount;++j){auto&q=p[i].vertices[j];float X=q.x-k.xyoffset.ofx/16.f,Y=q.y-k.xyoffset.ofy/16.f;if(X<x0)x0=X;if(X>x1)x1=X;if(Y<y0)y0=Y;if(Y>y1)y1=Y;if(q.z<z0)z0=q.z;if(q.z>z1)z1=q.z;}}}
/*v*/ else if(h[0]==3){if(n){int k=n;(void)k;flush();}up+=h[1];++ups;}
 else{flush();if(h[0]==2){auto*q=(GSTransferCommand*)b.data();auto&B=q->bitbltbuf;printf("T dir%u src %x w%u p%u (%u,%u) dst %x w%u p%u (%u,%u) %ux%u d%u\n",q->direction,B.sbp,B.sbw,B.spsm,q->trxpos.ssax,q->trxpos.ssay,B.dbp,B.dbw,B.dpsm,q->trxpos.dsax,q->trxpos.dsay,q->trxreg.rrw,q->trxreg.rrh,q->trxpos.dir);}
  else if(h[0]==7){auto*r=(GSPresentationRequest*)b.data();printf("PRESENT pm%llx sm%llx fb1 %llx d1 %llx fb2 %llx d2 %llx pref %d %x dst %x psm%u\n",(long long)r->pmode,(long long)r->smode2,(long long)r->dispfb1,(long long)r->display1,(long long)r->dispfb2,(long long)r->display2,r->hasPreferredSource,r->preferredSource.fbp,r->preferredDestFbp,r->preferredSource.psm);}
  else if(h[0]==6)printf("SYNC %d\n",(int)b[0]);else printf("K%u %u\n",h[0],h[1]);}}
flush();}
