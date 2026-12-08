# Wave511 DMA: copy dwmac's ccache flush, not the display alias

Search this file for: `create_area`, `get_memory_map`, `map_physical_memory`, `_FlushPhys`, `Flush64`, `gFrameBufferAliasOffset`, `0x400000000`, `B_UNCACHED_MEMORY`, `GPIO62`.

Not run on hardware. This is which calls already in the tree a Wave511 driver should use. There is no `dma_sync_single_for_device` in this tree. Do not add one and do not name a new helper. Linux's green or partial frame on the VisionFive 2 was a cache sync, and the matching code here is `DwmacDevice::_FlushPhys`.

The method is the SoC bus, not the board. VisionFive 2 is the same JH7110. VisionFive 2 Lite (JH7110S) is the same bus. Do not branch on the board name. Do not touch GPIO62. On the Lite that pin is the USB switch. On the Orange Pi RV it is Wi-Fi reset. The video driver has no GPIO.

## Calls

| What | Call | Declared in | Where it is used |
|---|---|---|---|
| Allocate one buffer the device can read | `create_area` | `headers/os/kernel/OS.h` (drivers include it through `headers/os/drivers/KernelExport.h`) | `DwmacDevice::_AllocateRings` in `src/add-ons/kernel/drivers/network/ether/dwmac/Dwmac.cpp` |
| Physical address to program into the device | `get_memory_map` | `headers/os/drivers/KernelExport.h` | same function |
| Map the L2 flush register | `map_physical_memory` | `headers/os/drivers/KernelExport.h` | `DwmacDevice::_Jh7110MapBlocks` in that file, through the file-local `map_page` |
| Write the buffer back and drop the CPU's copy | no exported function. Copy the body of `DwmacDevice::_FlushPhys` and the file-local `io_fence` | both in `Dwmac.cpp` | `_QueueTx`, `_WaitForRxFrame`, `_RecycleRx`, `_FlushDesc` |

`DwmacDevice::_FlushPhys` is private. Do not call it from the video driver.

Allocation, as `_AllocateRings` does it:

```c
fDmaArea = create_area(name, &base, B_ANY_KERNEL_ADDRESS, fDmaSize,
    B_32_BIT_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
get_memory_map(base, fDmaSize, &entry, 1);
fDmaPhys = entry.address;
```

`B_32_BIT_CONTIGUOUS` is the lock mode in `OS.h`: one physical run, below 4 GiB. dwmac passes it because this board has 8 GiB and that driver keeps the descriptor high half zero (`dwmac/README.md`). `get_memory_map` with one entry is valid only because the area is contiguous. `physical_entry` is in `KernelExport.h`. Free the area with `delete_area` (`OS.h`).

Update 2026-12-05: the driver now takes its buffers from the Beacon DMA
pool first (`headers/private/drivers/beacon_dma_pool.h`,
[DMA-POOL.md](DMA-POOL.md)), a contiguous region below 4 GiB reserved at
boot, because long `B_32_BIT_CONTIGUOUS` runs disappear after hours of use.
The block's `phys` and cached `virt` are used exactly like the area above
(same flush rules); `create_area` is the fallback.

That physical address is the memory-port DDR address. Hand that value to the Wave511. Do not add `0x400000000`.

## Flush

Constants in `src/add-ons/kernel/drivers/network/ether/dwmac/Dwmac.h`:

* `kJh7110CcacheBase` = `0x02010000`
* `kJh7110CcacheFlush64` = `0x200`
* `kJh7110CacheLine` = `64`

`_Jh7110MapBlocks` maps one page at `kJh7110CcacheBase` with `map_physical_memory` and takes `Flush64` as `uint64` at offset `0x200`. `_FlushPhys` then:

1. `io_fence()` (`fence iorw, iorw` on RISC-V, in `Dwmac.cpp`)
2. for each 64-byte line, store the line's physical address to that register
3. `io_fence()` after each store

Vendor U-Boot uses that register for both a flush and an invalidate. One function covers both directions. There is no second call.

Same order as dwmac:

* CPU wrote the buffer, device will read it: `_FlushPhys` on the buffer, then on the descriptor, then tell the device (`_QueueTx`).
* Device wrote the buffer, CPU will read it: `_FlushPhys` on the descriptor before testing OWN, then `_FlushPhys` on the buffer before the CPU reads it (`_WaitForRxFrame`).
* Buffer goes back to the device: `_FlushPhys` again so a dirty CPU line cannot land on top of new DMA data (`_RecycleRx`).

Do this on every buffer from the first frame. A flush of only part of the buffer, or a flush after the device has been pointed at it, is the partial picture. The address written to `Flush64` is the same memory-port address from `get_memory_map`. The boot loader subtracts the uncached alias before a `Flush64` write (`beacon_flush_display_range` in `src/system/boot/platform/efi/arch/riscv64/arch_dtb.cpp`). An alias address in that register does not flush the line the device reads.

`DMAResource` (`src/system/kernel/device_manager/dma_resources.h`, `DMAResource::Init`, `CreateBounceBuffer`) does not flush. Do not use it as the sync.

## Display path: fixed alias, not an API

The DC8200 does not snoop the L2. The EFI loader does not allocate the frame buffer with `create_area`, and it does not pass `B_UNCACHED_MEMORY`.

On root compatible `starfive,jh7110` or `starfive,jh7110s`, `arch_dtb.cpp` sets `gFrameBufferAliasOffset = 0x400000000` (`src/system/boot/platform/efi/video.cpp` defines it, `src/system/boot/platform/efi/efi_platform.h` declares it). `platform_switch_to_logo` and `beacon_draw_riscv_screen` add that offset to the GOP frame buffer base. The CPU then draws through the uncached system port (JH7110 TRM table 2-4: memory port `0x4000_0000` plus this offset). The display controller is programmed with the real DDR address, the alias subtracted (`arch_start.cpp`, the `BEACON_DC_REPLAY` block). `arch_mmu.cpp` subtracts the same offset before reserving the pages.

`beacon_flush_display_range` (`arch_dtb.cpp`) is the loader's one-shot `Flush64` of that range, so U-Boot's cached logo cannot be written back over the splash. It is not linked into a kernel driver. `frame_buffer_flusher` in `src/system/kernel/arch/riscv64/arch_platform.cpp` is static, walks only the boot frame buffer, and returns without starting when `physical_buffer.start >= 0x400000000`. Neither is a buffer sync a driver can call.

`B_UNCACHED_MEMORY` (`KernelExport.h`) is not a working uncached RAM mapping on this CPU. `map_physical_memory` with no memory-type bit asks for it (`vm_map_physical_memory` in `src/system/kernel/vm/vm.cpp`), and `arch_vm_set_memory_type` in `src/system/kernel/arch/riscv64/arch_vm.cpp` returns `B_OK` without changing the page. The U74 has no Svpbmt. dwmac's README says page attributes cannot make RAM uncached. That README is stale where it says the JH7110 has no uncached DRAM alias: the alias exists, and only the loader uses it, for the scanout buffer. The rest of that note is why dwmac flushes.

Do not copy the alias for Wave511.

* The alias is applied to one buffer the firmware already owned. Wave511 allocates bitstream and frame buffers later. Nothing in the tree turns a `create_area` result into that alias.
* The CPU still writes those buffers through the cached pointer `create_area` returns. The alias does not snoop those writes. The splash bug is the same failure: dirty L2 lines written through the cached port land on top of uncached-port data. The loader still has to call `beacon_flush_display_range` before it draws.
* Linux's green or top-only frame was fixed by syncing every buffer (`dma_sync_single_for_device`), which is `_FlushPhys`, not by mapping the scanout alias.

If a decoded frame is also the scanout buffer, the DC8200 still wants the memory-port address. Flush that range before the display reads it, for the same reason as the splash. Do not program the display with the alias.

## SD

`dw_mmc` does not DMA. `DoIO` uses `_TransferPio` so it needs no cache maintenance (`src/add-ons/kernel/busses/mmc/dw_mmc/DwMmc.cpp`, `README.md`). The README's future IDMAC note is the same register dwmac already uses: descriptors in a physically contiguous area, flush descriptors and TX buffers before the start, invalidate RX buffers after, SiFive L2 `FLUSH64` at `0x2010000 + 0x200`. There is no SD function to call. `pwmdac_jh7110` is also PIO; its README names the same `Flush64` only as a later DMA step, and that code is not written.

## What not to key off

The loader turns the display alias on for `starfive,jh7110` and `starfive,jh7110s`. It does not look at "Orange Pi RV", "VisionFive 2", or "VisionFive 2 Lite". dwmac's flush does not either: the L2 controller address is fixed. Copy that. The Lite check in `docs/beacon/VIDEO.md` is "confirm the bus is still non-coherent", not a second DMA implementation.
