# Wave511 on this Haiku tree: clocks, resets, power, mapping, interrupts

Consumer: a future driver for `vpu_dec` at physical `0x130a0000`, compatible `starfive,vdec`. This note does not specify that driver. It records only calls that already exist in this tree.

Searched: `headers/os/drivers/bus/FDT.h`, `src/add-ons/kernel/bus_managers/fdt/fdt_module.cpp`, `headers/private` and `src/system/kernel` for a clock manager, reset manager, or power-domain module, and the JH7110 drivers `pwmdac_jh7110`, `dw_mmc`, `dwmac`, `cdns3_jh7110`, and `starfive` PCIe.

There is no `fdt_clock`, `clock_manager`, `reset_manager`, or power-domain module. `fdt_device_module_info` has no clock, reset, or power method. Nothing in the kernel drivers reads the FDT properties `clocks`, `clock-names`, `resets`, `reset-names`, or `power-domains`. The one mention of a `"clocks"` property is a comment in `StarFivePCIe.cpp`; the code under it uses a hardcoded CRG index.

The Linux name `JH7110_PD_VDEC` appears only as prose in `docs/beacon/FINDINGS.md`. It is not a Haiku symbol.

## Verdict

| Need | Exists as a kernel API? | What a driver actually calls |
|---|---|---|
| Enable an FDT clock | No | Local MMIO. Set bit 31 of SYSCRG word `index`. Not by `clock-names`, and not by walking the `clocks` property. |
| Deassert an FDT reset | No | Local MMIO. Clear the bit in the CRG assert word at `0x2f8 + 4*(index/32)`, then poll the status word at `0x308`. |
| Turn on an FDT power domain | No | No function, no Haiku name for `JH7110_PD_VDEC`. Closest things are a clock gate, a reset status bit, or a raw syscon store. None of those is the VDEC domain. |
| Map a physical range | Yes | `map_physical_memory` in `headers/os/drivers/KernelExport.h`. |
| Register FDT interrupt 13 | Yes, two calls | `fdt_device_module_info::get_interrupt`, then `install_io_interrupt_handler`. |

The Lite (JH7110S) uses the same functions and the same SYSCRG layout. No second API. Do not touch GPIO62 from the decoder path. `cdns3_jh7110` drives GPIO62 only on Lite, as the USB port switch, and `dw_mmc` can drive GPIO62 as the Orange Pi RV Wi-Fi reset. Those are not clock, reset, or power calls.

Nothing in this tree looks up `clock-names`. The indices below are from the same Linux header the working audio driver already trusts.

`refs/jh7110/linux/include/dt-bindings/clock/starfive,jh7110-crg.h` and the reset header beside it. That clock header's `JH7110_SYSCLK_PWMDAC_APB` is 157 and `JH7110_SYSRST_PWMDAC_APB` is 96. `pwmdac_jh7110` uses those two numbers and the jack works on the Orange Pi RV, so this numbering is the one Haiku programs. In that same header the Wave511 lines are:

| Linux macro | Index | Haiku word |
|---|---|---|
| `JH7110_SYSCLK_VDEC_AXI` | 69 | `JH7110_SYSCLK(69)`, parent of the AXI gate |
| `JH7110_SYSCLK_WAVE511_AXI` | 70 | gate, `axi_clk` |
| `JH7110_SYSCLK_WAVE511_BPU` | 71 | divider, `bpu_clk` |
| `JH7110_SYSCLK_WAVE511_VCE` | 72 | divider, `vce_clk`. Measure the rate. Do not copy it onto the Lite |
| `JH7110_SYSCLK_WAVE511_APB` | 73 | gate, `apb_clk` |
| `JH7110_SYSCLK_VDEC_MAIN` | 75 | gate |
| `JH7110_SYSCLK_NOC_BUS_VDEC_AXI` | 76 | gate, `noc_bus` |
| `JH7110_SYSRST_WAVE511_AXI` | 47 | `rst_axi` |
| `JH7110_SYSRST_WAVE511_BPU` | 48 | `rst_bpu` |
| `JH7110_SYSRST_WAVE511_VCE` | 49 | `rst_vce` |
| `JH7110_SYSRST_WAVE511_APB` | 50 | `rst_apb` |
| `JH7110_SYSRST_VDEC_MAIN` | 52 | |
| `JH7110_SYSRST_AXIMEM0_AXI` | 53 | vendor reset-name `rst_sram` |

`JH7110_SYSCLK(n)` and `jh7110_sys_reset()` already live in `pwmdac_jh7110/Jh7110Audio.h`. A Wave511 driver should duplicate those two helpers or move them later. It should not include the audio header. The header is GPL-adjacent only by the facts it copied; the helpers themselves are MIT. The clock and reset numbers are facts from `starfive,jh7110-crg.h` (GPL-2.0 OR MIT). Record them as numbers, the way `Pwmdac.cpp` records 157 and 96. Do not paste the Linux header into the driver.

The first driver on the RV should read these words and log them. Do not set the gate bit and do not pulse the resets until that log has been seen in a boot. Turning the block on inside a probe that nobody has booted is how a later image wedges the display. VisionFive 2 uses the same indices. On the Lite, log the VCE divider and compare it with the RV before changing it.

## FDT node access

Header: `headers/os/drivers/bus/FDT.h`.

The parent of a driver node is the FDT device. Drivers do not `get_module` the FDT bus. They take the module off that node:

```c
status_t (*get_driver)(device_node *node, driver_module_info **_module,
                void **_cookie);
```

Declared on `device_manager_info` in `headers/os/drivers/device_manager.h`. The device-manager module name is `B_DEVICE_MANAGER_MODULE_NAME` (`"system/device_manager/v1"`). The FDT device driver published by `fdt_module.cpp` is named `"bus_managers/fdt/driver_v1"`.

`fdt_device_module_info` methods that exist:

- `get_prop(dev, name, &len)` returns the raw property, or `NULL`.
- `get_reg(dev, ord, &regs, &len)` reads one `reg` entry. `ord` 0 is the first range. Implemented by `fdt_device_get_reg` in `fdt_module.cpp`. Address and size cells come from the parent `#address-cells` and `#size-cells`.
- `get_interrupt(dev, ord, &interruptController, &interrupt)` reads one interrupt. Pass `NULL` for the controller when the number is all you need.
- `get_interrupt_map`, `print_interrupt_map`, `lookup_interrupt_map` are for an `interrupt-map` (the PCIe path). A direct `interrupts = <13>` node does not use them.

Call site, `pwmdac_jh7110/kernel_interface.cpp`, `pwmdac_init_driver`: `get_fdt` calls `gDeviceManager->get_driver` on the parent, then `module->get_reg(fdt, 0, &base, &size)` fills the PWM-DAC physical base. It never reads `clocks` or `clock-names`. The same `get_reg` / `get_interrupt` pair is in `dwmac/kernel_interface.cpp` `read_config` and `dw_mmc/kernel_interface.cpp` `read_config`.

`get_interrupt` (`fdt_device_get_interrupt`): if the parent `#interrupt-cells` is 1 or 2, the value is the first cell of that entry, with no added base. The `+ 32` SPI / `+ 16` PPI adjustment runs only when `#interrupt-cells` is 3 (GIC). JH7110 PLIC sources, including interrupt 13, take the 1-cell path. `arch/riscv64/arch_int.cpp` then uses that number as the PLIC source (`priority[irq]`, enable bit `irq % 32`). Do not add 32.

## Clocks

No kernel function enables an FDT clock.

Hardware fact used by every JH7110 driver here, stated in `pwmdac_jh7110/Jh7110Audio.h`: SYSCRG is at `0x13020000`. Clock `n` is the 32-bit word at byte offset `n * 4`. Bit 31 is the gate (`JH7110_CLK_ENABLE`, also `kCrgEnable` / `kCrgClkEnable` / `kJh7110ClkEnable` in the other drivers). Bits 27:24 are the mux. Bits 23:0 are the divider. Drivers that only want the gate on do not rewrite the mux or the divider, except the two cases named below.

`pwmdac` does not enable clocks by index from the `clocks` property, and it does not enable them by `clock-names`. `PwmdacSink::_EnableClocks` in `Pwmdac.cpp` writes fixed SYSCRG indices from Linux `clk-starfive-jh7110-sys.c`, compiled in as constants:

- `kClkApb0 = JH7110_SYSCLK(12)` — only if bit 31 is already off
- `kClkPwmdacApb = JH7110_SYSCLK(157)` — `|= JH7110_CLK_ENABLE`
- `kClkPwmdacCore = JH7110_SYSCLK(158)` — same, and if the divider field is 0 it ORs in 12 first

`JH7110_SYSCLK(n)` is `(n) * 4`, the byte offset. The store is `fSysCrg[offset / 4]`.

Other real call sites, all file-local, all the same gate bit:

- `DwmacDevice::_Jh7110ClockOn(volatile uint32* crg, uint32 index, const char* what)` in `dwmac/Dwmac.cpp`. Called from `_Jh7110Bringup` with hardcoded indices such as `kSysClkGmac1Axi` (98). `index` is the word index, not a byte offset: the store is `crg[index]`. The `const char*` is a log label, not a `clock-names` lookup.
- `EnableClock(addr_t crgBase, uint32 index, const char* name)` in `busses/pci/starfive/StarFivePCIe.cpp`. Word address is `crgBase + 4 * index`. `EnableClocksAndResets` calls it for `kSysClkNocBusStgAxi` (96, comment `JH7110_SYSCLK_NOC_BUS_STG_AXI`) and STG CRG indices. Again a log label, not a property walk. The name `noc_bus_stg_axi` is not the WAVE511 `noc_bus` clock.
- `clock_on(vuint32* crg, uint32 index, const char* name)` in `cdns3_jh7110.cpp`. Same word-index store. `cdns3_power_up` calls it for STG indices (`kStgClkUsb0Axi` and the rest) and uses SYS word `kSysClkUsb125m` (95) for the 125 MHz divider.

`dw_mmc` is the exception that usually does not enable clocks. `DwMmcHost::_CheckJh7110Clocks` maps SYSCRG read-only and bails if the AHB or card gate is off or the AHB reset status bit is clear. The only write is the VisionFive 2 Lite `sdio1` branch: if that controller is gated, in reset, or not at divider 8, it remaps read-write, sets bit 31 on `kJh7110SysClkSdio0Ahb + index` and `kJh7110SysClkSdio0Card + index`, forces the divider to `kLiteSdcardDivider` (8), and clears the reset bit. Same registers. Not a different API. Not used for any other node.

`I2sHdmi.cpp` gates the same way (`_SetClock`, then `fVout[kVoutClkHdmiTxMclk / 4] |= JH7110_CLK_ENABLE` on VOUTCRG at `0x295c0000`). VOUTCRG is a different block from SYSCRG. Nothing in the tree says the WAVE511 clocks live there.

Every one of these maps SYSCRG with `map_physical_memory` of `B_PAGE_SIZE` (or the PCIe helper's block size) at `0x13020000`. The clock words and the reset words those drivers use sit in that first page: the highest clock index in these drivers is 167, and the reset words are at `0x2f8` and `0x308`.

Order used by `pwmdac`, `dwmac`, and `cdns3`: clocks on, then the reset pulse or deassert. `dwmac` holds the MAC in reset before opening clocks if firmware had left it running, then pulses the reset after the gates are on. Comments cite Linux `reset-starfive-jh71x0.c`: deasserting while the clock is gated can hang the reset block.

## Resets

No kernel function deasserts an FDT reset. No driver reads `resets` or `reset-names`.

SYS reset layout, from `Jh7110Audio.h` (the same offsets are `kSysRstAssert` / `kSysRstStatus` in `Dwmac.h` and `StarFivePCIe.h`, and `kJh7110SysRstAssert` / `kJh7110SysRstStatus` in `DwMmc.h`):

- Assert words start at byte `0x2f8`. A set bit holds the block in reset.
- Status words start at byte `0x308`. A set bit means the block is out of reset.
- Bit for index `n` is `1u << (n % 32)`, in word `n / 32`.

```c
#define JH7110_SYSRST_ASSERT(n)     (0x2f8 + 4 * ((n) / 32))
#define JH7110_SYSRST_STATUS(n)     (0x308 + 4 * ((n) / 32))
#define JH7110_RST_BIT(n)           (1u << ((n) % 32))
```

The only function that both asserts and deasserts a SYS reset by index is local to the audio add-on. It is not a kernel export.

Header declaration, `pwmdac_jh7110/Jh7110Audio.h`:

```c
status_t jh7110_sys_reset(volatile uint32* sysCrg, uint32 index, bool assert,
    const char* who);
```

Definition, `pwmdac_jh7110/Engine.cpp`: ORs or clears `JH7110_RST_BIT(index)` in the assert word, `fence iorw, iorw`, then polls the status word for up to 1 ms (`spin(1)` a thousand times). `assert == true` waits for the status bit to read 0. `assert == false` waits for it to read 1. Timeout returns `B_TIMED_OUT`.

Call site, `PwmdacSink::_EnableClocks`: after the clock gates, `jh7110_sys_reset(fSysCrg, kRstPwmdacApb, true, fName)` then the same with `false`. `kRstPwmdacApb` is 96. `I2sHdmi.cpp` does the same for `kRstI2stx0Apb` (101) and `kRstI2stx0Bclk` (102).

Other real deassert sites, different local functions, same bit meaning:

- `DeassertReset(addr_t crgBase, uint32 assertOffset, uint32 statusOffset, uint32 id, const char* name)` in `StarFivePCIe.cpp`. Clears the assert bit if set, polls status for 1 ms, returns `B_TIMED_OUT` otherwise. SYS call: `DeassertReset(fSysCrgBase, kSysRstAssertOffset, kSysRstStatusOffset, kSysRstNocBusStgAxi, "noc_bus_stg_axi")` with offsets `0x2f8` / `0x308` and id 30. STG resets use STG offsets `kStgRstAssertOffset` / `kStgRstStatusOffset`, not the SYS words.
- `DwmacDevice::_Jh7110Bringup` does not call a helper. It ORs the mask into `*rstAssert`, polls with `reset_wait` for status 0, then ANDs the mask off and polls for status == mask. GMAC1 uses `kSysRstAssert` / `kSysRstStatus`. GMAC0 uses AONCRG, not SYSCRG.
- `reset_deassert(vuint32* crg, uint32 id, const char* name)` in `cdns3_jh7110.cpp` is STG CRG only (`kStgRstAssert` 0x74, `kStgRstStatus` 0x78). `cdns3_power_up` calls it for `kStgRstUsb0Pwrup`, `kStgRstUsb0Apb`, `kStgRstUsb0Axi`, `kStgRstUsb0UtmiApb`.
- The Lite `sdio1` branch of `DwMmcHost::_CheckJh7110Clocks` clears one assert bit and polls status. It does not pulse (no assert-then-deassert).

VOUTCRG resets are a different pair: assert at `0x48`, status at `0x4c` (`I2sHdmi.cpp`). Not the SYS reset words.

## Power domain

Haiku has no power-domain API on this tree. There is no function that turns a domain on, no phandle walker for `power-domains`, and no Haiku enum or constant named `JH7110_PD_VDEC` or anything else for the VDEC domain. Do not invent one.

Closest things that do exist, none of which is that domain:

1. A SYSCRG clock gate. Bit 31 of clock word `n`, as in the Clocks section. This is what the drivers use to turn a block's clock on.
2. A SYS reset status bit. `HdmiSink::_VoutTopRunning` in `I2sHdmi.cpp` is the only place that talks about a power domain. It does not switch the domain. It refuses to touch VOUTCRG and the HDMI TX unless the display domain is already up, and it decides that by reading two SYSCRG bits: clock `kClkVoutTopAhb` (index 61) gate set, and reset `kRstVoutTopSrc` (index 43) status bit set. Comment in that function: the loader's display replay leaves it that way. There is no matching helper for a VDEC domain.
3. A raw syscon store. `cdns3_power_up` is not a power-domain call despite the name. It maps STG syscon `0x10240000` and SYS syscon `0x13030000` and writes USB strap bits at STG offset `0x4` (`update(usb.stgSyscon, kStgUsbMode, ...)`). `dwmac` writes a PHY interface-select field in AON or SYS syscon. `StarFivePCIe.cpp` `SysconUpdate` / `UpdateReg` does the same class of masked store for the PCIe STG syscon. No register in those drivers is identified as the VDEC power switch.

There is also no PMU base, no `power-domains` property read, and no syscon offset in this tree that the code labels as a video power domain.

## Mapping a physical range

Header: `headers/os/drivers/KernelExport.h`.

```c
extern area_id map_physical_memory(const char *areaName,
                phys_addr_t physicalAddress, size_t size, uint32 flags,
                uint32 protection, void **_mappedAddress);
```

`flags` is the address specification. These drivers pass `B_ANY_KERNEL_ADDRESS`.

`protection` is what makes the mapping read-only or read-write:

- Read-only: `B_KERNEL_READ_AREA`.
- Read-write: `B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA`.

Both flags are in that header (`1 << 4` and `1 << 5`).

Read-only call site: `DwMmcHost::_CheckJh7110Clocks` maps `"jh7110 syscrg (dw_mmc check)"` at `kJh7110SysCrgBase` for `B_PAGE_SIZE` with protection `B_KERNEL_READ_AREA` only. It `delete_area`s that area before any write. The Lite rewrite maps a second area with both protection flags.

Read-write call sites:

- `jh7110_map_page` in `pwmdac_jh7110/Engine.cpp` always passes `B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA` for one page. `PwmdacSink` uses it for the PWM-DAC registers and for the SYS IOMUX. The engine uses it for SYSCRG.
- `DwmacDevice::Init` maps `"dwmac registers"` at `fConfig.physBase` for `fConfig.physSize` with both flags. `_Jh7110MapBlocks` uses the same pair for SYSCRG, AONCRG, and the syscons, one page each.
- `Cdns3Jh7110::Map` and the `map_physical_memory` calls in `StarFivePCIe.cpp` use the same read-write pair.

Unmap with `delete_area(area)` when the `area_id` is `>= 0`.

`vm_map_physical_memory` in `src/system/kernel/vm/vm.cpp`: if `flags` has no `B_MEMORY_TYPE_MASK` bits, the area defaults to `B_UNCACHED_MEMORY` (weak, so an existing type on that range can override). The JH7110 drivers do not pass `B_UNCACHED_MEMORY` themselves. They pass only `B_ANY_KERNEL_ADDRESS`.

`get_reg` returns the physical base and size. The driver then passes those to `map_physical_memory`. `get_reg` does not map anything.

## Interrupt 13

Two calls. No other registration API is used by these FDT drivers.

1. `fdt_device_module_info::get_interrupt` in `headers/os/drivers/bus/FDT.h`, implemented by `fdt_device_get_interrupt`.

Call site, `dwmac/kernel_interface.cpp` `read_config`:

```c
config.irqFromDt = module->get_interrupt(device, 0, NULL, &config.irq);
```

Index 0 is the first interrupt. The third argument is the interrupt-controller node; these drivers pass `NULL`. The number comes back in a `uint64`. `dw_mmc` `read_config` is the same call. If it returns false, `dwmac` and `dw_mmc` fall back to a hardcoded PLIC number and log that. A node that actually has `interrupts` does not need that fallback. For a one-cell interrupt 13, index 0 returns 13.

2. `install_io_interrupt_handler` in `headers/os/drivers/KernelExport.h`:

```c
extern status_t install_io_interrupt_handler(int32 interrupt_number,
                interrupt_handler handler, void *data, uint32 flags);
extern status_t remove_io_interrupt_handler(int32 interrupt_number,
                interrupt_handler handler, void *data);
```

`interrupt_handler` is `int32 (*)(void *data)`. Return `B_UNHANDLED_INTERRUPT` (0), `B_HANDLED_INTERRUPT` (1), or `B_INVOKE_SCHEDULER` (2). The flags argument these drivers pass is 0. `B_NO_ENABLE_COUNTER` is the only defined flag and they do not use it.

Call site, `DwmacDevice::Init`:

```c
status = install_io_interrupt_handler(fConfig.irq, _InterruptHandler,
    this, 0);
```

`_InterruptHandler` is `static int32 _InterruptHandler(void* data)`. The destructor calls `remove_io_interrupt_handler(fConfig.irq, _InterruptHandler, this)` with the same three arguments. `DwMmcHost::Init` installs the same way (`DwMmc.cpp`). `StarFivePCIe.cpp` calls `install_io_interrupt_handler(fIrq, InterruptReceived, this, 0)` after `get_interrupt` in its FDT probe.

`arch_int_enable_io_interrupt` programs `gPlicRegs->priority[irq] = 1` and sets the enable bit for that source. The claim path passes that same source number to `io_interrupt_handler`. Interrupt 13 is installed as 13.

## What not to copy

- Do not look for `fdt_enable_clock`, `clock_manager`, or a reset bus manager. They are not in this tree.
- Do not parse `clock-names` or `reset-names` and expect a Haiku function to resolve them. `pwmdac` ignores both properties.
- Do not call anything named `JH7110_PD_VDEC`. That identifier is not declared here.
- Do not touch GPIO62. It is not part of the clock, reset, or mapping path. `cdns3_jh7110.cpp` `cdns3_power_up` calls `gpio.SetOutput(62, false)` only when `usb.lite` is set (USB0 switch). `dw_mmc/kernel_interface.cpp` can set `config.resetGpio = 62` for Orange Pi RV sdio0. The decoder has no GPIO.
