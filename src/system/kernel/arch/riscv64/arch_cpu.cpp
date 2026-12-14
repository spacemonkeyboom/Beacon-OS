/*
 * Copyright 2019, Adrien Destugues, pulkomandy@pulkomandy.tk.
 * Distributed under the terms of the MIT License.
 */


#include <KernelExport.h>

#include <arch/cpu.h>
#include <boot/kernel_args.h>
#include <vm/VMAddressSpace.h>
#include <commpage.h>
#include <elf.h>
#include <Htif.h>
#include <platform/sbi/sbi_syscalls.h>
#include <arch/riscv64/beacon_k1_timer.h>

#include <algorithm>


extern "C" void SVec();

extern uint32 gPlatform;

// Beacon: arch_jh7110_restart.cpp
void arch_jh7110_restart_init(kernel_args* args);
void arch_jh7110_restart_prepare(bool reboot);
// Beacon: arch_k1_restart.cpp (SpacemiT K1 + P1 PMIC)
void arch_k1_restart_init(kernel_args* args);
void arch_k1_restart_prepare(bool reboot);


status_t
arch_cpu_preboot_init_percpu(kernel_args *args, int curr_cpu)
{
	// dprintf("arch_cpu_preboot_init_percpu(%" B_PRId32 ")\n", curr_cpu);
	return B_OK;
}


status_t
arch_cpu_init_percpu(kernel_args *args, int curr_cpu)
{
	SetStvec((uint64)SVec);
	SstatusReg sstatus{.val = Sstatus()};
	sstatus.ie = 0;
	sstatus.fs = extStatusInitial; // enable FPU
	sstatus.xs = extStatusOff;
	// Beacon: vector unit off. Firmware may hand over with sstatus.VS on
	// (SpacemiT K1 vendor OpenSBI sets mstatus.VS, "Enable Vector context"),
	// and new threads copy sstatus, so every thread would run with V enabled
	// while the kernel never saves V registers. With VS = Off any vector
	// instruction traps cleanly instead. Also the GhostWrite mitigation for
	// T-Head C906/C910. No-op on cores without V (JH7110 U74: VS reads 0).
	sstatus.vs = extStatusOff;
	SetSstatus(sstatus.val);
	SetBitsSie((1 << sTimerInt) | (1 << sSoftInt) | (1 << sExternInt));
	// Beacon: K1 per-hart timer path check (no-op elsewhere).
	beacon_k1_timer_init_percpu(curr_cpu);

	SetScounteren((1U << riscvCounterCycle)
			| (1U << riscvCounterTime)
			| (1U << riscvCounterInstRet));

	return B_OK;
}


status_t
arch_cpu_init(kernel_args *args)
{
	for (uint32 curCpu = 0; curCpu < args->num_cpus; curCpu++) {
		cpu_ent* cpu = &gCPU[curCpu];

		cpu->arch.hartId = args->arch_args.hartIds[curCpu];

		cpu->topology_id[CPU_TOPOLOGY_PACKAGE] = 0;
		cpu->topology_id[CPU_TOPOLOGY_CORE] = curCpu;
		cpu->topology_id[CPU_TOPOLOGY_SMT] = 0;

		for (unsigned int i = 0; i < CPU_MAX_CACHE_LEVEL; i++)
			cpu->cache_id[i] = -1;
	}

	uint64 conversionFactor
		= (1LL << 32) * 1000000LL / args->arch_args.timerFrequency;

	__riscv64_setup_system_time(conversionFactor);

	return B_OK;
}


status_t
arch_cpu_init_post_vm(kernel_args *args)
{
	// Set address space ownership to currently running threads
	for (uint32 i = 0; i < args->num_cpus; i++) {
		VMAddressSpace::Kernel()->Get();
	}

	// Beacon: map I2C5/SYSCRG for the JH7110 PMIC restart path
	arch_jh7110_restart_init(args);
	// Beacon: map TWSI8/APBC/MPMU/WDT for the K1 restart path (K1 only)
	arch_k1_restart_init(args);

	return B_OK;
}


status_t
arch_cpu_init_post_modules(kernel_args *args)
{
	return B_OK;
}


void
arch_cpu_sync_icache(void *address, size_t len)
{
	FenceI();

	if (smp_get_num_cpus() > 1) {
		memory_full_barrier();
		sbi_remote_fence_i(0, -1);
	}
}


void
arch_cpu_invalidate_tlb_range(intptr_t, addr_t start, addr_t end)
{
	addr_t kernelStart = std::max<addr_t>(start, KERNEL_BASE);
	addr_t kernelEnd   = std::min<addr_t>(end,   KERNEL_TOP);

	addr_t userStart = std::max<addr_t>(start, USER_BASE);
	addr_t userEnd   = std::min<addr_t>(end,   USER_TOP);

	if (kernelStart <= kernelEnd) {
		int64 numPages = kernelStart / B_PAGE_SIZE - kernelEnd / B_PAGE_SIZE;
		while (numPages-- >= 0) {
			FlushTlbPage(start);
			start += B_PAGE_SIZE;
		}
	}

	if (userStart <= userEnd) {
		int64 numPages = userStart / B_PAGE_SIZE - userEnd / B_PAGE_SIZE;
		while (numPages-- >= 0) {
			FlushTlbPageAsid(start, 0);
			start += B_PAGE_SIZE;
		}
	}
}


void
arch_cpu_invalidate_tlb_list(intptr_t, addr_t pages[], int num_pages)
{
	for (int i = 0; i < num_pages; i++) {
		addr_t page = pages[i];
		if (IS_KERNEL_ADDRESS(page))
			FlushTlbPage(page);
		else
			FlushTlbPageAsid(page, 0);
	}
}


void
arch_cpu_global_tlb_invalidate(void)
{
	FlushTlbAll();
}


void
arch_cpu_user_tlb_invalidate(intptr_t)
{
	FlushTlbAllAsid(0);
}


status_t
arch_cpu_shutdown(bool reboot)
{
	if (gPlatform == kPlatformSbi) {
		// Beacon: JH7110 + AXP15060: clean I2C5 and do the PMIC write
		// ourselves; returns only if the board is still running.
		arch_jh7110_restart_prepare(reboot);
		// Beacon: K1 + P1 PMIC (the RV2 vendor OpenSBI has no SRST device).
		arch_k1_restart_prepare(reboot);
		sbi_system_reset(
			reboot ? SBI_RESET_TYPE_COLD_REBOOT : SBI_RESET_TYPE_SHUTDOWN,
			SBI_RESET_REASON_NONE);
	}

	HtifShutdown();
	return B_ERROR;
}
