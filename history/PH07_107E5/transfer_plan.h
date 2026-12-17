#ifndef PH107_TRANSFER_PLAN_H
#define PH107_TRANSFER_PLAN_H
#include "stream.h"
/* Never read past a known block end except its final partial byte.
 * A token poll can enter a new payload, but its <=8 bytes cannot consume a
 * complete 514-byte payload+CRC. No clocking after READY. */
static inline size_t ph107_next_transfer(const ph107_stream *s,size_t poll_limit,size_t payload_limit){
 if(!s || s->status!=PH107_STREAM_MORE || !s->requested ||
    s->completed>=s->requested || !poll_limit || poll_limit>8 ||
    !payload_limit || payload_limit>512)return 0;
 if(!s->in_block)return poll_limit;
 if(s->byte_pos>=514 || s->bit_count>7)return 0;
 size_t bits=(514-s->byte_pos)*8-s->bit_count;
 size_t n=bits/8;if(!n)n=1;
 return n<payload_limit?n:payload_limit;
}
#endif
