/* Bounded file preprocessing. Existing preproc_set_* options apply.
 * Uses process-global synchronous state: callbacks must not call any PP API
 * or rewind its pool. Recursive processing/reset is diagnosed and rejected;
 * recursive streaming returns -1 without disturbing the active call.
 * Reset PP state between translation units and after errors, before reuse of
 * pool storage. The complete legacy include and stream frame capacities are
 * retained; XHCC shares their storage between sequential calls. */
#ifndef XH_PP_STREAM_H
#define XH_PP_STREAM_H
#include <stdint.h>
#define XH_PP_STREAM_WINDOW 1024
#define XH_PP_STREAM_SCRATCH 8192
/* Return zero on success, negative on failure. data is borrowed for this call. */
typedef int (*XhPpSink)(void *context, const char *data, int length);
/* Origin of each emitted chunk; path is borrowed until the callback returns.
 * Expansion bytes refer to their invocation, not a fabricated physical column. */
typedef void (*XhPpMap)(void *context, uint32_t emitted_offset,
                       const char *path, uint32_t raw_offset, int line);
int preproc_stream_file(const char *path, const char *const *forced_files,
                        int forced_count, XhPpSink sink, void *context,
                        XhPpMap map, void *map_context);
#endif
