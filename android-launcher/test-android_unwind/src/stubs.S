/*
 * \brief  Link stubs of bionic's libc.so and of libc++.so
 * \author Ivan Loskutov
 * \date   2026-11-08
 *
 * The test links against these for its imports and the DT_NEEDED entries.
 * At run time, the loader provides libc.so, libc++.so is the phone's.
 * LIBCXX selects the libc++.so part.
 */

/*
 * SPDX-License-Identifier: MIT
 */

.macro fn name
	.global \name
	.type   \name, %function
	\name: ret
.endm

.text

#ifdef LIBCXX

fn __cxa_allocate_exception
fn __cxa_bad_cast
fn __cxa_begin_catch
fn __cxa_current_exception_type
fn __cxa_end_catch
fn __cxa_rethrow
fn __cxa_throw
fn __gxx_personality_v0

.data
.global _ZTIi
.type   _ZTIi, %object
.size   _ZTIi, 16
_ZTIi: .quad 0, 0

#else

fn __libc_init
fn _Unwind_Resume
fn printf
fn pthread_create
fn pthread_join

#endif
