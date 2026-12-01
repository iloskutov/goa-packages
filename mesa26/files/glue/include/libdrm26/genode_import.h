/*
 * \brief  Dataspace of the client as PRIME buffer of libdrm26
 * \author Ivan Loskutov
 * \date   2026-10-15
 *
 * A dataspace of the client, e.g., the buffer of a Gui session, is handed
 * to the panthor GPU driver once (Gpu::Session::import_vram +
 * Op::BO_IMPORT) and presented to Mesa as a dma-buf descriptor: Mesa
 * imports it like a dma-buf of another device ('pan_kmod_bo_import':
 * drmPrimeFDToHandle, lseek for the size) and renders into it.
 *
 * The descriptor is no descriptor of the libc. It must be closed with
 * 'genode_drm_close'. The buffer object stays in the driver as long as the
 * descriptor is open or Mesa holds the buffer object (until its
 * DRM_IOCTL_GEM_CLOSE); the driver releases the dataspace after the GPU
 * unmapped it.
 *
 * Implicit synchronization is not provided: the sync file of
 * DMA_BUF_IOCTL_EXPORT_SYNC_FILE is always signalled and
 * DMA_BUF_IOCTL_IMPORT_SYNC_FILE is ignored. The user of the buffer waits
 * for the GPU itself before it reads what the GPU wrote.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__LIBDRM26__GENODE_IMPORT_H_
#define _INCLUDE__LIBDRM26__GENODE_IMPORT_H_

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Import a dataspace of the client as dma-buf
 *
 * \param ds_cap  pointer to the 'Genode::Dataspace_capability'
 * \param size    bytes from the start of the dataspace, page-aligned, not 0
 *
 * \return descriptor of the dma-buf, or -1 with 'errno' set (ENODEV: the
 *         back end is not initialized ('libdrm26_init_panthor'),
 *         ENOSYS: the driver is older than protocol 1.3, EINVAL: invalid
 *         capability, size, or a range beyond the dataspace, EMFILE: more
 *         than 64 open imports in this library)
 *
 * The driver accepts at most 64 registrations per session
 * ('MAX_IMPORTED_VRAMS') and a refused import keeps its registration, so
 * after refused imports the driver's limit is reached first, reported as
 * EINVAL.
 */
int genode_drm_import_dataspace(void *ds_cap, unsigned long size);

/**
 * Close a descriptor of libdrm26 (other descriptors go to the libc)
 */
int genode_drm_close(int fd);

#ifdef __cplusplus
}
#endif

#endif /* _INCLUDE__LIBDRM26__GENODE_IMPORT_H_ */
