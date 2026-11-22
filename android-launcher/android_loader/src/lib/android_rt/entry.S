/*
 * \brief  Assembly helpers of the Android runtime
 * \author Ivan Loskutov
 * \date   2026-09-25
 */

/*
 * SPDX-License-Identifier: MIT
 */

.section .text

/*
 * TLSDESC resolver for static TLS: the descriptor's second word already
 * holds the tp-relative offset (x0 points to the descriptor)
 */
.global art_tlsdesc_static
.type art_tlsdesc_static, %function
art_tlsdesc_static:
	ldr x0, [x0, #8]
	ret

/*
 * Enter bionic's _start (x0 = entry, x1 = Linux-style argument block)
 *
 * _start expects sp to point at argc; the block lives on the calling
 * thread's own stack, so the thread stays a proper Genode thread.
 */
.global art_enter
.type art_enter, %function
art_enter:
	mov sp,  x1
	mov x29, xzr
	mov x30, xzr
	mrs x17, tpidr_el0
	ldr x18, [x17, #-24]    /* shadow call stack (0 without) */
	br  x0


/*
 * Shadow Call Stack (runtime.h 'shadow_call_stack'): the thread block
 * holds the stack's base at tp-32 and its current top at tp-24
 */

SCS_TOP  = -24
SCS_BASE = -32
SCS_SIZE = 64*1024

/*
 * Call the runtime function x16 from Android code with x18 kept
 *
 * Reached through a thunk ('scs_thunk' of runtime.cc), which loads x16
 * and x17 only: the arguments, x8 and the stack are those of the caller,
 * the results those of the callee. The return address and the former top
 * go on the shadow stack, the new top into the thread block, so that the
 * runtime may call Android code meanwhile ('art_scs_call'). An x18 that
 * is not inside the thread's shadow stack (Android code entered without
 * it) is taken from the thread block.
 */
.global art_scs_thunk
.type art_scs_thunk, %function
art_scs_thunk:
	mrs  x17, tpidr_el0
	ldr  x9,  [x17, #SCS_BASE]
	sub  x10, x18, x9
	cmp  x10, #(SCS_SIZE >> 12), lsl #12
	b.lo 1f
	ldr  x18, [x17, #SCS_TOP]
1:
	str  x30, [x18], #8
	ldr  x9,  [x17, #SCS_TOP]
	str  x9,  [x18], #8
	str  x18, [x17, #SCS_TOP]
	blr  x16
	mrs  x17, tpidr_el0
	ldr  x18, [x17, #SCS_TOP]
	ldr  x9,  [x18, #-8]!
	str  x9,  [x17, #SCS_TOP]
	ldr  x30, [x18, #-8]!
	ret

/*
 * Call the Android function x0 with the arguments x1..x4 and x18 at the
 * top of the thread's shadow stack; it returns to the caller
 */
.global art_scs_call
.type art_scs_call, %function
art_scs_call:
	mov x16, x0
	mov x0,  x1
	mov x1,  x2
	mov x2,  x3
	mov x3,  x4
	mrs x17, tpidr_el0
	ldr x18, [x17, #SCS_TOP]
	br  x16
