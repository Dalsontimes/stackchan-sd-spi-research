#ifndef PH107_BOUNDARY_PLAN_H
#define PH107_BOUNDARY_PLAN_H
#include "stream.h"
/* Poll <=16B cannot consume a complete 514B data+CRC block.
 * Payload read rounds UP to final partial byte; at most seven extra bits.
 * Never request >514B, below existing 516B slot DMA buffer. */
static inline size_t ph107_boundary_transfer(const ph107_stream *s,size_t poll){
 if(!s||s->status!=PH107_STREAM_MORE||!s->requested||s->completed>=s->requested||!poll||poll>16)return 0;
 if(!s->in_block)return poll;
 if(s->byte_pos>=514||s->bit_count>7)return 0;
 size_t bits=(514-s->byte_pos)*8-s->bit_count;
 return (bits+7)/8;
}
#endif
