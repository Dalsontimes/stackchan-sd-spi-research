#include "transfer_plan.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "actual_e3.h"
static void check(const uint8_t *raw,size_t bytes){
 ph107_stream s;size_t used=0;
 assert(ph107_stream_init(&s,2,63)==0);
 ph107_stream_feed(&s,raw,16,63,65,&used);
 size_t pos=16;
 while(s.status==0&&pos<bytes){
  size_t n=ph107_next_transfer(&s,8,512);
  assert(n&&n<=512);
  if(n>bytes-pos)break;
  int rc=ph107_stream_feed(&s,raw+pos,n,0,n*8,&used);
  assert(used<=n*8);
  if(rc==PH107_STREAM_READY){assert(n*8-used<=7);break;}
  pos+=n;
 }
 assert(s.status!=PH107_STREAM_READY);
 uint8_t out[1024];memset(out,0xa5,sizeof out);
 assert(ph107_stream_commit(&s,true,true,out,sizeof out)<0);
 for(size_t j=0;j<sizeof out;j++)assert(out[j]==0xa5);
}
int main(void){
 uint8_t raw[sizeof actual];
 for(unsigned block=0;block<2;block++){
  size_t start=block?4367:239;
  for(unsigned bit=0;bit<4112;bit++){
   memcpy(raw,actual,sizeof raw);
   size_t b=start+bit;raw[b/8]^=1u<<(7-b%8);
   check(raw,sizeof raw);
  }
 }
 for(size_t n=16;n<sizeof actual;n++)check(actual,n);
 ph107_stream a;assert(ph107_stream_init(&a,2,63)==0);
 assert(ph107_next_transfer(&a,0,512)==0);
 assert(ph107_next_transfer(&a,8,513)==0);
 printf("8224 single-bit payload/CRC corruptions and %zu truncations rejected without output commit\n",sizeof actual-16);
}
