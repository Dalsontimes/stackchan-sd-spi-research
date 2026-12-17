#include "boundary_plan.h"
#include "window.h"
#include "alignment.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t raw[270000],scratch[131072],ref[131072],out[131072];
static size_t pos,token[256];
static void bit(unsigned v){size_t i=pos++;if(v)raw[i/8]|=1u<<(7-i%8);}
static void byte(unsigned v){for(int i=7;i>=0;i--)bit((v>>i)&1);}
static size_t make(unsigned n,unsigned phase,unsigned gap){
 memset(raw,0,sizeof raw);pos=0;
 for(unsigned j=0;j<63;j++)bit(1);
 for(unsigned i=0;i<n;i++){
  unsigned g=(i%4==0)?gap:((i*13+phase)%17);
  if(i==0)g+=phase;
  if(g>4096)g=4096;
  for(unsigned j=0;j<g;j++)bit(1);
  token[i]=pos;byte(0xfe);
  for(unsigned j=0;j<512;j++){uint8_t v=(uint8_t)(i*31+j*73+(j>>3)+phase);ref[i*512+j]=v;byte(v);}
  uint16_t crc=ph107_crc16(ref+i*512,512);byte(crc>>8);byte(crc);
 }
 size_t end=pos;while(pos%8)bit(1);return end;
}
static int run(unsigned n,size_t end,bool corrupt){
 ph107_window w;size_t used,off=16,bytes=pos/8;
 assert(ph107_window_init(&w,n,63,scratch,sizeof scratch)==0);
 ph107_window_feed(&w,raw,16,63,65,&used);
 while(w.status==0){
  size_t k=ph107_boundary_transfer(&w.inner,16);
  assert(k&&k<=514&&off<bytes);
  if(k>bytes-off)k=bytes-off;
  ph107_window_feed(&w,raw+off,k,0,k*8,&used);off+=k;
  if(w.status==0)assert(used==k*8);
  if(w.status==1)assert(k*8-used<=7);
  if(off==bytes)break;
 }
 if(corrupt){assert(w.status<0);memset(out,0xa5,n*512);assert(ph107_window_commit(&w,true,true,out,sizeof out)<0);for(size_t i=0;i<n*512;i++)assert(out[i]==0xa5);return 0;}
 assert(w.status==1&&off==bytes&&w.staged==n&&w.inner.stream_bit==end);
 assert(ph107_window_commit(&w,true,true,out,sizeof out)==1);assert(!memcmp(out,ref,n*512));return 1;
}
int main(void){
 unsigned ok=0,bad=0;unsigned sizes[]={1,8,9,16,64,128,256};unsigned gaps[]={0,1,7,8,15,16,31,63,255,1023,4089};
 for(unsigned j=0;j<sizeof sizes/sizeof *sizes;j++)for(unsigned ph=0;ph<8;ph++)for(unsigned g=0;g<sizeof gaps/sizeof *gaps;g++){
  unsigned n=sizes[j];size_t end=make(n,ph,gaps[g]);ok+=run(n,end,false);
  if(g%3==0){size_t b=token[n-1]+8+4097;raw[b/8]^=1u<<(7-b%8);run(n,end,true);bad++;}
 }
 ph107_stream st;assert(ph107_stream_init(&st,8,SIZE_MAX-65536)==PH107_STREAM_STATE);
 printf("boundary synthetic valid=%u corrupted=%u; all phase residues, 1..256 blocks, gaps <=4096, no overread, CRC/output gates passed\n",ok,bad);
}
