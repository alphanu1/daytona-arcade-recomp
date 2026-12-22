#ifndef NM_AUDIO_AFX_BUSY_H
#define NM_AUDIO_AFX_BUSY_H
/* AICAflow answers -AFX_BUSY when its driver lock is held: by the event thread in the moments around its report
 * handling (host_internal.h host_lock: a try-lock, which blocks only once the event thread has marked itself
 * running), or by another call. It is never a failure: the call did nothing and may be made again. The updaters
 * retry a step's call on their next update; a cleanup call that must not be lost (a free whose failure would leak
 * AICA RAM, or leave the upload DMA claimed so that every later upload is refused) waits it out here. */
#include <aicaflow/host.h>
#ifdef _arch_dreamcast
#include <kos/thread.h>
#define NM_AFX_PASS() thd_pass()
#else
#define NM_AFX_PASS() ((void)0)
#endif
#define NM_AFX_RETRY(call) __extension__({ \
    int nm_afx_result_; unsigned nm_afx_tries_ = 0; \
    while ((nm_afx_result_ = (call)) == -AFX_BUSY && ++nm_afx_tries_ < 4096u) NM_AFX_PASS(); \
    nm_afx_result_; })
#endif
