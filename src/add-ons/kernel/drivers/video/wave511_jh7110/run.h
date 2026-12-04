/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Firmware-run declaration for the JH7110 Wave511 decoder.
 * wave511_run_disabled() is not called. It returns B_NOT_ALLOWED.
 * It does not map the decoder window and it does not touch GPIO.
 * The remap sequence is in run.cpp and is not called from here.
 *
 * This file contains no third-party code.
 */


#ifndef WAVE511_JH7110_RUN_H
#define WAVE511_JH7110_RUN_H


#include <SupportDefs.h>


status_t wave511_run_disabled();


#endif	/* WAVE511_JH7110_RUN_H */
