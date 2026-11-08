/*
 * \brief  Entry of the test program, as bionic's crtbegin
 * \author Ivan Loskutov
 * \date   2026-11-08
 *
 * __libc_init(raw_args, onexit, main, structors) on the argument block of
 * the stack
 */

/*
 * SPDX-License-Identifier: MIT
 */

.text
.global _start
.type   _start, %function
_start:
	mov  x0, sp
	mov  x1, #0
	adrp x2, main
	add  x2, x2, :lo12:main
	mov  x3, #0
	b    __libc_init
