/*
 * Copyright 2019-2021, Haiku Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Adrien Destugues <pulkomandy@pulkomandy.tk>
 */


#include <interrupts.h>
#include <arch_cpu_defs.h>
#include <arch_int.h>
#include <arch/timer.h>
#include <boot/kernel_args.h>
#include <debug.h>
#include <kernel.h>
#include <platform/sbi/sbi_syscalls.h>
#include <timer.h>
#include <Clint.h>

#include <smp.h>

#include <arch/riscv64/beacon_k1_timer.h>
#include <arch/riscv64/beacon_k1_diag.h>

// Beacon M9: per-step timer traces only with BEACON_K1_DIAG_TRACE; the
// probe and the delivery test still run (they pick Sstc on the K1), and
// one summary line says what was chosen.
#define K1_TIMER_TRACE(x...) \
	do { if (BEACON_K1_TRACE_ON()) dprintf(x); } while (false)


extern uint32 gPlatform;

static uint64 sTimerConversionFactor;


// #pragma mark - Beacon: SpacemiT K1 timer path (M1f)

// On the K1 the stock path (SBI TIME set_timer, as on the JH7110) armed
// timers that never raised an interrupt: one heartbeat line, then every
// snooze() hung (M1e-a). The K1 code below tests each way S-mode can arm
// its timer, keeps the first that really raises sip.STIP and then really
// traps, and traces what it chose. Everything here only runs when the
// loader reported socId == kRiscvSocK1; other SoCs never enter it.

enum {
	kK1PathSbiTime = 0,		// SBI v0.2 TIME extension (stock Haiku path)
	kK1PathSstc,			// stimecmp CSR written directly (Linux on Sstc)
	kK1PathSbiLegacy,		// legacy SBI v0.1 set_timer (EID 0)
	kK1PathCount
};

static bool sK1 = false;
static uint8 sK1BootPath = kK1PathSbiTime;
static uint8 sK1Path[SMP_MAX_CPUS];
static bool sK1PathPassed[kK1PathCount];
static uint64 sK1TicksPerMs = 24000;
static int32 sK1SetTraced[SMP_MAX_CPUS];
static int32 sK1IrqTraced[SMP_MAX_CPUS];
static int32 sK1IpiTraced[SMP_MAX_CPUS];
static int32 sK1IpiSendTraced = 0;
static volatile int32 sK1IrqCount[SMP_MAX_CPUS];

static const uint64 kK1Stip = 1 << sTimerInt;
static const int32 kK1TraceCount = 3;


// Read stimecmp (CSR 0x14d) with a private trap vector. Returns 0 if the
// read worked (value stored), 1 if it trapped (no Sstc, or firmware left
// menvcfg.STCE off). Interrupts are off during the probe; the trap handler
// skips the 4-byte csrr and returns.
extern "C" uint64 beacon_k1_probe_stimecmp(uint64* value);
asm(
	".text\n"
	".balign 4\n"
	".global beacon_k1_probe_stimecmp\n"
	"beacon_k1_probe_stimecmp:\n"
	"	csrrci	t4, sstatus, 2\n"		// SIE off, old sstatus in t4
	"	csrr	t1, stvec\n"
	"	lla	t2, 1f\n"
	"	csrw	stvec, t2\n"
	"	li	t0, 0\n"
	"	li	t3, 0\n"
	"	csrr	t3, 0x14d\n"			// stimecmp
	"	j	2f\n"
	".balign 4\n"
	"1:	li	t0, 1\n"
	"	csrr	t5, sepc\n"
	"	addi	t5, t5, 4\n"
	"	csrw	sepc, t5\n"
	"	sret\n"
	"2:	csrw	stvec, t1\n"
	"	sd	t3, 0(a0)\n"
	"	andi	t4, t4, 2\n"
	"	csrs	sstatus, t4\n"			// restore SIE
	"	mv	a0, t0\n"
	"	ret\n"
);


static inline void
k1_write_stimecmp(uint64 value)
{
	asm volatile("csrw 0x14d, %0" : : "r"(value) : "memory");
}


static const char*
k1_path_name(int path)
{
	switch (path) {
		case kK1PathSbiTime:	return "sbi-time";
		case kK1PathSstc:		return "sstc-stimecmp";
		case kK1PathSbiLegacy:	return "sbi-legacy";
	}
	return "?";
}


static void
k1_arm(int path, uint64 deadline)
{
	switch (path) {
		case kK1PathSstc:
			k1_write_stimecmp(deadline);
			break;
		case kK1PathSbiLegacy:
			sbi_set_timer_legacy(deadline);
			break;
		default:
			sbi_set_timer(deadline);
			break;
	}
}


static uint64
k1_ticks_to_us(uint64 ticks)
{
	return ticks * 1000 / sK1TicksPerMs;
}


// Interrupts off (SIE = 0): arm 1 ms ahead and watch sip.STIP, which is
// visible whatever sie/SIE say. Passes when STIP clears on disarm and then
// rises between 0.5 and 5 ms after arming.
static bool
k1_poll_test(int path)
{
	k1_arm(path, UINT64_MAX);
	uint64 start = CpuTime();
	bool clearedBefore = false;
	while (CpuTime() - start < sK1TicksPerMs) {
		if ((Sip() & kK1Stip) == 0) {
			clearedBefore = true;
			break;
		}
	}

	uint64 armed = CpuTime();
	k1_arm(path, armed + sK1TicksPerMs);
	bool fired = false;
	uint64 now;
	while ((now = CpuTime()) - armed < 5 * sK1TicksPerMs) {
		if ((Sip() & kK1Stip) != 0) {
			fired = true;
			break;
		}
	}
	uint64 latency = k1_ticks_to_us(now - armed);

	k1_arm(path, UINT64_MAX);
	start = CpuTime();
	bool clearedAfter = false;
	while (CpuTime() - start < sK1TicksPerMs) {
		if ((Sip() & kK1Stip) == 0) {
			clearedAfter = true;
			break;
		}
	}

	bool passed = clearedBefore && fired && latency >= 500 && clearedAfter;
	K1_TIMER_TRACE("K1: timer test %s: %s (STIP clear before %s, rose %s%" B_PRIu64
		" us after a 1000 us deadline, clear after %s) sip %#" B_PRIx64 "\n",
		k1_path_name(path), passed ? "PASS" : "FAIL",
		clearedBefore ? "yes" : "NO", fired ? "" : "never in ",
		fired ? latency : (uint64)5000, clearedAfter ? "yes" : "NO",
		(uint64)Sip());
	return passed;
}


static void
k1_choose_path(kernel_args* args)
{
	sK1TicksPerMs = args->arch_args.timerFrequency / 1000;
	if (sK1TicksPerMs == 0)
		sK1TicksPerMs = 24000;

	cpu_status state = disable_interrupts();

	sbiret version = sbi_get_spec_version();
	sbiret timeExt = sbi_probe_extension(0x54494D45);
	sbiret ipiExt = sbi_probe_extension(0x735049);
	sbiret legacyExt = sbi_probe_extension(0x00);
	K1_TIMER_TRACE("K1: timer: %" B_PRIu64 " Hz (%" B_PRIu64 " ticks/ms), platform "
		"%s, SBI spec %#lx, probe TIME %ld/%ld IPI %ld/%ld legacy-timer "
		"%ld/%ld (error/value)\n", args->arch_args.timerFrequency,
		sK1TicksPerMs, gPlatform == kPlatformSbi ? "SBI" : "not SBI",
		version.value, timeExt.error, timeExt.value, ipiExt.error,
		ipiExt.value, legacyExt.error, legacyExt.value);

	uint64 stimecmp = 0;
	bool sstc = beacon_k1_probe_stimecmp(&stimecmp) == 0;
	K1_TIMER_TRACE("K1: timer: sstatus %#" B_PRIx64 " sie %#" B_PRIx64 " sip %#"
		B_PRIx64 " time %" B_PRIu64 ", stimecmp %s %#" B_PRIx64 "\n",
		(uint64)Sstatus(), (uint64)Sie(), (uint64)Sip(), (uint64)CpuTime(),
		sstc ? "readable (Sstc, STCE on)" : "TRAPS (no Sstc for S-mode)",
		stimecmp);

	sK1PathPassed[kK1PathSbiTime] = k1_poll_test(kK1PathSbiTime);
	if (sstc)
		sK1PathPassed[kK1PathSstc] = k1_poll_test(kK1PathSstc);
	if (legacyExt.error == 0 && legacyExt.value != 0)
		sK1PathPassed[kK1PathSbiLegacy] = k1_poll_test(kK1PathSbiLegacy);

	// Prefer stimecmp (what mainline Linux uses on Sstc harts: no firmware
	// call per tick), then SBI TIME, then legacy.
	if (sK1PathPassed[kK1PathSstc])
		sK1BootPath = kK1PathSstc;
	else if (sK1PathPassed[kK1PathSbiTime])
		sK1BootPath = kK1PathSbiTime;
	else if (sK1PathPassed[kK1PathSbiLegacy])
		sK1BootPath = kK1PathSbiLegacy;
	else
		sK1BootPath = kK1PathSbiTime;

	for (int32 i = 0; i < SMP_MAX_CPUS; i++)
		sK1Path[i] = sK1BootPath;

	K1_TIMER_TRACE("K1: timer path: %s%s\n", k1_path_name(sK1BootPath),
		sK1PathPassed[sK1BootPath] ? "" : " (NO path passed, stock kept)");

	restore_interrupts(state);
}


extern "C" void
beacon_k1_timer_init_percpu(int32 cpu)
{
	// The boot hart runs this before arch_init_timer(): sK1 is still false
	// then and k1_choose_path() covers it.
	if (!sK1 || cpu == 0 || cpu >= SMP_MAX_CPUS)
		return;

	uint64 stimecmp = 0;
	bool sstc = beacon_k1_probe_stimecmp(&stimecmp) == 0;
	if (sK1Path[cpu] == kK1PathSstc && !sstc)
		sK1Path[cpu] = kK1PathSbiTime;
	k1_arm(sK1Path[cpu], UINT64_MAX);
	if (!sstc && sK1BootPath == kK1PathSstc) {
		dprintf("K1: timer cpu %" B_PRId32 ": stimecmp traps, using %s\n",
			cpu, k1_path_name(sK1Path[cpu]));
	}
	K1_TIMER_TRACE("K1: timer cpu %" B_PRId32 ": stimecmp %s %#" B_PRIx64
		", path %s\n", cpu, sstc ? "readable" : "traps", stimecmp,
		k1_path_name(sK1Path[cpu]));
}


extern "C" bool
beacon_k1_timer_irq_ack(int32 cpu)
{
	if (!sK1)
		return false;

	k1_arm(sK1Path[cpu], UINT64_MAX);
	sK1IrqCount[cpu]++;
	if (sK1IrqTraced[cpu] < kK1TraceCount) {
		sK1IrqTraced[cpu]++;
		K1_TIMER_TRACE("K1: timer irq cpu %" B_PRId32 " at %" B_PRId64 " us (%s)\n",
			cpu, system_time(), k1_path_name(sK1Path[cpu]));
	}
	return true;
}


extern "C" void
beacon_k1_note_ipi(int32 cpu)
{
	if (!BEACON_K1_TRACE_ON())
		return;
	if (!sK1 || sK1IpiTraced[cpu] >= kK1TraceCount)
		return;
	sK1IpiTraced[cpu]++;
	dprintf("K1: ipi in cpu %" B_PRId32 " at %" B_PRId64 " us\n", cpu,
		system_time());
}


extern "C" void
beacon_k1_note_ipi_send(uint64 hartMask, uint64 hartMaskBase, long error)
{
	if (!BEACON_K1_TRACE_ON())
		return;
	if (!sK1 || sK1IpiSendTraced >= 8)
		return;
	sK1IpiSendTraced++;
	dprintf("K1: ipi send from cpu %" B_PRId32 " mask %#" B_PRIx64 " base %#"
		B_PRIx64 " -> error %ld\n", smp_get_current_cpu(), hartMask,
		hartMaskBase, error);
}


// Real delivery: interrupts on for a moment with only STIE enabled in sie,
// timer armed 1 ms ahead; the normal trap path (beacon_k1_timer_irq_ack()
// plus timer_interrupt()) has to count it. If the chosen path does not
// trap, try the other paths before giving up.
extern "C" void
beacon_k1_timer_delivery_test(void)
{
	if (!sK1)
		return;

	cpu_status state = disable_interrupts();
	int32 cpu = smp_get_current_cpu();
	uint64 oldSie = Sie();

	// The chosen path first, then the others in preference order.
	int order[kK1PathCount];
	int count = 0;
	order[count++] = sK1BootPath;
	static const int kPreference[kK1PathCount]
		= { kK1PathSstc, kK1PathSbiTime, kK1PathSbiLegacy };
	for (int i = 0; i < kK1PathCount; i++) {
		if (kPreference[i] != sK1BootPath)
			order[count++] = kPreference[i];
	}

	bool delivered = false;
	for (int i = 0; i < count && !delivered; i++) {
		int path = order[i];
		if (i > 0 && !sK1PathPassed[path])
			continue;

		ClearBitsSie((1 << sSoftInt) | (1 << sExternInt));
		SetBitsSie(1 << sTimerInt);
		sK1Path[cpu] = path;
		int32 before = sK1IrqCount[cpu];
		uint64 armed = CpuTime();
		k1_arm(path, armed + sK1TicksPerMs);

		enable_interrupts();
		uint64 now;
		while ((now = CpuTime()) - armed < 10 * sK1TicksPerMs) {
			if (sK1IrqCount[cpu] != before)
				break;
		}
		disable_interrupts();

		delivered = sK1IrqCount[cpu] != before;
		K1_TIMER_TRACE("K1: timer delivery %s: %s after %" B_PRIu64 " us (sip %#"
			B_PRIx64 " sie %#" B_PRIx64 " sstatus %#" B_PRIx64 ")\n",
			k1_path_name(path), delivered ? "TRAP" : "NO TRAP",
			k1_ticks_to_us(now - armed), (uint64)Sip(), (uint64)Sie(),
			(uint64)Sstatus());
		if (delivered && path != sK1BootPath) {
			sK1BootPath = path;
			for (int32 c = 0; c < SMP_MAX_CPUS; c++)
				sK1Path[c] = path;
		}
		if (!delivered)
			k1_arm(path, UINT64_MAX);
	}
	if (!delivered)
		sK1Path[cpu] = sK1BootPath;

	SetBitsSie(oldSie & ((1 << sSoftInt) | (1 << sExternInt)));
	dprintf("K1: timer: USING %s, %" B_PRIu64 " ticks/ms (probe results: "
		"sbi-time %s, sstc %s, sbi-legacy %s; delivery %s)\n",
		k1_path_name(sK1BootPath),
		sK1TicksPerMs, sK1PathPassed[kK1PathSbiTime] ? "pass" : "fail",
		sK1PathPassed[kK1PathSstc] ? "pass" : "fail",
		sK1PathPassed[kK1PathSbiLegacy] ? "pass" : "fail",
		delivered ? "trapped" : "NOTHING TRAPPED");

	restore_interrupts(state);
}


// #pragma mark -


void
arch_timer_set_hardware_timer(bigtime_t timeout)
{
/*
	dprintf("arch_timer_set_hardware_timer(%" B_PRIu64 "), cpu: %" B_PRId32 "\n", timeout,
		smp_get_current_cpu());
*/
	uint64 scaledTimeout = (static_cast<__uint128_t>(timeout) * sTimerConversionFactor) >> 32;

	SetBitsSie(1 << sTimerInt);

	if (sK1) {
		int32 cpu = smp_get_current_cpu();
		uint64 now = CpuTime();
		k1_arm(sK1Path[cpu], now + scaledTimeout);
		if (sK1SetTraced[cpu] < kK1TraceCount) {
			sK1SetTraced[cpu]++;
			K1_TIMER_TRACE("K1: set timer cpu %" B_PRId32 " %s deadline %" B_PRIu64
				" now %" B_PRIu64 " (+%" B_PRId64 " us) sie %#" B_PRIx64
				" sstatus %#" B_PRIx64 "\n", cpu, k1_path_name(sK1Path[cpu]),
				now + scaledTimeout, now, timeout, (uint64)Sie(),
				(uint64)Sstatus());
		}
		return;
	}

	switch (gPlatform) {
		case kPlatformMNative:
			MSyscall(kMSyscallSetTimer, true, gClintRegs->mtime + scaledTimeout);
			break;
		case kPlatformSbi: {
			sbi_set_timer(CpuTime() + scaledTimeout);
			break;
		}
		default:
			;
	}
}


void
arch_timer_clear_hardware_timer()
{
	ClearBitsSie(1 << sTimerInt);

	if (sK1) {
		k1_arm(sK1Path[smp_get_current_cpu()], UINT64_MAX);
		return;
	}

	switch (gPlatform) {
		case kPlatformMNative:
			MSyscall(kMSyscallSetTimer, false);
			break;
		case kPlatformSbi: {
			sbi_set_timer(UINT64_MAX);
			break;
		}
		default:
			;
	}
}


int
arch_init_timer(kernel_args *args)
{
	sTimerConversionFactor = (1LL << 32) * args->arch_args.timerFrequency / 1000000LL;

	// Beacon: K1 only; picks the timer path (traces "K1: timer ...").
	if (args->arch_args.socId == kRiscvSocK1) {
		k1_choose_path(args);
		sK1 = true;
	}

	return B_OK;
}
