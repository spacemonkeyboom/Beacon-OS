/*
 * Copyright 2021 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef KERNEL_BOOT_UART_H
#define KERNEL_BOOT_UART_H


#include <boot/addr_range.h>
#include <SupportDefs.h>


typedef struct {
	char kind[32];
	addr_range regs;
	uint32 irq;
	int64 clock;
	// Beacon: register layout for UART_KIND_8250_MMIO ("reg-shift" and
	// "reg-io-width" from the device tree) and UART_FLAG_* bits.
	uint8 reg_shift;
	uint8 reg_io_width;
	uint16 flags;
} __attribute__((packed)) uart_info;

// Beacon: uart_info.flags
#define UART_FLAG_XSCALE	0x0001
	// PXA/XScale-style 8250 (Marvell, SpacemiT K1): IER bit 6 (UUE) is the
	// unit enable and must stay set


#endif /* KERNEL_BOOT_UART_H */
