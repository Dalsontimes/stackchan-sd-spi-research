#ifndef PH107_ALIGNMENT_H
#define PH107_ALIGNMENT_H
#include <stddef.h>
#include <stdint.h>
typedef enum { PH107_OK=0, PH107_INVALID=-1, PH107_TRUNCATED=-2, PH107_CRC=-3, PH107_AMBIGUOUS=-4 } ph107_status;
typedef struct { size_t response_bit, token_bit, end_bit; unsigned phase; uint16_t crc; } ph107_result;
ph107_status ph107_decode(const uint8_t *raw, size_t n, unsigned response_bytes, size_t payload_len, uint8_t *out, ph107_result *info);
uint16_t ph107_crc16(const uint8_t *p, size_t n);
#endif
