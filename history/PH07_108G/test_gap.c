#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "window.h"
static unsigned crc16(const unsigned char *p,unsigned n){
 unsigned c=0;while(n--){c^=(unsigned)*p++<<8;for(int i=0;i<8;i++)c=((c<<1)^((c&0x8000)?0x1021:0))&0xffff;}return c;
}
static void run(unsigned gap,unsigned limit,int expected){
 unsigned char raw[9*515+4096],scratch[9*512],out[9*512];size_t pos=0,used=0;
 for(unsigned j=0;j<9;j++){
  if(j==8){memset(raw+pos,255,gap/8);pos+=gap/8;}
  raw[pos++]=0xfe;
  for(unsigned k=0;k<512;k++)raw[pos+k]=(unsigned char)(k*13+j*71);
  unsigned c=crc16(raw+pos,512);pos+=512;raw[pos++]=c>>8;raw[pos++]=c;
 }
 ph107_window w;memset(out,0xa5,sizeof(out));
 assert(ph107_window_init(&w,9,0,scratch,sizeof(scratch))==PH107_STREAM_MORE);
 w.gap_limit=limit;w.inner.gap_limit=limit;
 assert(ph107_window_feed(&w,raw,pos,0,pos*8,&used)==expected);
 if(expected==PH107_STREAM_READY){
  assert(w.peak_gap==gap);
  assert(ph107_window_commit(&w,true,true,out,sizeof(out))==PH107_STREAM_READY);
  for(unsigned j=0;j<9;j++)for(unsigned k=0;k<512;k++)assert(out[j*512+k]==(unsigned char)(k*13+j*71));
 }else{
  assert(ph107_window_commit(&w,true,true,out,sizeof(out))!=PH107_STREAM_READY);
  for(unsigned i=0;i<sizeof(out);i++)assert(out[i]==0xa5);
 }
}
int main(void){
 run(4096,4096,PH107_STREAM_READY);run(4104,4096,PH107_STREAM_GAP);
 run(8192,16384,PH107_STREAM_READY);run(16384,16384,PH107_STREAM_READY);
 run(16392,16384,PH107_STREAM_GAP);
 puts("PASS: default and expanded token-gap boundaries, 8-block window rollover, exact data, fail-closed.");
}
