/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _KERNEL_VM_BEACON_DMA_POOL_H
#define _KERNEL_VM_BEACON_DMA_POOL_H


struct kernel_args;


#ifdef __cplusplus
extern "C" {
#endif

// Takes the boot-reserved contiguous DMA region (if enabled). Called once
// from main2(), after the VM, driver settings and threads are up and
// before any driver or userland can fragment physical memory. Drivers use
// it through the "generic/beacon_dma_pool/v1" built-in module
// (<drivers/beacon_dma_pool.h>).
void beacon_dma_pool_init(struct kernel_args* args);

#ifdef __cplusplus
}
#endif


#endif	/* _KERNEL_VM_BEACON_DMA_POOL_H */
