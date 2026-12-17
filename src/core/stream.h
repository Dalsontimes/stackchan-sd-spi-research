#ifndef PH107_STREAM_H
#define PH107_STREAM_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#define PH107_STREAM_MAX_BLOCKS 8
#define PH107_STREAM_BLOCK_SIZE 512
#define PH107_STREAM_MAX_GAP_BITS 4096
#define PH108F_PRODUCTION_GAP_BITS 16384
#define PH108G_PRODUCTION_GAP_GUARD_BITS 4100000u
typedef enum {PH107_STREAM_MORE=0, PH107_STREAM_READY=1, PH107_STREAM_BAD=-1, PH107_STREAM_CRC=-2, PH107_STREAM_GAP=-3, PH107_STREAM_STATE=-4} ph107_stream_status;
typedef struct {
 uint8_t staged[PH107_STREAM_MAX_BLOCKS][512];
 uint16_t crc[PH107_STREAM_MAX_BLOCKS];
 uint16_t fail_crc_wire,fail_crc_calc;
 size_t token_bit[PH107_STREAM_MAX_BLOCKS];
 size_t stream_bit, idle_ones, byte_pos, gap_limit, peak_gap;
 unsigned requested, completed, bit_count;
 uint8_t acc, crc_hi;
 bool in_block, committed;
 ph107_stream_status status;
} ph107_stream;
ph107_stream_status ph107_stream_init(ph107_stream *s,unsigned count,size_t response_end_bit);
ph107_stream_status ph107_stream_feed(ph107_stream *s,const uint8_t *p,size_t nbytes,size_t start_bit,size_t nbits,size_t *consumed);
ph107_stream_status ph107_stream_commit(ph107_stream *s,bool stop_response_verified,bool card_not_busy,uint8_t *out,size_t out_size);
#endif
