/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * H.264 decode proof for the JH7110 Wave511. Called from the device
 * ioctl, in the caller's thread, never from attach. Every wait is
 * bounded. See decode.cpp and docs/beacon/WAVE511-DECODE.md.
 */
#ifndef WAVE511_JH7110_DECODE_H
#define WAVE511_JH7110_DECODE_H


#include <SupportDefs.h>

#include "wave511_ioctl.h"


status_t wave511_get_info(wave511_info* info);
// `request` is a kernel copy. `request->stream` and `request->y_out`
// are still user pointers.
status_t wave511_run_decode_test(wave511_decode_test* request);

// Streaming decode (version 6). One session, owned by one open file
// descriptor: claim at open(), release at free() (tears the session down,
// bounded; keeps the DMA areas if the VPU may still own them).
status_t wave511_stream_claim(void);
void wave511_stream_release(void);
// Driver unload: frees the DMA areas parked between streams (a closed
// stream's areas are kept for the next one; see dma_get() in decode.cpp).
void wave511_stream_shutdown(void);
// LOAD_FIRMWARE after a failed recovery: try again when the VPU is idle.
status_t wave511_stream_recover_idle(void);
// `buffer` is the caller's (user) ioctl buffer.
status_t wave511_stream_control(uint32 op, void* buffer, size_t length);


#endif	/* WAVE511_JH7110_DECODE_H */
