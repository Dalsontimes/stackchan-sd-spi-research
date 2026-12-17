#include "window.h"
#include "alignment.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static uint8_t raw[300000],expected[131072],scratch[131072],out[131072];
static size_t len, starts[256];
static void put(unsigned v){size_t b=len++;if(v)raw[b/8]|=1u<<(7-b%8);}
static void byte(unsigned v){for(int j=7;j>=0;j--)put((v>>j)&1);}
static void build(unsigned count,unsigned phase){
 memset(raw,0,sizeof raw);len=0;
 for(unsigned j=0;j<63;j++)put(1);
 for(unsigned i=0;i<count;i++){
  unsigned gap=(i*23+phase)%96;
  for(unsigned j=0;j<gap;j++)put(1);
  byte(0xfe);starts[i]=len;
  for(unsigned j=0;j<512;j++){uint8_t v=(uint8_t)(i*31+j*17+phase+(i>>3));expected[i*512+j]=v;byte(v);}
  uint16_t c=ph107_crc16(expected+i*512,512);byte(c>>8);byte(c);
 }
 for(unsigned j=0;j<13;j++)put(1);
}
static void run(unsigned count,unsigned chunk,int failure){
 ph107_window w;size_t n=count*512,limit=len-(failure==1?14:0);
 memset(scratch,0x5a,sizeof scratch);memset(out,0xa5,sizeof out);
 assert(ph107_window_init(&w,count,63,scratch,sizeof scratch)==0);
 size_t pos=63;
 while(pos<limit&&w.status==0){
  size_t k=limit-pos;if(k>chunk)k=chunk;
  size_t used=0;int rc=ph107_window_feed(&w,raw,(len+7)/8,pos,k,&used);
  assert(used<=k);pos+=used;
  if(rc==0)assert(k==used);
 }
 if(!failure){assert(w.status==1&&pos==len-13);assert(ph107_window_commit(&w,true,true,out,sizeof out)==1);assert(!memcmp(out,expected,n));}
 else{
  if(failure==2){assert(w.status==1);assert(ph107_window_commit(&w,false,true,out,sizeof out)<0);}
  else {assert(w.status!=1);assert(ph107_window_commit(&w,true,true,out,sizeof out)<0);}
  for(size_t i=0;i<n;i++)assert(out[i]==0xa5);
  if(failure==2||failure==3)for(size_t i=0;i<n;i++)assert(scratch[i]==0);
 }
}
int main(void){
 unsigned pass=0,reject=0;
 unsigned sizes[]={1,8,9,16,32,128,256};
 for(unsigned j=0;j<sizeof sizes/sizeof *sizes;j++)for(unsigned phase=0;phase<8;phase++)for(unsigned chunk=7;chunk<=4095;chunk=chunk*4+3){
  build(sizes[j],phase);run(sizes[j],chunk,0);pass++;
 }
 for(unsigned count=128;count<=256;count*=2){
  build(count,7);run(count,4095,1);run(count,4095,2);reject+=2;
  for(unsigned b=0;b<count;b+=7){size_t bit=starts[b]+103;raw[bit/8]^=1u<<(7-bit%8);run(count,4095,3);raw[bit/8]^=1u<<(7-bit%8);reject++;}
 }
 printf("window valid=%u rejected=%u; 64/128KiB atomic output; exact residual bit position; state bytes=%zu\n",pass,reject,sizeof(ph107_window));
}
