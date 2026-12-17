/* Independent bounded data-stage decoder. Feed starts after an independently
 * validated CMD18 R1. No hardware I/O or CMD12 parsing in this module.
 * Keep bit-level cursor across arbitrary DMA boundaries; stage all blocks.
 */
#include "stream.h"
#include "alignment.h"
#include <string.h>
#include <stdint.h>
static ph107_stream_status fail(ph107_stream *s,ph107_stream_status why){
 s->status=why;memset(s->staged,0,sizeof(s->staged));return why;
}
ph107_stream_status ph107_stream_init(ph107_stream *s,unsigned count,size_t response_end_bit){
 if(!s)return PH107_STREAM_STATE;
 memset(s,0,sizeof(*s));
 if(!count||count>PH107_STREAM_MAX_BLOCKS||response_end_bit>SIZE_MAX-65536)return fail(s,PH107_STREAM_STATE);
 s->requested=count;s->stream_bit=response_end_bit;
 return PH107_STREAM_MORE;
}
ph107_stream_status ph107_stream_feed(ph107_stream *s,const uint8_t *p,size_t nbytes,size_t start_bit,size_t nbits,size_t *consumed){
 if(consumed)*consumed=0;
 if(!s||!consumed||(!p&&nbits)||nbytes>SIZE_MAX/8||start_bit>nbytes*8||nbits>nbytes*8-start_bit)return PH107_STREAM_STATE;
 if(s->status!=PH107_STREAM_MORE)return s->status;
 if(!s->requested||s->completed>=s->requested)return fail(s,PH107_STREAM_STATE);
 for(size_t i=0;i<nbits;i++){
  size_t b=start_bit+i;
  unsigned v=(p[b/8]>>(7-b%8))&1u;
  ++*consumed;
  size_t current=s->stream_bit++;
  if(!s->in_block){
   if(v){if(++s->idle_ones>PH107_STREAM_MAX_GAP_BITS+7)return fail(s,PH107_STREAM_GAP);continue;}
   /* The first zero must terminate FE. Only all-one gap is permitted. */
   if(s->idle_ones<7)return fail(s,PH107_STREAM_BAD);
   s->token_bit[s->completed]=current-7;
   s->in_block=true;s->idle_ones=0;s->byte_pos=0;s->bit_count=0;s->acc=0;
   continue;
  }
  s->acc=(uint8_t)((s->acc<<1)|v);
  if(++s->bit_count!=8)continue;
  uint8_t x=s->acc;s->acc=0;s->bit_count=0;
  if(s->byte_pos<512)s->staged[s->completed][s->byte_pos]=x;
  else if(s->byte_pos==512)s->crc_hi=x;
  else{
   uint16_t got=(uint16_t)s->crc_hi<<8|x;
   if(ph107_crc16(s->staged[s->completed],512)!=got)return fail(s,PH107_STREAM_CRC);
   s->crc[s->completed]=got;++s->completed;s->in_block=false;s->idle_ones=0;
   if(s->completed==s->requested){s->status=PH107_STREAM_READY;return s->status;}
  }
  ++s->byte_pos;
 }
 return s->status;
}
ph107_stream_status ph107_stream_commit(ph107_stream *s,bool stop_response_verified,bool card_not_busy,uint8_t *out,size_t out_size){
 if(!s||!out||s->committed||s->status!=PH107_STREAM_READY)return PH107_STREAM_STATE;
 if(!stop_response_verified||!card_not_busy||out_size<(size_t)s->requested*512)return fail(s,PH107_STREAM_STATE);
 memcpy(out,s->staged,(size_t)s->requested*512);
 s->committed=true;return PH107_STREAM_READY;
}
