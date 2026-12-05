/*
 * Symbols Rust's std for FreeBSD expects from the libc, missing in Genode's
 */

#include <pthread.h>
#include <stdint.h>

int pthread_getthreadid_np(void)
{
	return (int)(uintptr_t)pthread_self();
}

int pthread_setname_np(pthread_t thread, char const *name)
{
	(void)thread; (void)name;
	return 0;
}

/* backtraces of panics: the unwinder of ld.lib.so lacks the walk */
struct _Unwind_Context;
typedef int (*_Unwind_Trace_Fn)(struct _Unwind_Context *, void *);

int _Unwind_Backtrace(_Unwind_Trace_Fn fn, void *arg)
{
	(void)fn; (void)arg;
	return 5; /* _URC_END_OF_STACK */
}

uintptr_t _Unwind_GetIP(struct _Unwind_Context *ctx)
{
	(void)ctx;
	return 0;
}
