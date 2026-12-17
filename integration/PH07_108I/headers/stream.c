/* Independent bounded data-stage decoder. Feed starts after an independently
 * validated CMD18 R1. No hardware I/O or CMD12 parsing in this module.
 * Keep bit-level cursor across arbitrary DMA boundaries; stage all blocks.
 */
#include "stream.h"
#include "alignment.h"
#include <string.h>
#include <stdint.h>
/* CRC-16/XMODEM: immutable table, same polynomial and zero seed. */
static const uint16_t crc_table[256]={
 0x0000,0x1021,0x2042,0x3063,0x4084,0x50a5,0x60c6,0x70e7,
 0x8108,0x9129,0xa14a,0xb16b,0xc18c,0xd1ad,0xe1ce,0xf1ef,
 0x1231,0x0210,0x3273,0x2252,0x52b5,0x4294,0x72f7,0x62d6,
 0x9339,0x8318,0xb37b,0xa35a,0xd3bd,0xc39c,0xf3ff,0xe3de,
 0x2462,0x3443,0x0420,0x1401,0x64e6,0x74c7,0x44a4,0x5485,
 0xa56a,0xb54b,0x8528,0x9509,0xe5ee,0xf5cf,0xc5ac,0xd58d,
 0x3653,0x2672,0x1611,0x0630,0x76d7,0x66f6,0x5695,0x46b4,
 0xb75b,0xa77a,0x9719,0x8738,0xf7df,0xe7fe,0xd79d,0xc7bc,
 0x48c4,0x58e5,0x6886,0x78a7,0x0840,0x1861,0x2802,0x3823,
 0xc9cc,0xd9ed,0xe98e,0xf9af,0x8948,0x9969,0xa90a,0xb92b,
 0x5af5,0x4ad4,0x7ab7,0x6a96,0x1a71,0x0a50,0x3a33,0x2a12,
 0xdbfd,0xcbdc,0xfbbf,0xeb9e,0x9b79,0x8b58,0xbb3b,0xab1a,
 0x6ca6,0x7c87,0x4ce4,0x5cc5,0x2c22,0x3c03,0x0c60,0x1c41,
 0xedae,0xfd8f,0xcdec,0xddcd,0xad2a,0xbd0b,0x8d68,0x9d49,
 0x7e97,0x6eb6,0x5ed5,0x4ef4,0x3e13,0x2e32,0x1e51,0x0e70,
 0xff9f,0xefbe,0xdfdd,0xcffc,0xbf1b,0xaf3a,0x9f59,0x8f78,
 0x9188,0x81a9,0xb1ca,0xa1eb,0xd10c,0xc12d,0xf14e,0xe16f,
 0x1080,0x00a1,0x30c2,0x20e3,0x5004,0x4025,0x7046,0x6067,
 0x83b9,0x9398,0xa3fb,0xb3da,0xc33d,0xd31c,0xe37f,0xf35e,
 0x02b1,0x1290,0x22f3,0x32d2,0x4235,0x5214,0x6277,0x7256,
 0xb5ea,0xa5cb,0x95a8,0x8589,0xf56e,0xe54f,0xd52c,0xc50d,
 0x34e2,0x24c3,0x14a0,0x0481,0x7466,0x6447,0x5424,0x4405,
 0xa7db,0xb7fa,0x8799,0x97b8,0xe75f,0xf77e,0xc71d,0xd73c,
 0x26d3,0x36f2,0x0691,0x16b0,0x6657,0x7676,0x4615,0x5634,
 0xd94c,0xc96d,0xf90e,0xe92f,0x99c8,0x89e9,0xb98a,0xa9ab,
 0x5844,0x4865,0x7806,0x6827,0x18c0,0x08e1,0x3882,0x28a3,
 0xcb7d,0xdb5c,0xeb3f,0xfb1e,0x8bf9,0x9bd8,0xabbb,0xbb9a,
 0x4a75,0x5a54,0x6a37,0x7a16,0x0af1,0x1ad0,0x2ab3,0x3a92,
 0xfd2e,0xed0f,0xdd6c,0xcd4d,0xbdaa,0xad8b,0x9de8,0x8dc9,
 0x7c26,0x6c07,0x5c64,0x4c45,0x3ca2,0x2c83,0x1ce0,0x0cc1,
 0xef1f,0xff3e,0xcf5d,0xdf7c,0xaf9b,0xbfba,0x8fd9,0x9ff8,
 0x6e17,0x7e36,0x4e55,0x5e74,0x2e93,0x3eb2,0x0ed1,0x1ef0
};
static uint16_t crc_fast(const uint8_t *p,size_t n){
 uint16_t c=0;
 while(n--)c=(uint16_t)((c<<8)^crc_table[(c>>8)^*p++]);
 return c;
}

static ph107_stream_status fail(ph107_stream *s,ph107_stream_status why){
 s->status=why;memset(s->staged,0,sizeof(s->staged));return why;
}
ph107_stream_status ph107_stream_init(ph107_stream *s,unsigned count,size_t response_end_bit){
 if(!s)return PH107_STREAM_STATE;
 memset(s,0,sizeof(*s));
 if(!count||count>PH107_STREAM_MAX_BLOCKS||response_end_bit>SIZE_MAX-(size_t)count*(PH107_STREAM_MAX_GAP_BITS+8+514*8))return fail(s,PH107_STREAM_STATE);
 s->requested=count;s->stream_bit=response_end_bit;s->gap_limit=PH107_STREAM_MAX_GAP_BITS;
 return PH107_STREAM_MORE;
}
ph107_stream_status ph107_stream_feed(ph107_stream *s,const uint8_t *p,size_t nbytes,size_t start_bit,size_t nbits,size_t *consumed){
 if(consumed)*consumed=0;
 if(!s||!consumed||(!p&&nbits)||nbytes>SIZE_MAX/8||start_bit>nbytes*8||nbits>nbytes*8-start_bit)return PH107_STREAM_STATE;
 if(s->status!=PH107_STREAM_MORE)return s->status;
 if(!s->requested||s->completed>=s->requested)return fail(s,PH107_STREAM_STATE);
 for(size_t i=0;i<nbits;i++){
  size_t b=start_bit+i;
  /* Fast path covers only payload bytes, never token/CRC boundaries.
   * Partial-byte carry and terminal bits retain the original bit path. */
  if(s->in_block && s->bit_count==0 && s->byte_pos<512 && nbits-i>=8){
   size_t count=(nbits-i)/8,remain=512-s->byte_pos;
   if(count>remain)count=remain;
   uint8_t *dst=s->staged[s->completed]+s->byte_pos;
   const uint8_t *src=p+b/8;
   unsigned shift=b%8;
   if(!shift)memcpy(dst,src,count);
   else for(size_t j=0;j<count;j++)
    dst[j]=(uint8_t)(((unsigned)src[j]<<shift)|((unsigned)src[j+1]>>(8-shift)));
   size_t moved=count*8;
   s->byte_pos+=count;s->stream_bit+=moved;*consumed+=moved;
   i+=moved-1;
   continue;
  }
  unsigned v=(p[b/8]>>(7-b%8))&1u;
  ++*consumed;
  size_t current=s->stream_bit++;
  if(!s->in_block){
   if(v){if(++s->idle_ones>s->gap_limit+7)return fail(s,PH107_STREAM_GAP);continue;}
   /* The first zero must terminate FE. Only all-one gap is permitted. */
   if(s->idle_ones<7)return fail(s,PH107_STREAM_BAD);
   if(s->idle_ones-7>s->peak_gap)s->peak_gap=s->idle_ones-7;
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
   uint16_t calc=crc_fast(s->staged[s->completed],512);
   if(calc!=got){s->fail_crc_wire=got;s->fail_crc_calc=calc;return fail(s,PH107_STREAM_CRC);}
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
