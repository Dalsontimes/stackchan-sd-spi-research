#ifndef PH108D_RETRY_POLICY
#define PH108D_RETRY_POLICY
#include <stdbool.h>
/* Retry only read command after independently validated CMD12 and idle.
 * No retry when transport itself failed or stop framing is uncertain. */
static inline bool ph108d_can_retry(unsigned attempt,bool read_multi,bool attempted,
 bool decoded_error,bool stop_ok,bool r1_ok,bool idle_ok,bool committed){
 return attempt<2 && read_multi && attempted && decoded_error && stop_ok && r1_ok && idle_ok && !committed;
}
#endif
