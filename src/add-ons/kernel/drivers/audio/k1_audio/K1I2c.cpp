/*
 * SPDX-License-Identifier: ISC
 *
 * Copyright (c) 2019 Patrick Wildt <patrick@blueri.se>
 * Copyright (c) 2026 Mark Kettenis <kettenis@openbsd.org>
 * Copyright 2026, The Beacon Project (Haiku port and changes).
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * Polled SpacemiT K1 TWSI (I2C) master, ported from OpenBSD
 * sys/arch/riscv64/dev/smtiic.c (rev 1.2): unit reset + defaults, START /
 * byte / STOP sequencing on ICR, ITE/IRF/ACKNAK handling on ISR.
 * Beacon changes: Haiku types and spin(); register read/write helpers on
 * top (address + 8-bit register, repeated START for reads); bus timing
 * (ILCR/IWCR) from the Orange Pi RV2 vendor DT; master abort (ICR bit 12,
 * a fact from the RT-Thread K1 driver) to free the bus after a NAK; trace
 * lines for K1 bring-up.
 */


#include "K1Audio.h"


static const int kWaitLoops = 1000;		// x 10 us = 10 ms per step


void
K1I2c::Reset(bool setTiming)
{
	// smtiic_attach(): reset, clear status, SCL enable + no general call.
	k1_write32(fRegs, kTwsiIcr, kIcrUnitReset);
	spin(5);
	k1_write32(fRegs, kTwsiIcr, 0);
	if (setTiming) {
		k1_write32(fRegs, kTwsiIlcr, kRv2Twsi2Lcr);
		k1_write32(fRegs, kTwsiIwcr, kRv2Twsi2Wcr);
	}
	k1_write32(fRegs, kTwsiIsr, (uint32)kIsrInit);
	k1_write32(fRegs, kTwsiIcr, kIcrSclEnable | kIcrGcd);	// standard mode
}


void
K1I2c::LogState(const char* when)
{
	TRACE_K1("i2c: %s: ICR %#" B_PRIx32 " ISR %#" B_PRIx32 " ILCR %#" B_PRIx32
		" IWCR %#" B_PRIx32 " IBMR %#" B_PRIx32 " (SDA %d SCL %d)\n", when,
		k1_read32(fRegs, kTwsiIcr), k1_read32(fRegs, kTwsiIsr),
		k1_read32(fRegs, kTwsiIlcr), k1_read32(fRegs, kTwsiIwcr),
		k1_read32(fRegs, kTwsiIbmr), (k1_read32(fRegs, kTwsiIbmr) & 1) != 0,
		(k1_read32(fRegs, kTwsiIbmr) & 2) != 0);
}


status_t
K1I2c::_WaitState(uint32 mask, uint32 value, const char* what)
{
	for (int i = 0; i < kWaitLoops; i++) {
		if ((k1_read32(fRegs, kTwsiIsr) & mask) == value)
			return B_OK;
		spin(10);
	}
	return B_TIMED_OUT;
}


static inline void
icr_set(volatile uint8* regs, uint32 bits)
{
	k1_write32(regs, kTwsiIcr, k1_read32(regs, kTwsiIcr) | bits);
}


static inline void
icr_clear(volatile uint8* regs, uint32 bits)
{
	k1_write32(regs, kTwsiIcr, k1_read32(regs, kTwsiIcr) & ~bits);
}


void
K1I2c::_Acquire()
{
	icr_set(fRegs, kIcrUnitEnable);
	spin(10);
}


void
K1I2c::_Release()
{
	icr_clear(fRegs, kIcrUnitEnable);
}


//! smtiic_initiate_xfer()
status_t
K1I2c::_Start(uint8 address, bool read)
{
	if (_WaitState(kIsrBusBusy, 0, "bus idle") != B_OK)
		return B_BUSY;
	icr_clear(fRegs, kIcrStart | kIcrStop | kIcrAckNak);
	k1_write32(fRegs, kTwsiIdbr, (uint32)(address << 1) | (read ? 1 : 0));
	icr_set(fRegs, kIcrStart);
	icr_set(fRegs, kIcrTransferByte);
	if (_WaitState(kIsrTxEmpty, kIsrTxEmpty, "address sent") != B_OK)
		return B_TIMED_OUT;
	k1_write32(fRegs, kTwsiIsr, kIsrTxEmpty);
	if ((k1_read32(fRegs, kTwsiIsr) & kIsrAckNak) != 0)
		return B_DEV_NOT_READY;		// no ACK for the address
	return B_OK;
}


//! smtiic_write_byte()
status_t
K1I2c::_WriteByte(uint8 value, bool stop)
{
	icr_clear(fRegs, kIcrStart | kIcrStop | kIcrAckNak);
	k1_write32(fRegs, kTwsiIdbr, value);
	if (stop)
		icr_set(fRegs, kIcrStop);
	icr_set(fRegs, kIcrTransferByte);
	if (_WaitState(kIsrTxEmpty, kIsrTxEmpty, "byte sent") != B_OK)
		return B_TIMED_OUT;
	k1_write32(fRegs, kTwsiIsr, kIsrTxEmpty);
	if ((k1_read32(fRegs, kTwsiIsr) & kIsrAckNak) != 0)
		return B_IO_ERROR;
	return B_OK;
}


//! smtiic_read_byte() with I2C_F_LAST | I2C_F_STOP for the last byte
status_t
K1I2c::_ReadByte(uint8& value, bool last)
{
	if (_WaitState(kIsrBusBusy, 0, "bus idle") != B_OK)
		return B_BUSY;
	icr_clear(fRegs, kIcrStart | kIcrStop | kIcrAckNak);
	if (last)
		icr_set(fRegs, kIcrStop | kIcrAckNak);
	icr_set(fRegs, kIcrTransferByte);
	if (_WaitState(kIsrRxFull, kIsrRxFull, "byte received") != B_OK)
		return B_TIMED_OUT;
	value = (uint8)k1_read32(fRegs, kTwsiIdbr);
	k1_write32(fRegs, kTwsiIsr, kIsrRxFull);
	return B_OK;
}


//! Beacon: after an error, let the master send a STOP so the bus is free.
void
K1I2c::_Stop()
{
	icr_clear(fRegs, kIcrStart | kIcrTransferByte);
	icr_set(fRegs, kIcrMasterAbort);
	spin(100);
	icr_clear(fRegs, kIcrMasterAbort | kIcrStop | kIcrAckNak);
	k1_write32(fRegs, kTwsiIsr, (uint32)kIsrInit);
}


status_t
K1I2c::Probe(uint8 address)
{
	// Zero-length write: address byte with STOP, look at the ACK.
	_Acquire();
	status_t status = _Start(address, false);
	_Stop();
	_Release();
	return status;
}


status_t
K1I2c::WriteRegister(uint8 address, uint8 reg, uint8 value)
{
	_Acquire();
	status_t status = _Start(address, false);
	if (status == B_OK)
		status = _WriteByte(reg, false);
	if (status == B_OK)
		status = _WriteByte(value, true);
	if (status != B_OK)
		_Stop();
	_Release();
	return status;
}


status_t
K1I2c::ReadRegister(uint8 address, uint8 reg, uint8& value)
{
	_Acquire();
	status_t status = _Start(address, false);
	if (status == B_OK)
		status = _WriteByte(reg, false);
	if (status == B_OK)
		status = _Start(address, true);		// repeated START
	if (status == B_OK)
		status = _ReadByte(value, true);
	if (status != B_OK)
		_Stop();
	_Release();
	return status;
}
