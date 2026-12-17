#ifndef PH107_WINDOW_H
#define PH107_WINDOW_H
#include "stream.h"
#define PH107_WINDOW_MAX_BLOCKS 256u
typedef struct {
 ph107_stream inner;
 uint8_t *scratch;
 size_t scratch_size;
 unsigned requested, staged;size_t gap_limit,peak_gap;
 unsigned fail_block;size_t fail_bit;uint16_t fail_crc_wire,fail_crc_calc;
 ph107_stream_status status;
 bool committed;
} ph107_window;
ph107_stream_status ph107_window_init(ph107_window *w,unsigned count,size_t firstbit,uint8_t *scratch,size_t capacity);
ph107_stream_status ph107_window_feed(ph107_window *w,const uint8_t *p,size_t bytes,size_t start,size_t bits,size_t *consumed);
ph107_stream_status ph107_window_commit(ph107_window *w,bool stop_ok,bool idle_ok,uint8_t *out,size_t capacity);
#endif
