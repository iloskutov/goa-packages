/*
 * \brief  Interfaces between the parts of the library
 * \date   2026-11-29
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef _INTERNAL_H_
#define _INTERNAL_H_

#include <stddef.h>

namespace Inproc_unix {

	/* handle an mmap of reserved address space, return false if not one */
	bool reservation_mmap(void *addr, size_t len, int prot, int flags, void **result);

	/* handle a munmap of reserved address space, return false if not one */
	bool reservation_munmap(void *addr, size_t len);
}

#endif /* _INTERNAL_H_ */
