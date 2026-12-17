#include "transfer_plan.h"
#include "alignment.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "actual_e3.h"
static unsigned run(const uint8_t *raw,size_t n,unsigned blocks,size_t firstbit,size_t poll,size_t payload,size_t *end,ph107_stream *s){
 assert(ph107_stream_init(s,blocks,firstbit)==0);
 size_t used=0;assert(n>=16);
 ph107_stream_feed(s,raw,16,firstbit,128-firstbit,&used);
 size_t pos=16;unsigned calls=1;
 while(s->status==0){
  size_t k=ph107_next_transfer(s,poll,payload);assert(k&&k<=512);
  assert(pos+k<=n);
  ph107_stream_feed(s,raw+pos,k,0,k*8,&used);
  pos+=k;calls++;
  if(s->status==0)assert(used==k*8);
  if(s->status==1)assert(k*8-used<=7);
 }
 assert(s->status==1 && ph107_next_transfer(s,poll,payload)==0);
 *end=pos;return calls;
}
static uint8_t buf[10000];static size_t bitlen;
static void put(unsigned v){size_t b=bitlen++;if(v)buf[b/8]|=1u<<(7-b%8);}
static void byte(unsigned v){for(int j=7;j>=0;j--)put((v>>j)&1);}
static void build(unsigned count,unsigned gap,unsigned phase){
 memset(buf,0,sizeof buf);bitlen=0;
 for(unsigned j=0;j<63;j++)put(1);
 for(unsigned i=0;i<count;i++){
  for(unsigned j=0;j<(i*23+gap+phase)%96;j++)put(1);
  byte(0xfe);uint8_t d[512];
  for(unsigned j=0;j<512;j++){d[j]=(uint8_t)(i*31+j*17+phase);byte(d[j]);}
  uint16_t c=ph107_crc16(d,512);byte(c>>8);byte(c);
 }
 while(bitlen%8)put(1);
}
int main(void){
 ph107_stream a,b;size_t x,y;
 unsigned ca=run(actual,sizeof actual,2,63,1,64,&x,&a);
 unsigned cb=run(actual,sizeof actual,2,63,8,512,&y,&b);
 assert(x==y && !memcmp(&a,&b,sizeof a));
 printf("actual E3 replay: data phase calls %u -> %u; raw bytes %zu -> %zu\n",ca,cb,x,y);
 unsigned cases=0;
 for(unsigned n=2;n<=8;n+=2)for(unsigned gap=0;gap<96;gap++)for(unsigned phase=0;phase<8;phase++){
  build(n,gap,phase);
  run(buf,bitlen/8,n,63,1,64,&x,&a);
  run(buf,bitlen/8,n,63,8,512,&y,&b);
  assert(x==y && !memcmp(&a,&b,sizeof a));cases++;
 }
 assert(ph107_next_transfer(NULL,8,512)==0);
 assert(ph107_next_transfer(&a,9,512)==0);
 printf("valid synthetic planner equivalence cases=%u; exact decoder state and final byte position match\n",cases);
}
