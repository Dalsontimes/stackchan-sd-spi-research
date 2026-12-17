#include "stream.h"
#include "alignment.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
static uint8_t raw[10000], expected[4096], out[4096];
static size_t bitlen, data_start[8], token_start[8];
static void put(unsigned v){size_t x=bitlen++;if(v)raw[x/8]|=1u<<(7-x%8);}
static void byte(unsigned v){for(int b=7;b>=0;b--)put((v>>b)&1);}
static void build(unsigned n,unsigned phase){
 memset(raw,0,sizeof(raw));bitlen=0;
 for(unsigned k=0;k<n;k++){
  unsigned gap=(k*23+phase)%64;
  for(unsigned j=0;j<gap;j++)put(1);
  token_start[k]=bitlen;byte(0xfe);data_start[k]=bitlen;
  for(unsigned j=0;j<512;j++){
   uint8_t v=(uint8_t)(j*73+k*59+phase*17+(j>>3));
   expected[512*k+j]=v;byte(v);
  }
  unsigned c=ph107_crc16(expected+512*k,512);byte(c>>8);byte(c);
 }
 for(unsigned j=0;j<13;j++)put(1);
}
static ph107_stream_status feed(ph107_stream *s,size_t nbits,unsigned chunk){
 size_t pos=0,used=0;ph107_stream_status st=PH107_STREAM_MORE;
 while(pos<nbits&&st==PH107_STREAM_MORE){
  size_t n=nbits-pos;if(n>chunk)n=chunk;
  st=ph107_stream_feed(s,raw,sizeof(raw),pos,n,&used);pos+=used;
  assert(used<=n);if(st==PH107_STREAM_MORE)assert(used==n);
 }
 if(st==PH107_STREAM_READY)assert(pos==bitlen-13);
 return st;
}
int main(void){
 ph107_stream s;unsigned pass=0,reject=0;
 for(unsigned n=1;n<=8;n++)for(unsigned phase=0;phase<8;phase++)for(unsigned chunk=1;chunk<=127;chunk=chunk*2+1){
  build(n,phase);assert(ph107_stream_init(&s,n,63)==0);
  assert(feed(&s,bitlen,chunk)==PH107_STREAM_READY);
  for(unsigned k=0;k<n;k++)assert(s.token_bit[k]==63+token_start[k]);
  memset(out,0xa5,sizeof(out));assert(ph107_stream_commit(&s,true,true,out,sizeof(out))==1);
  assert(!memcmp(out,expected,n*512));assert(ph107_stream_commit(&s,true,true,out,sizeof(out))<0);pass++;
 }
 for(unsigned k=0;k<8;k++){
  build(8,3);size_t p=data_start[k]+101;raw[p/8]^=1u<<(7-p%8);
  assert(ph107_stream_init(&s,8,63)==0);assert(feed(&s,bitlen,17)==PH107_STREAM_CRC);
  memset(out,0xa5,sizeof(out));assert(ph107_stream_commit(&s,true,true,out,sizeof(out))<0);
  for(unsigned j=0;j<sizeof(out);j++)assert(out[j]==0xa5);reject++;
 }
 build(3,2);assert(ph107_stream_init(&s,3,63)==0);assert(feed(&s,bitlen-14,19)==PH107_STREAM_MORE);
 assert(ph107_stream_commit(&s,true,true,out,sizeof(out))<0);reject++;
 for(unsigned m=0;m<3;m++){
  build(2,0);assert(ph107_stream_init(&s,2,63)==0);assert(feed(&s,bitlen,31)==1);
  memset(out,0xa5,sizeof(out));assert(ph107_stream_commit(&s,m!=0,m!=1,out,m==2?511:sizeof(out))<0);
  for(unsigned j=0;j<sizeof(out);j++)assert(out[j]==0xa5);reject++;
 }
 memset(raw,0xff,sizeof(raw));size_t used=0;assert(ph107_stream_init(&s,1,63)==0);
 assert(ph107_stream_feed(&s,raw,sizeof(raw),0,4104,&used)==PH107_STREAM_GAP);reject++;
 memset(raw,0,sizeof(raw));assert(ph107_stream_init(&s,1,63)==0);
 assert(ph107_stream_feed(&s,raw,sizeof(raw),0,8,&used)==PH107_STREAM_BAD);reject++;
 assert(ph107_stream_init(&s,9,63)<0);reject++;
 printf("synthetic multiblock valid=%u rejected=%u; per-block token/CRC; fragmented input; residual bits retained; no commit without stop/busy checks\n",pass,reject);
}
