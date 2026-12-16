/*
 * \brief  Link stubs of bionic's libc.so
 *
 * The test links against these for its imports and the DT_NEEDED entry.
 * At run time, the loader provides libc.so.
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

fn __libc_init
fn clock_gettime
fn close
fn exit
fn nanosleep
fn open
fn printf
fn read
fn select
fn write
