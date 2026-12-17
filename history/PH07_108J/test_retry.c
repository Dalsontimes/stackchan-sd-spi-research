#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "window.h"
#include "retry_policy.h"
static unsigned crc16(const unsigned char *p,unsigned n){
 unsigned c=0;while(n--){c^=(unsigned)*p++<<8;for(int i=0;i<8;i++)c=((c<<1)^((c&0x8000)?0x1021:0))&0xffff;}return c;
}
int main(void){
 unsigned cases=0;
 for(unsigned a=0;a<4;a++)for(unsigned m=0;m<128;m++){
  bool expected=a<2 && (m&63)==63 && !(m&64);
  assert(ph108d_can_retry(a,m&1,m&2,m&4,m&8,m&16,m&32,m&64)==expected);cases++;
 }
 unsigned char raw[2*515],scratch[1024],out[1024];
 for(unsigned j=0;j<2;j++){
  unsigned char *b=raw+j*515;b[0]=0xfe;
  for(unsigned k=0;k<512;k++)b[1+k]=(unsigned char)(k*13+j*71);
  unsigned c=crc16(b+1,512);b[513]=c>>8;b[514]=c;
 }
 ph107_window w;size_t consumed=0;
 memset(out,0xa5,sizeof(out));raw[515+100]^=1;
 assert(ph107_window_init(&w,2,0,scratch,sizeof(scratch))==PH107_STREAM_MORE);
 assert(ph107_window_feed(&w,raw,sizeof(raw),0,sizeof(raw)*8,&consumed)==PH107_STREAM_CRC);
 assert(w.fail_block==1 && w.fail_crc_calc!=w.fail_crc_wire && w.fail_bit>515*8);
 assert(ph107_window_commit(&w,true,true,out,sizeof(out))!=PH107_STREAM_READY);
 for(unsigned i=0;i<sizeof(out);i++)assert(out[i]==0xa5);
 raw[515+100]^=1;
 assert(ph107_window_init(&w,2,0,scratch,sizeof(scratch))==PH107_STREAM_MORE);
 assert(ph107_window_feed(&w,raw,sizeof(raw),0,sizeof(raw)*8,&consumed)==PH107_STREAM_READY);
 assert(ph107_window_commit(&w,true,true,out,sizeof(out))==PH107_STREAM_READY);
 assert(!memcmp(out,raw+1,512)&&!memcmp(out+512,raw+516,512));
 printf("PASS: %u retry-gate combinations; CRC error block identified; no bad-data commit; fresh valid retry exact match.\n",cases);
}
