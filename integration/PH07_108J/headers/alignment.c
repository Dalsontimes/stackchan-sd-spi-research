/* Independent implementation for bounded read-only SD SPI response decoding.
 * No Linux source copied. CRC is mandatory. No write or R1-only recovery. */
#include "alignment.h"
#include <string.h>
#define MAX_RAW 1024u
#define MAX_SECTOR_RAW 4096u
static unsigned bit(const uint8_t *p, size_t b) {return (p[b/8]>>(7-b%8))&1u;}
static uint8_t byte(const uint8_t *p,size_t b) {
    unsigned v=0;for(unsigned j=0;j<8;j++)v=(v<<1)|bit(p,b+j);return (uint8_t)v;
}
uint16_t ph107_crc16(const uint8_t *p,size_t n) {
    uint16_t c=0;while(n--){c^=(uint16_t)*p++<<8;
      for(unsigned j=0;j<8;j++)c=(uint16_t)((c<<1)^((c&0x8000)?0x1021:0));}
    return c;
}
ph107_status ph107_decode(const uint8_t *raw,size_t n,unsigned rb,size_t len,uint8_t *out,ph107_result *info){
    if(!raw||!out||!info||n>(len==512?MAX_SECTOR_RAW:MAX_RAW)||(rb!=1&&rb!=2)||
      (len!=8&&len!=16&&len!=64&&len!=512))return PH107_INVALID;
    if(n<6)return PH107_TRUNCATED;
    const size_t end=n*8;
    /* First non-idle bit after six command bytes must be the R1 start.
       Permit the observed 7 idle bits and nominal byte-aligned response. */
    size_t r=48;
    while(r<end && bit(raw,r))++r;
    if(r==end)return PH107_TRUNCATED;
    if(r<55||r>120)return PH107_INVALID;
    if(r+rb*8>end)return PH107_TRUNCATED;
    for(unsigned j=0;j<rb;j++)if(byte(raw,r+j*8)!=0)return PH107_INVALID;
    /* Strict FF idle gap. No arbitrary scan through non-idle data. The first
       zero is the final bit of the FE token, not an arbitrary error token. */
    size_t z=r+rb*8;
    while(z<end && bit(raw,z))++z;
    if(z==end)return PH107_TRUNCATED;
    if(z<r+rb*8+7)return PH107_INVALID;
    size_t t=z-7;
    if(t+8+(len+2)*8>end)return PH107_TRUNCATED;
    if(byte(raw,t)!=0xfe)return PH107_INVALID;
    uint8_t tmp[512];
    for(size_t j=0;j<len;j++)tmp[j]=byte(raw,t+8+j*8);
    uint16_t received=(uint16_t)byte(raw,t+8+len*8)<<8|byte(raw,t+16+len*8);
    if(ph107_crc16(tmp,len)!=received)return PH107_CRC;
    /* CSD/CID register semantics and CRC7 are separate command-level checks. */
    memcpy(out,tmp,len);
    *info=(ph107_result){r,t,t+8+(len+2)*8,(unsigned)(t%8),received};
    return PH107_OK;
}
