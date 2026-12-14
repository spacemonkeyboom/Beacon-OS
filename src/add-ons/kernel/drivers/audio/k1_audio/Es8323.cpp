/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Everest ES8323 codec (DAC / headphone path) for Beacon's k1_audio.
 *
 * Adapted from Apache NuttX drivers/audio/es8388.c + es8388.h (Apache-2.0,
 * "Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements"; ES8388 and ES8323 share the register
 * map): the register names, the slave-mode DAC initialisation order of
 * es8388_reset() (mute, CONTROL2, CHIPPOWER, DLL, slave, DAC power down,
 * CONTROL1, I2S 16-bit, 256 fs, mixer DAC->output, output volumes, ADC
 * off) and the start sequence of es8388_start() (state machine reset,
 * outputs on, unmute). Register values were computed from the NuttX
 * macros. Facts from the Orange Pi RV2 vendor DT: the codec is at 0x11
 * on I2C2 and the card uses mclk-fs = 256.
 *
 * Copyright 2026, The Beacon Project (Haiku port and changes).
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may
 * not use this file except in compliance with the License. You may obtain
 * a copy of the License at http://www.apache.org/licenses/LICENSE-2.0
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *
 * Beacon changes: C++ class on the K1 polled I2C master, no ADC/record or
 * line-in modes, numeric register values, per-write error checks and
 * K1 trace lines, settings overrides (codec_reg).
 */


#include "K1Audio.h"

#include <stdio.h>
#include <string.h>


// ES8388/ES8323 registers (es8388.h)
enum {
	ES_CONTROL1		= 0x00,
	ES_CONTROL2		= 0x01,
	ES_CHIPPOWER	= 0x02,
	ES_ADCPOWER		= 0x03,
	ES_DACPOWER		= 0x04,
	ES_MASTERMODE	= 0x08,
	ES_DACCONTROL1	= 0x17,
	ES_DACCONTROL2	= 0x18,
	ES_DACCONTROL3	= 0x19,
	ES_DACCONTROL4	= 0x1a,		// left DAC digital volume (-0.5 dB steps)
	ES_DACCONTROL5	= 0x1b,		// right DAC digital volume
	ES_DACCONTROL16	= 0x26,
	ES_DACCONTROL17	= 0x27,
	ES_DACCONTROL20	= 0x2a,
	ES_DACCONTROL21	= 0x2b,
	ES_DACCONTROL23	= 0x2d,
	ES_DACCONTROL24	= 0x2e,		// LOUT1 volume
	ES_DACCONTROL25	= 0x2f,		// ROUT1 volume
	ES_DACCONTROL26	= 0x30,		// LOUT2 volume
	ES_DACCONTROL27	= 0x31,		// ROUT2 volume
	ES_DLL_CONTROL	= 0x35,		// "disable the internal DLL" (es8388_reset)

	ES_DACMUTE		= 0x04,		// DACCONTROL3 bit 2
};


struct es_write {
	uint8	reg;
	uint8	value;
	const char*	what;
};


// es8388_reset() in DAC (playback) mode, values from the NuttX macros.
static const es_write kInitSequence[] = {
	{ ES_DACCONTROL3,	0x04, "DAC muted, no soft ramp" },
	{ ES_CONTROL2,		0x50, "reference/bias normal, VREF buffer low power" },
	{ ES_CHIPPOWER,		0x00, "chip power: all blocks on" },
	{ ES_DLL_CONTROL,	0xa0, "internal DLL off" },
	{ ES_MASTERMODE,	0x00, "slave mode (K1 SSPA0 is master)" },
	{ ES_DACPOWER,		0xc0, "DACs and outputs off" },
	{ ES_CONTROL1,		0x12, "VMID 500k, same fs, DAC MCLK = ADC MCLK" },
	{ ES_DACCONTROL1,	0x18, "DAC I2S, 16-bit" },
	{ ES_DACCONTROL2,	0x02, "DAC MCLK/LRCK = 256" },
	{ ES_DACCONTROL16,	0x00, "mixer inputs LIN1/RIN1" },
	{ ES_DACCONTROL17,	0x90, "left DAC -> left mixer, 0 dB" },
	{ ES_DACCONTROL20,	0x90, "right DAC -> right mixer, 0 dB" },
	{ ES_DACCONTROL21,	0x80, "DAC LRCK, DLLs on, MCLK on" },
	{ ES_DACCONTROL23,	0x00, "VROI 1.5k" },
	{ ES_DACCONTROL24,	0x1e, "LOUT1 0 dB" },
	{ ES_DACCONTROL25,	0x1e, "ROUT1 0 dB" },
	{ ES_DACCONTROL26,	0x1e, "LOUT2 0 dB" },
	{ ES_DACCONTROL27,	0x1e, "ROUT2 0 dB" },
	{ ES_ADCPOWER,		0xff, "ADC off (playback only)" },
	{ ES_DACPOWER,		0x00, "DACs on, outputs off until start" },
};


status_t
Es8323::_Write(uint8 reg, uint8 value)
{
	status_t status = fI2c->WriteRegister(fAddress, reg, value);
	if (status != B_OK) {
		ERROR_K1("codec: write reg %#04x = %#04x failed: %s\n", reg, value,
			strerror(status));
	}
	return status;
}


status_t
Es8323::_Read(uint8 reg, uint8& value)
{
	return fI2c->ReadRegister(fAddress, reg, value);
}


status_t
Es8323::Probe()
{
	status_t status = fI2c->Probe(fAddress);
	if (status != B_OK) {
		ERROR_K1("i2c: no ACK from address %#04x (ES8323): %s\n", fAddress,
			strerror(status));
		return status;
	}
	TRACE_K1("i2c: ES8323 at %#04x ACK\n", fAddress);
	Dump("as found");
	return B_OK;
}


void
Es8323::Dump(const char* when)
{
	static const uint8 kRegs[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x08, 0x17,
		0x18, 0x19, 0x1a, 0x1b, 0x2b, 0x2e, 0x2f, 0x30, 0x31 };
	char line[160];
	int length = 0;
	for (size_t i = 0; i < sizeof(kRegs); i++) {
		uint8 value = 0;
		status_t status = _Read(kRegs[i], value);
		if (status != B_OK) {
			length += snprintf(line + length, sizeof(line) - length,
				" %02x=??", kRegs[i]);
		} else {
			length += snprintf(line + length, sizeof(line) - length,
				" %02x=%02x", kRegs[i], value);
		}
		if (length >= (int)sizeof(line))
			break;
	}
	TRACE_K1("codec regs (%s):%s\n", when, line);
}


status_t
Es8323::Init(uint32 attenuationHalfDb)
{
	if (attenuationHalfDb > 192)
		attenuationHalfDb = 192;
	for (size_t i = 0; i < B_COUNT_OF(kInitSequence); i++) {
		const es_write& write = kInitSequence[i];
		if (fVerbose) {
			TRACE_K1("codec: reg %#04x = %#04x (%s)\n", write.reg, write.value,
				write.what);
		}
		status_t status = _Write(write.reg, write.value);
		if (status != B_OK)
			return status;
	}
	// es8388_setvolume(): attenuation in 0.5 dB steps
	status_t status = _Write(ES_DACCONTROL4, (uint8)attenuationHalfDb);
	if (status == B_OK)
		status = _Write(ES_DACCONTROL5, (uint8)attenuationHalfDb);
	if (status != B_OK)
		return status;

	uint8 check = 0;
	status = _Read(ES_DACCONTROL2, check);
	if (status != B_OK || check != 0x02) {
		ERROR_K1("codec: read-back of reg 0x18 gave %#04x (%s), expected "
			"0x02\n", check, strerror(status));
		return status != B_OK ? status : B_IO_ERROR;
	}
	TRACE_K1("codec: ES8323 initialised (slave, I2S 16-bit, 256 fs, DAC -%"
		B_PRIu32 ".%" B_PRIu32 " dB, muted)\n", attenuationHalfDb / 2,
		(attenuationHalfDb & 1) * 5);
	Dump("after init");
	return B_OK;
}


status_t
Es8323::ApplyOverride(uint8 reg, uint8 value)
{
	TRACE_K1("codec: settings override reg %#04x = %#04x\n", reg, value);
	return _Write(reg, value);
}


status_t
Es8323::Start()
{
	// es8388_start(): reset the DAC/ADC state machines, then outputs on
	// (LOUT1/ROUT1/LOUT2/ROUT2) and unmute.
	status_t status = _Write(ES_CHIPPOWER, 0xf0);
	if (status == B_OK)
		status = _Write(ES_CHIPPOWER, 0x00);
	if (status == B_OK)
		status = _Write(ES_DACPOWER, 0x3c);
	uint8 value = 0;
	if (status == B_OK)
		status = _Read(ES_DACCONTROL3, value);
	if (status == B_OK)
		status = _Write(ES_DACCONTROL3, value & ~ES_DACMUTE);
	if (status == B_OK)
		TRACE_K1("codec: outputs on, unmuted\n");
	return status;
}


status_t
Es8323::Stop()
{
	uint8 value = 0;
	status_t status = _Read(ES_DACCONTROL3, value);
	if (status == B_OK)
		status = _Write(ES_DACCONTROL3, value | ES_DACMUTE);
	return status;
}
