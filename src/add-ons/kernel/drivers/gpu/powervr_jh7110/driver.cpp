/*
 * Copyright 2026, The RenkuOS authors.
 * SPDX-License-Identifier: MIT
 *
 * Driver of the Imagination PowerVR BXE-4-32 GPU of the StarFive JH7110.
 * See headers/private/drivers/powervr_jh7110.h for the interface.
 *
 * The GPU and its firmware start with the first open and stop with the last
 * close. Each open file is a Client: a GPU address space (MMU context and
 * firmware memory context), the buffers it created, what it mapped and its
 * compute contexts. Jobs complete through the timeline UFO of their
 * context, which the firmware writes; the firmware interrupt wakes the
 * waiters.
 *
 * Beacon change (MIT, 2026): init_hardware() also refuses the JH7110S
 * (VisionFive 2 Lite), untested there; see THIRD_PARTY.md.
 *
 * Beacon change (MIT, 2026-12-06), API version 3: imports with
 * POWERVR_IMPORT_CLIENT_SYNC are left out of the sync around every job and
 * synced by the client (POWERVR_SYNC_MEMORY), so presented frames (8 MiB
 * each at 1080p) no longer cost a Flush64 walk per submit and wait; more
 * statistics. See docs/beacon/POWERVR.md "Presentation speed".
 *
 * Beacon change (MIT, 2026-12-08), K1 M7: also drives the SpacemiT K1's
 * BXE-2-32 (36.29.52.182) under the same device name, where the kernel has
 * the K1 helpers (PowerVRDeviceK1.cpp): the K1 device description, GPU
 * bus addresses for client pages (BusAddress()), uncached client buffers
 * through Svpbmt NC instead of the JH7110's uncached DDR alias, no
 * physical-map imports and no JH7110 thermal thread on the K1. Off switch
 * "k1_gpu false" in the driver settings. JH7110 behaviour is unchanged.
 */


#include <new>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <AutoDeleter.h>
#include <Drivers.h>
#include <KernelExport.h>
#include <kernel.h>
#include <lock.h>
#include <team.h>
#include <util/AutoLock.h>
#include <util/DoublyLinkedList.h>
#include <util/iovec_support.h>
#include <vm/vm.h>

#include <jh7110_thermal.h>
#include <powervr_jh7110.h>

#include "PowerVRDevice.h"
#include "pvr_render.h"


extern "C" {
#include <libfdt.h>
}


#define DEVICE_NAME			"gpu/powervr_jh7110"
#define MAX_JOBS_IN_FLIGHT	128
	// a compute job takes 184 bytes of the 32 KB client CCB; the CCB space
	// check of the submit catches the larger render and transfer commands
#define MAX_SUBMIT_JOBS		8
#define UNCACHED_DDR_ALIAS	0x400000000ULL
	// JH7110 TRM table 2-4: the DDR seen through the system port, past the
	// L2 cache (the display controller reads the frame buffer there)
#define MAX_STREAM_SIZE		4096
#define MAX_STATIC_STATE_SIZE	1024
#define RENDER_JOB_RING		256
#define CLEANUP_TIMEOUT		2000000


extern void* gFDT;

int32 api_version = B_CUR_DRIVER_API_VERSION;

static const char* sDeviceNames[] = { DEVICE_NAME, NULL };
static PowerVRDevice* sDevice;
static powervr_soc sSoc = POWERVR_SOC_JH7110;
static pvr_device_desc sDeviceDesc;
static uint32 sNextFreeListID;
static uint32 sNextJobID;
static uint32 sFreeListGrows;
static uint32 sFreeListReconstructions;
static uint64 sCacheSyncBytes;
static bigtime_t sCacheSyncTime;
static bigtime_t sWaitTime;
// Beacon: version 3 statistics
static uint32 sSubmits;
static uint32 sWaits;
static uint64 sClientSyncBytes;
static bigtime_t sClientSyncTime;


struct Buffer : DoublyLinkedListLinkImpl<Buffer> {
	int32			handle;
	area_id			kernelArea;
	area_id			userArea;
	team_id			team;
	size_t			size;
	uint8*			kernelAddress;
	physical_entry*	runs;
	uint32			runCount;
	uint32			mappingCount;
	uint32			flags;			// POWERVR_BUFFER_*
	int32			cpuAccessCount;	// with POWERVR_BUFFER_SYNC_WHEN_MAPPED
	bool			imported;		// kernelArea clones an area of the team
	bool			deviceMemory;	// imported physical map of the uncached
									// DDR alias (scan-out buffers): not
									// locked, never cache-synced
	bool			clientSync;		// Beacon: POWERVR_IMPORT_CLIENT_SYNC
};

struct Mapping : DoublyLinkedListLinkImpl<Mapping> {
	Buffer*			buffer;
	uint64			deviceAddress;
	uint64			offset;
	uint64			size;
	int32			pinCount;		// free lists in it: no unmapping
};

// a job of a render context: its queue and timeline value
struct RenderJob {
	uint32			sequence;
	pvr_gpu_context* queue;
	uint32			value;
};

struct Context : DoublyLinkedListLinkImpl<Context> {
	int32			handle;
	uint32			id;				// server_common_context_id
	uint32			type;			// POWERVR_CONTEXT_*
	pvr_gpu_context	gpu;			// compute and transfer
	pvr_render_context render;		// render: geometry and fragment queues
	uint32			lastSequence;
		// compute and transfer: also the last timeline value of the queue
	uint32			geometryValue;	// render: last timeline values
	uint32			fragmentValue;
	RenderJob		renderJobs[RENDER_JOB_RING];
		// render: the queue and value of the last jobs by sequence
	int32			waiters;		// POWERVR_WAIT without the device lock
	bool			released;		// the firmware let go of it
	// reported by the next POWERVR_WAIT
	uint32			resetFlags;
	uint32			resetReason;
	uint64			faultAddress;
};

struct FreeList : DoublyLinkedListLinkImpl<FreeList> {
	int32			handle;
	pvr_free_list	list;
	Mapping*		mapping;		// holds the page list
	uint64			pageListOffset;	// into the mapped buffer
	bool			released;
};

struct Dataset : DoublyLinkedListLinkImpl<Dataset> {
	int32			handle;
	pvr_hwrt_dataset set;
	bool			released;
};

typedef DoublyLinkedList<Buffer> BufferList;
typedef DoublyLinkedList<Mapping> MappingList;
typedef DoublyLinkedList<Context> ContextList;
typedef DoublyLinkedList<FreeList> FreeListList;
typedef DoublyLinkedList<Dataset> DatasetList;

struct Client : DoublyLinkedListLinkImpl<Client> {
	pvr_mmu_context*	mmu;
	pvr_fw_mem_context	memory;
	bool				memoryCreated;
	BufferList			buffers;
	MappingList			mappings;
	ContextList			contexts;
	FreeListList		freeLists;
	DatasetList			datasets;
	int32				nextHandle;
	uint32				jobsSubmitted;
	uint32				jobsCompleted;
};

typedef DoublyLinkedList<Client> ClientList;

static ClientList sClients;
static ClientList sParkedClients;
	// clients whose contexts the firmware did not release: everything they
	// own stays until the firmware is halted


//	#pragma mark - buffers and mappings


static Buffer*
find_buffer(Client* client, int32 handle)
{
	for (BufferList::Iterator iterator = client->buffers.GetIterator();
			Buffer* buffer = iterator.Next();) {
		if (buffer->handle == handle)
			return buffer;
	}
	return NULL;
}


static Context*
find_context(Client* client, int32 handle)
{
	for (ContextList::Iterator iterator = client->contexts.GetIterator();
			Context* context = iterator.Next();) {
		if (context->handle == handle)
			return context;
	}
	return NULL;
}


static void
sync_buffer(Buffer* buffer)
{
	for (uint32 i = 0; i < buffer->runCount; i++)
		sDevice->Sync(buffer->runs[i].address, buffer->runs[i].size);
}


/*!	Whether the CPU may have the buffer in its caches: the GPU reaches it
	and the client did not tell it keeps the CPU away.
*/
static inline bool
needs_sync(Buffer* buffer)
{
	return buffer->mappingCount > 0
		&& !buffer->clientSync
		&& (buffer->flags & POWERVR_BUFFER_UNCACHED) == 0
		&& ((buffer->flags & POWERVR_BUFFER_SYNC_WHEN_MAPPED) == 0
			|| buffer->cpuAccessCount > 0);
}


//!	Writes back (and invalidates) every buffer the CPU and GPU share now.
static void
sync_mapped_buffers(Client* client)
{
	bigtime_t start = system_time();
	for (BufferList::Iterator iterator = client->buffers.GetIterator();
			Buffer* buffer = iterator.Next();) {
		if (needs_sync(buffer)) {
			sync_buffer(buffer);
			sCacheSyncBytes += buffer->size;
		}
	}
	sCacheSyncTime += system_time() - start;
}


/*!	Writes back and invalidates the cache lines of [offset, offset + size)
	of the buffer.
*/
static void
sync_buffer_range(Buffer* buffer, uint64 offset, uint64 size)
{
	uint64 runStart = 0;
	for (uint32 i = 0; i < buffer->runCount && size > 0; i++) {
		uint64 runSize = buffer->runs[i].size;
		if (offset < runStart + runSize) {
			uint64 skip = offset - runStart;
			uint64 length = min_c(runSize - skip, size);
			sDevice->Sync(buffer->runs[i].address + skip, length);
			offset += length;
			size -= length;
		}
		runStart += runSize;
	}
}


/*!	Beacon: writes back and invalidates the cache lines of wired memory of
	the calling team, [address, address + size). Without the device lock:
	the pages stay wired (lock_memory()) while their lines are flushed, and
	the Flush64 register takes stores from any CPU.
*/
static status_t
sync_user_memory(const void* address, uint64 size)
{
	if (size == 0)
		return B_OK;
	addr_t start = ROUNDDOWN((addr_t)address, B_PAGE_SIZE);
	addr_t end = ROUNDUP((addr_t)address + size, B_PAGE_SIZE);
	if (size > 512 * 1024 * 1024 || end <= start
		|| !IS_USER_ADDRESS(start) || !IS_USER_ADDRESS(end - 1)) {
		return B_BAD_ADDRESS;
	}
	status_t status = lock_memory((void*)start, end - start, 0);
	if (status != B_OK)
		return status;

	bigtime_t begin = system_time();
	physical_entry runs[32];
	addr_t position = start;
	while (position < end && status == B_OK) {
		uint32 count = B_COUNT_OF(runs);
		status = get_memory_map_etc(B_CURRENT_TEAM, (void*)position,
			end - position, runs, &count);
		if (status == B_BUFFER_OVERFLOW)
			status = B_OK;
		if (status != B_OK || count == 0)
			break;
		for (uint32 i = 0; i < count; i++) {
			sDevice->Sync(runs[i].address, runs[i].size);
			position += runs[i].size;
		}
	}
	atomic_add64(&sClientSyncTime, system_time() - begin);
	atomic_add64((int64*)&sClientSyncBytes, end - start);

	unlock_memory((void*)start, end - start, 0);
	return status;
}


static status_t
create_buffer(Client* client, uint64 size, uint32 flags, Buffer** _buffer,
	void** _address)
{
	if (size == 0 || size > 512 * 1024 * 1024
		|| (flags & ~(POWERVR_BUFFER_SYNC_WHEN_MAPPED
			| POWERVR_BUFFER_UNCACHED)) != 0) {
		return B_BAD_VALUE;
	}
	size = ROUNDUP(size, B_PAGE_SIZE);

	Buffer* buffer = new(std::nothrow) Buffer;
	if (buffer == NULL)
		return B_NO_MEMORY;
	ObjectDeleter<Buffer> bufferDeleter(buffer);

	// Any pages: the GPU reaches 36 bit physical addresses through its MMU.
	// A physical address limit would make the VM look for one contiguous
	// run of pages, slow and bound to fail as memory fragments.
	void* address;
	buffer->kernelArea = create_area("powervr buffer", &address,
		B_ANY_KERNEL_ADDRESS, size, B_FULL_LOCK,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (buffer->kernelArea < 0)
		return buffer->kernelArea;

	uint32 maxRuns = size / B_PAGE_SIZE;
	buffer->runs = (physical_entry*)malloc(maxRuns * sizeof(physical_entry));
	uint32 runCount = maxRuns;
	status_t status = buffer->runs != NULL
		? get_memory_map_etc(B_CURRENT_TEAM, address, size, buffer->runs,
			&runCount)
		: B_NO_MEMORY;
	if (status != B_OK) {
		free(buffer->runs);
		delete_area(buffer->kernelArea);
		return status;
	}
	buffer->runCount = runCount;
	buffer->size = size;
	buffer->kernelAddress = (uint8*)address;
	buffer->flags = flags;
	buffer->cpuAccessCount = 0;
	buffer->mappingCount = 0;
	buffer->imported = false;
	buffer->deviceMemory = false;
	buffer->clientSync = false;

	// the VM cleared the pages through the cache: out of it, as a dirty line
	// evicted later would land on what the GPU wrote
	sync_buffer(buffer);

	buffer->team = team_get_current_team_id();
	if ((flags & POWERVR_BUFFER_UNCACHED) != 0
		&& sDevice->Soc() == POWERVR_SOC_K1) {
		// Beacon K1 M7: no uncached alias of the DDR; the same pages,
		// mapped Svpbmt NC (the cached lines went with sync_buffer() above).
		// Without PTE memory types the buffer stays cached and synced.
		generic_io_vec* vecs = (generic_io_vec*)malloc(
			runCount * sizeof(generic_io_vec));
		if (vecs == NULL) {
			free(buffer->runs);
			delete_area(buffer->kernelArea);
			return B_NO_MEMORY;
		}
		for (uint32 i = 0; i < runCount; i++) {
			vecs[i].base = buffer->runs[i].address;
			vecs[i].length = buffer->runs[i].size;
		}
		addr_t mappedSize = size;
		buffer->userArea = vm_map_physical_memory_vecs(buffer->team,
			"powervr buffer", _address, B_ANY_ADDRESS, &mappedSize,
			B_READ_AREA | B_WRITE_AREA | B_SHARED_AREA, vecs, runCount);
		free(vecs);
		if (buffer->userArea >= 0 && !PowerVRDevice::K1UncachedMapping(
				buffer->userArea, buffer->runs[0].address)) {
			// cached after all: the client's writes need the syncs
			buffer->flags &= ~(uint32)POWERVR_BUFFER_UNCACHED;
		}
	} else if ((flags & POWERVR_BUFFER_UNCACHED) != 0) {
		// the same pages through the uncached port
		generic_io_vec* vecs = (generic_io_vec*)malloc(
			runCount * sizeof(generic_io_vec));
		if (vecs == NULL) {
			free(buffer->runs);
			delete_area(buffer->kernelArea);
			return B_NO_MEMORY;
		}
		for (uint32 i = 0; i < runCount; i++) {
			vecs[i].base = buffer->runs[i].address + UNCACHED_DDR_ALIAS;
			vecs[i].length = buffer->runs[i].size;
		}
		addr_t mappedSize = size;
		// B_SHARED_AREA (Beacon, 2026-12-07): without it fork() makes the
		// mapping copy-on-write, so the parent's later writes land in
		// private RAM pages the GPU never sees, and those pages stay wired
		// until VMCache::Delete() panics at team exit. See FINDINGS.md.
		buffer->userArea = vm_map_physical_memory_vecs(buffer->team,
			"powervr buffer", _address, B_ANY_ADDRESS, &mappedSize,
			B_READ_AREA | B_WRITE_AREA | B_SHARED_AREA, vecs, runCount);
		free(vecs);
	} else {
		buffer->userArea = vm_clone_area(buffer->team, "powervr buffer",
			_address, B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA,
			REGION_NO_PRIVATE_MAP, buffer->kernelArea, true);
	}
	if (buffer->userArea < 0) {
		status = buffer->userArea;
		free(buffer->runs);
		delete_area(buffer->kernelArea);
		return status;
	}

	buffer->handle = ++client->nextHandle;
	client->buffers.Add(buffer);
	*_buffer = bufferDeleter.Detach();
	return B_OK;
}


/*!	Beacon: the imported part [start, start + size) of a physical map of
	the uncached DDR alias (kernelArea already set). Every run must lie in
	the alias of the DDR (0x4_4000_0000 .. 0x5_0000_0000, the JH7110's
	first 3 GiB of DDR); the GPU gets the DDR addresses. The memory is
	uncached, so it is never cache-synced, and it belongs to the driver that
	mapped it (dc8200_overlay keeps its pools for good), so it is not wired
	here.
*/
static status_t
import_device_area(Buffer* buffer, uint8* start, uint64 size)
{
	// Beacon K1 M7: only the JH7110's uncached DDR alias is known
	if (sDevice->Soc() != POWERVR_SOC_JH7110)
		return B_NOT_ALLOWED;
	uint32 maxRuns = size / B_PAGE_SIZE;
	buffer->runs = (physical_entry*)malloc(maxRuns * sizeof(physical_entry));
	if (buffer->runs == NULL)
		return B_NO_MEMORY;
	uint32 runCount = maxRuns;
	status_t status = get_memory_map_etc(B_CURRENT_TEAM, start, size,
		buffer->runs, &runCount);
	if (status == B_OK) {
		for (uint32 i = 0; i < runCount; i++) {
			phys_addr_t address = buffer->runs[i].address;
			phys_size_t length = buffer->runs[i].size;
			if (address < UNCACHED_DDR_ALIAS + 0x40000000ULL
				|| address + length > UNCACHED_DDR_ALIAS + 0x100000000ULL) {
				status = B_NOT_ALLOWED;
				break;
			}
			buffer->runs[i].address = address - UNCACHED_DDR_ALIAS;
		}
	}
	if (status != B_OK) {
		free(buffer->runs);
		buffer->runs = NULL;
		return status;
	}
	buffer->runCount = runCount;
	buffer->size = size;
	buffer->kernelAddress = start;
	buffer->userArea = -1;
	buffer->team = team_get_current_team_id();
	buffer->flags = POWERVR_BUFFER_UNCACHED;
	buffer->cpuAccessCount = 0;
	buffer->mappingCount = 0;
	buffer->imported = true;
	buffer->deviceMemory = true;
	buffer->clientSync = true;
	return B_OK;
}


/*!	A buffer of [offset, offset + size) of an area of the team: the pages
	of a clone of the area, wired, which the team can delete whenever it
	likes; its own mapping and the others' (the app_server's of a bitmap)
	stay.
*/
static status_t
import_area(Client* client, area_id area, uint64 offset, uint64 size,
	uint32 flags, Buffer** _buffer)
{
	if ((flags & ~(uint32)POWERVR_IMPORT_CLIENT_SYNC) != 0)
		return B_BAD_VALUE;

	area_info info;
	if (get_area_info(area, &info) != B_OK
		|| info.team != team_get_current_team_id()) {
		return B_BAD_VALUE;
	}
	// Pages that stay where they are and that the team may write itself:
	// the GPU writes them. Only B_FULL_LOCK areas qualify, as a clone of a
	// B_CONTIGUOUS one is not mapped in. A read-only area, such as the
	// commpage clone every team has, must not become writable through the
	// GPU.
	if (info.lock != B_FULL_LOCK || (info.protection & B_WRITE_AREA) == 0
		|| (info.protection & B_KERNEL_AREA) != 0) {
		return B_NOT_ALLOWED;
	}
	size = ROUNDUP(size, B_PAGE_SIZE);
	if (size == 0 || offset % B_PAGE_SIZE != 0 || offset > info.size
		|| size > info.size - offset) {
		return B_BAD_VALUE;
	}

	Buffer* buffer = new(std::nothrow) Buffer;
	if (buffer == NULL)
		return B_NO_MEMORY;
	ObjectDeleter<Buffer> bufferDeleter(buffer);

	void* address;
	buffer->kernelArea = clone_area("powervr imported buffer", &address,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, area);
	if (buffer->kernelArea < 0)
		return buffer->kernelArea;

	// The team may have resized the area since get_area_info(); the clone
	// now holds it. All its pages have to be there, as get_memory_map()
	// panics on a page that is not mapped.
	area_info cloneInfo;
	if (get_area_info(buffer->kernelArea, &cloneInfo) != B_OK
		|| cloneInfo.lock != B_FULL_LOCK || offset > cloneInfo.size
		|| size > cloneInfo.size - offset) {
		delete_area(buffer->kernelArea);
		return B_BAD_VALUE;
	}
	if (cloneInfo.ram_size == 0) {
		// Beacon (2026-12-07): a physical map (no pages of its own), such as
		// dc8200_overlay's scan-out buffers. Only the uncached DDR alias
		// qualifies: the GPU gets the DDR addresses behind it.
		status_t status = import_device_area(buffer,
			(uint8*)address + offset, size);
		if (status != B_OK) {
			delete_area(buffer->kernelArea);
			return status;
		}
		buffer->handle = ++client->nextHandle;
		client->buffers.Add(buffer);
		*_buffer = bufferDeleter.Detach();
		return B_OK;
	}
	if (cloneInfo.ram_size < cloneInfo.size) {
		delete_area(buffer->kernelArea);
		return B_BAD_VALUE;
	}

	uint8* start = (uint8*)address + offset;
	status_t status = lock_memory(start, size, 0);
	if (status != B_OK) {
		delete_area(buffer->kernelArea);
		return status;
	}

	uint32 maxRuns = size / B_PAGE_SIZE;
	buffer->runs = (physical_entry*)malloc(maxRuns * sizeof(physical_entry));
	uint32 runCount = maxRuns;
	status = buffer->runs != NULL
		? get_memory_map_etc(B_CURRENT_TEAM, start, size, buffer->runs,
			&runCount)
		: B_NO_MEMORY;
	if (status != B_OK) {
		free(buffer->runs);
		unlock_memory(start, size, 0);
		delete_area(buffer->kernelArea);
		return status;
	}
	buffer->runCount = runCount;
	buffer->size = size;
	buffer->kernelAddress = start;
	buffer->userArea = -1;
	buffer->team = team_get_current_team_id();
	buffer->flags = 0;
	buffer->cpuAccessCount = 0;
	buffer->mappingCount = 0;
	buffer->imported = true;
	buffer->deviceMemory = false;
	buffer->clientSync = (flags & POWERVR_IMPORT_CLIENT_SYNC) != 0;

	// what the team wrote, out of the cache
	sync_buffer(buffer);

	buffer->handle = ++client->nextHandle;
	client->buffers.Add(buffer);
	*_buffer = bufferDeleter.Detach();
	return B_OK;
}


static void
delete_buffer(Client* client, Buffer* buffer)
{
	client->buffers.Remove(buffer);
	if (buffer->imported) {
		if (!buffer->deviceMemory)
			unlock_memory(buffer->kernelAddress, buffer->size, 0);
		delete_area(buffer->kernelArea);
		free(buffer->runs);
		delete buffer;
		return;
	}
	vm_change_clones_to_null_areas(buffer->kernelArea);
	if (buffer->userArea >= 0)
		vm_delete_area(buffer->team, buffer->userArea, true);
	delete_area(buffer->kernelArea);
	free(buffer->runs);
	delete buffer;
}


//!	Maps [offset, offset + size) of the buffer, run by run.
static status_t
map_buffer(Client* client, Buffer* buffer, uint64 offset, uint64 size,
	uint64 deviceAddress, uint32 flags)
{
	uint64 runStart = 0;
	uint64 done = 0;
	status_t status = B_OK;
	for (uint32 i = 0; i < buffer->runCount && done < size; i++) {
		uint64 runSize = buffer->runs[i].size;
		uint64 runEnd = runStart + runSize;
		if (runEnd > offset + done) {
			uint64 skip = offset + done - runStart;
			uint64 length = min_c(runSize - skip, size - done);
			// Beacon K1 M7: the GPU's view of the page (identity on the
			// JH7110; RAM above 4 GiB shifted down 2 GiB on the K1)
			status = pvr_mmu_map(client->mmu, deviceAddress + done,
				sDevice->BusAddress(buffer->runs[i].address + skip), length,
				flags);
			if (status != B_OK)
				break;
			done += length;
		}
		runStart = runEnd;
	}
	if (status != B_OK && done > 0)
		pvr_mmu_unmap(client->mmu, deviceAddress, done);
	return status;
}


static void
remove_mapping(Client* client, Mapping* mapping)
{
	pvr_mmu_unmap(client->mmu, mapping->deviceAddress, mapping->size);
	mapping->buffer->mappingCount--;
	client->mappings.Remove(mapping);
	delete mapping;
}


static bool
overlaps_mapping(Client* client, uint64 deviceAddress, uint64 size)
{
	for (MappingList::Iterator iterator = client->mappings.GetIterator();
			Mapping* mapping = iterator.Next();) {
		if (deviceAddress < mapping->deviceAddress + mapping->size
			&& mapping->deviceAddress < deviceAddress + size) {
			return true;
		}
	}
	return false;
}


//	#pragma mark - contexts and jobs


static uint32
uapi_context_type(uint32 type)
{
	switch (type) {
		case POWERVR_CONTEXT_RENDER:
			return PVR_UAPI_CTX_TYPE_RENDER;
		case POWERVR_CONTEXT_TRANSFER:
			return PVR_UAPI_CTX_TYPE_TRANSFER_FRAG;
		default:
			return PVR_UAPI_CTX_TYPE_COMPUTE;
	}
}


static status_t
create_context(Client* client, const powervr_create_context& request,
	Context** _context)
{
	if (request.type < POWERVR_CONTEXT_COMPUTE
		|| request.type > POWERVR_CONTEXT_TRANSFER || request.priority > 2
		|| request.static_state_size > MAX_STATIC_STATE_SIZE
		|| (request.static_state_size > 0
			&& !IS_USER_ADDRESS(request.static_state))) {
		return B_BAD_VALUE;
	}

	// the static state is parsed from a kernel copy
	uint8 staticState[MAX_STATIC_STATE_SIZE] __attribute__((aligned(8)));
	if (request.static_state_size > 0 && user_memcpy(staticState,
			request.static_state, request.static_state_size) != B_OK) {
		return B_BAD_ADDRESS;
	}

	Context* context = new(std::nothrow) Context;
	if (context == NULL)
		return B_NO_MEMORY;
	memset(&context->gpu, 0, sizeof(context->gpu));
	memset(&context->render, 0, sizeof(context->render));
	context->type = request.type;
	context->id = sDevice->NextContextID();

	const pvr_ctx_env& env = sDevice->ContextEnvironment();
	status_t status;
	if (request.type == POWERVR_CONTEXT_COMPUTE
		&& request.static_state_size == 0) {
		// version 1: no context switch state
		pvr_ctx_params params;
		memset(&params, 0, sizeof(params));
		params.type = PVR_CTX_TYPE_COMPUTE;
		params.priority = request.priority;
		params.cccb_size_log2 = PVR_CTX_CCCB_SIZE_LOG2_LINUX;
		params.ctx_id = context->id;
		params.pid = team_get_current_team_id();
		status = pvr_gpu_context_create(env, &client->memory, params,
			&context->gpu);
	} else {
		pvr_context_create_args args;
		memset(&args, 0, sizeof(args));
		args.type = uapi_context_type(request.type);
		args.priority = request.priority;
		args.ctx_id = context->id;
		args.pid = team_get_current_team_id();
		args.cccb_size_log2 = PVR_CTX_CCCB_SIZE_LOG2_LINUX;
		args.static_state = request.static_state_size > 0
			? staticState : NULL;
		args.static_state_len = request.static_state_size;
		args.callstack_addr = request.callstack_address;
		if (request.type == POWERVR_CONTEXT_RENDER) {
			status = pvr_render_context_create_uapi(env, sDeviceDesc,
				&client->memory, args, &context->render);
		} else {
			status = pvr_gpu_context_create_uapi(env, sDeviceDesc,
				&client->memory, args, &context->gpu);
		}
	}
	if (status == B_OK) {
		// new pages in the MIPS page table: flush the firmware's MMU caches
		status = pvr_mmu_flush_exec(env, sDevice->Firmware(), client->mmu,
			PVR_MMU_SYNC_LEVEL_2_FLAGS);
		if (status != B_OK) {
			// the firmware never got to use it
			if (request.type == POWERVR_CONTEXT_RENDER)
				pvr_render_context_destroy(env, &context->render);
			else
				pvr_gpu_context_destroy(env, &context->gpu);
		}
	}
	if (status != B_OK) {
		delete context;
		return status;
	}

	context->handle = ++client->nextHandle;
	context->lastSequence = 0;
	context->geometryValue = 0;
	context->fragmentValue = 0;
	memset(context->renderJobs, 0, sizeof(context->renderJobs));
	context->waiters = 0;
	context->released = false;
	context->resetFlags = 0;
	context->resetReason = 0;
	context->faultAddress = 0;
	client->contexts.Add(context);
	*_context = context;
	return B_OK;
}


/*!	Asks the firmware to release the context, then frees it. If the
	firmware keeps it, nothing is freed and false is returned: its client
	has to stay until the firmware is halted.
*/
static bool
release_context(Client* client, Context* context)
{
	const pvr_ctx_env& env = sDevice->ContextEnvironment();
	const bool render = context->type == POWERVR_CONTEXT_RENDER;
	if (!context->released && sDevice->IsRunning()) {
		// a job may wait for a free list grow: serve the firmware's
		// requests between the attempts
		status_t status = B_ERROR;
		for (int attempt = 0; attempt < 4 && status != B_OK; attempt++) {
			if (attempt > 0)
				sDevice->ProcessFirmwareEvents();
			status = render
				? pvr_render_context_cleanup(env, sDevice->Firmware(),
					&context->render, CLEANUP_TIMEOUT / 4)
				: pvr_gpu_context_cleanup(env, sDevice->Firmware(),
					&context->gpu, CLEANUP_TIMEOUT / 4);
		}
		if (status != B_OK) {
			POWERVR_TRACE("context %" B_PRIu32 " not released by the "
				"firmware: %s\n", context->id, strerror(status));
			return false;
		}
	}
	context->released = true;
	if (render)
		pvr_render_context_destroy(env, &context->render);
	else
		pvr_gpu_context_destroy(env, &context->gpu);
	client->contexts.Remove(context);
	delete context;
	return true;
}


//!	The last timeline value the firmware wrote for a queue.
static uint32
queue_value(pvr_gpu_context* queue)
{
	sDevice->Sync(queue->objs[PVR_CTX_OBJ_UFO].phys, sizeof(uint32));
	return *queue->ufo;
}


//!	Compute and transfer contexts: sequences are the queue's values.
static uint32
completed_sequence(Context* context)
{
	return queue_value(&context->gpu);
}


static inline bool
sequence_reached(uint32 completed, uint32 sequence)
{
	return (int32)(completed - sequence) >= 0;
}


static status_t
submit_compute(Client* client, Context* context,
	const powervr_submit_compute& request, uint32* _sequence)
{
	if ((request.flags & ~(POWERVR_SUBMIT_PREVENT_ALL_OVERLAP
			| POWERVR_SUBMIT_SINGLE_CORE)) != 0) {
		return B_BAD_VALUE;
	}
	if (sDevice->IsLost())
		return B_DEV_NOT_READY;
	if (context->lastSequence - completed_sequence(context)
			>= MAX_JOBS_IN_FLIGHT) {
		return B_WOULD_BLOCK;
	}

	const pvr_ctx_env& env = sDevice->ContextEnvironment();
	sSubmits++;
	sync_mapped_buffers(client);
	status_t status = pvr_mmu_flush_exec(env, sDevice->Firmware(),
		client->mmu, 0);
	if (status != B_OK)
		return status;

	rogue_fwif_cmd_compute command;
	memset(&command, 0, sizeof(command));
	const powervr_compute_registers& registers = request.registers;
	command.regs.tpu_border_colour_table = registers.tpu_border_colour_table;
	command.regs.cdm_ctrl_stream_base = registers.cdm_ctrl_stream_base;
	command.regs.cdm_context_state_base_addr
		= registers.cdm_context_state_base;
	command.regs.cdm_resume_pds1 = registers.cdm_resume_pds1;
	command.regs.cdm_item = registers.cdm_item;
	command.regs.compute_cluster = registers.compute_cluster;
	command.regs.tpu_tag_cdm_ctrl = registers.tpu_tag_cdm_ctrl;
	command.flags = request.flags;
	command.execute_count = 0;

	uint32 sequence = context->lastSequence + 1;
	if (sequence == 0)
		sequence = 1;
	uint32 slot;
	status = pvr_gpu_context_submit_compute(env, sDevice->Firmware(),
		&context->gpu, &command, sequence, &slot);
	// B_BUSY: the job is in the client CCB, but the kernel CCB was full for
	// its KICK. The firmware drains the kernel CCB on its own in
	// microseconds; kick again (with the current CCB write offset).
	bigtime_t start = system_time();
	while (status == B_BUSY && system_time() - start < 1000000) {
		snooze(50);
		status = pvr_gpu_context_kick(env, sDevice->Firmware(),
			&context->gpu, &slot);
	}
	if (status != B_OK) {
		POWERVR_TRACE("context %" B_PRIu32 ": kick failed: %s\n",
			context->id, strerror(status));
		// the job is queued but never kicked: account for it, or the
		// sequence numbers of the context go out of step
		context->lastSequence = sequence;
		return status;
	}

	context->lastSequence = sequence;
	client->jobsSubmitted++;
	*_sequence = sequence;
	return B_OK;
}


/*!	Which timeline value of which queue a sequence of the context stands
	for, with the device lock held. A render job too old to be in the ring
	is done: the ring holds more jobs than can be in flight.
*/
static void
wait_target(Context* context, uint32 sequence, pvr_gpu_context** _queue,
	uint32* _value)
{
	if (context->type != POWERVR_CONTEXT_RENDER) {
		*_queue = &context->gpu;
		*_value = sequence;
		return;
	}
	const RenderJob& job = context->renderJobs[sequence % RENDER_JOB_RING];
	if (job.queue != NULL && job.sequence == sequence) {
		*_queue = job.queue;
		*_value = job.value;
	} else
		*_queue = NULL;
}


/*!	Waits without the device lock: only the UFO of a queue of the context
	is read, which the firmware writes and nothing frees while the context
	is waited for (DELETE_CONTEXT refuses it).
*/
static status_t
wait_for(pvr_gpu_context* queue, uint32 value, uint32 sequence,
	bigtime_t timeout, uint32* _completed)
{
	bigtime_t end = timeout == B_INFINITE_TIMEOUT
		? B_INFINITE_TIMEOUT : system_time() + timeout;
	while (true) {
		// waiting first, then looking: an interrupt in between still
		// wakes us (it used to cost the 10 ms safety timeout)
		ConditionVariableEntry entry;
		sDevice->AddEventWaiter(&entry);
		if (queue == NULL || sequence_reached(queue_value(queue), value)) {
			*_completed = sequence;
			return B_OK;
		}
		*_completed = sequence - 1;
		if (sDevice->IsLost())
			return B_DEV_NOT_READY;
		bigtime_t now = system_time();
		if (end != B_INFINITE_TIMEOUT && now >= end)
			return B_TIMED_OUT;
		// the timeout only covers a lost interrupt
		status_t status = entry.Wait(B_RELATIVE_TIMEOUT | B_KILL_CAN_INTERRUPT,
			end == B_INFINITE_TIMEOUT ? 10000 : min_c(end - now, 10000));
		if (status == B_INTERRUPTED)
			return status;
	}
}


//	#pragma mark - free lists


// PM pages of one grow: the parameter manager only sees them by address
struct PMBlock {
	area_id			area;
	uint32			runCount;
	physical_entry	runs[];
};


static status_t
pm_pages_alloc(void* cookie, uint32 count, void** _block)
{
	size_t size = (size_t)count * B_PAGE_SIZE;
	PMBlock* block = (PMBlock*)malloc(sizeof(PMBlock)
		+ count * sizeof(physical_entry));
	if (block == NULL)
		return B_NO_MEMORY;

	void* address;
	block->area = create_area("powervr parameter buffer", &address,
		B_ANY_KERNEL_ADDRESS, size, B_32_BIT_FULL_LOCK,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (block->area < 0) {
		free(block);
		return B_NO_MEMORY;
	}
	block->runCount = count;
	if (get_memory_map_etc(B_CURRENT_TEAM, address, size, block->runs,
			&block->runCount) != B_OK) {
		delete_area(block->area);
		free(block);
		return B_NO_MEMORY;
	}

	// zeroed, and out of the cache before the GPU writes there
	memset(address, 0, size);
	for (uint32 i = 0; i < block->runCount; i++)
		sDevice->Sync(block->runs[i].address, block->runs[i].size);
	*_block = block;
	return B_OK;
}


static uint64
pm_page_phys(void* cookie, void* _block, uint32 index)
{
	PMBlock* block = (PMBlock*)_block;
	uint64 offset = (uint64)index * B_PAGE_SIZE;
	for (uint32 i = 0; i < block->runCount; i++) {
		if (offset < block->runs[i].size)
			return block->runs[i].address + offset;
		offset -= block->runs[i].size;
	}
	return 0;
}


static void
pm_pages_free(void* cookie, void* _block)
{
	PMBlock* block = (PMBlock*)_block;
	delete_area(block->area);
	free(block);
}


/*!	Writes page list entries into the client buffer behind the free list.
	There is no uncached mapping on the JH7110: the lines are written back
	and invalidated first, so the CPU writes into fresh copies of what the
	parameter manager wrote, and written back at once. The firmware waits
	for the grow reply meanwhile and the new entries are beyond the ones in
	use.
*/
static status_t
page_list_write(void* cookie, void* pageList, uint32 byteOffset,
	const uint32* entries, uint32 count)
{
	FreeList* freeList = (FreeList*)pageList;
	Buffer* buffer = freeList->mapping->buffer;
	uint64 offset = freeList->pageListOffset + byteOffset;
	size_t size = count * sizeof(uint32);
	if (offset + size > freeList->mapping->offset + freeList->mapping->size)
		return B_BAD_VALUE;

	sync_buffer_range(buffer, offset, size);
	memcpy(buffer->kernelAddress + offset, entries, size);
	sync_buffer_range(buffer, offset, size);
	return B_OK;
}


static const pvr_free_list_hooks kFreeListHooks = {
	NULL,
	pm_pages_alloc,
	pm_page_phys,
	pm_pages_free,
	page_list_write,
};


static FreeList*
find_free_list(Client* client, int32 handle)
{
	for (FreeListList::Iterator iterator = client->freeLists.GetIterator();
			FreeList* freeList = iterator.Next();) {
		if (freeList->handle == handle)
			return freeList;
	}
	return NULL;
}


//!	By the ID the firmware knows it by, among all clients.
static pvr_free_list*
lookup_free_list(void* cookie, uint32 fwID)
{
	ClientList* lists[] = { &sClients, &sParkedClients };
	for (int i = 0; i < 2; i++) {
		for (ClientList::Iterator clients = lists[i]->GetIterator();
				Client* client = clients.Next();) {
			for (FreeListList::Iterator iterator
					= client->freeLists.GetIterator();
					FreeList* freeList = iterator.Next();) {
				if (freeList->list.fw_id == fwID)
					return &freeList->list;
			}
		}
	}
	return NULL;
}


static Mapping*
find_mapping_containing(Client* client, uint64 address, uint64 size)
{
	for (MappingList::Iterator iterator = client->mappings.GetIterator();
			Mapping* mapping = iterator.Next();) {
		if (address >= mapping->deviceAddress
			&& address - mapping->deviceAddress <= mapping->size
			&& size <= mapping->size - (address - mapping->deviceAddress)) {
			return mapping;
		}
	}
	return NULL;
}


static status_t
create_free_list(Client* client, const powervr_create_free_list& request,
	FreeList** _freeList)
{
	uint64 listSize = (uint64)request.max_pages * PVR_FREE_LIST_ENTRY_SIZE;
	Mapping* mapping = find_mapping_containing(client,
		request.free_list_address, listSize);
	if (mapping == NULL || listSize == 0)
		return B_BAD_VALUE;

	FreeList* freeList = new(std::nothrow) FreeList;
	if (freeList == NULL)
		return B_NO_MEMORY;
	memset(&freeList->list, 0, sizeof(freeList->list));

	// the page list starts inside the mapping: offset the cookie's view
	uint64 skip = request.free_list_address - mapping->deviceAddress;
	freeList->mapping = mapping;
	freeList->pageListOffset = mapping->offset + skip;

	pvr_free_list_create_args args;
	memset(&args, 0, sizeof(args));
	args.free_list_gpu_addr = request.free_list_address;
	args.initial_num_pages = request.initial_pages;
	args.max_num_pages = request.max_pages;
	args.grow_num_pages = request.grow_pages;
	args.grow_threshold = request.grow_threshold;
	args.fw_id = ++sNextFreeListID;
	if (args.fw_id == 0)
		args.fw_id = ++sNextFreeListID;
	args.page_list = freeList;
	args.page_list_size = mapping->size - skip;

	const pvr_ctx_env& env = sDevice->ContextEnvironment();
	status_t status = pvr_free_list_create(env, kFreeListHooks, args,
		&freeList->list);
	if (status == B_OK) {
		status = pvr_mmu_flush_exec(env, sDevice->Firmware(), client->mmu,
			PVR_MMU_SYNC_LEVEL_2_FLAGS);
		if (status != B_OK)
			pvr_free_list_destroy(env, &freeList->list);
	}
	if (status != B_OK) {
		delete freeList;
		return status;
	}

	mapping->pinCount++;
	freeList->handle = ++client->nextHandle;
	freeList->released = false;
	client->freeLists.Add(freeList);
	*_freeList = freeList;
	return B_OK;
}


/*!	B_BUSY while a data set uses the free list; false (and nothing freed)
	if the firmware does not let go of it.
*/
static status_t
release_free_list(Client* client, FreeList* freeList)
{
	if (freeList->list.hwrt_count > 0)
		return B_BUSY;

	const pvr_ctx_env& env = sDevice->ContextEnvironment();
	if (!freeList->released && sDevice->IsRunning()) {
		status_t status = pvr_free_list_cleanup(env, sDevice->Firmware(),
			&freeList->list, CLEANUP_TIMEOUT / 2);
		if (status != B_OK) {
			// pending requests may hold it: serve them, then try again
			sDevice->ProcessFirmwareEvents();
			status = pvr_free_list_cleanup(env, sDevice->Firmware(),
				&freeList->list, CLEANUP_TIMEOUT / 2);
		}
		if (status != B_OK) {
			POWERVR_TRACE("free list %" B_PRIu32 " not released by the "
				"firmware: %s\n", freeList->list.fw_id, strerror(status));
			return B_ERROR;
		}
	}
	freeList->released = true;
	status_t status = pvr_free_list_destroy(env, &freeList->list);
	if (status != B_OK)
		return status;
	freeList->mapping->pinCount--;
	client->freeLists.Remove(freeList);
	delete freeList;
	return B_OK;
}


/*!	The firmware CCB commands the device leaves to the driver: requests to
	grow a free list and to rebuild free lists after a hardware recovery.
	Called with the device lock held; the firmware waits for the answers.
*/
static void
firmware_event(void* cookie, uint32 type, const uint32* words)
{
	const pvr_ctx_env& env = sDevice->ContextEnvironment();
	pvr_fwif_state* firmware = sDevice->Firmware();
	switch (type) {
		case ROGUE_FWIF_FWCCB_CMD_FREELIST_GROW & 0xffff:
		{
			const rogue_fwif_fwccb_cmd_freelist_gs_data* request
				= (const rogue_fwif_fwccb_cmd_freelist_gs_data*)words;
			pvr_free_list* freeList = lookup_free_list(NULL,
				request->freelist_id);
			if (freeList == NULL) {
				POWERVR_TRACE("grow request for unknown free list %"
					B_PRIu32 "\n", request->freelist_id);
				return;
			}
			sFreeListGrows++;
			status_t status = pvr_free_list_process_grow_req(env, firmware,
				freeList);
			// the kernel CCB was full: the firmware drains it on its own
			bigtime_t start = system_time();
			while (status == B_BUSY && system_time() - start < 100000) {
				snooze(20);
				status = pvr_free_list_send_pending_reply(env, firmware,
					freeList);
			}
			if (status != B_OK) {
				POWERVR_TRACE("free list %" B_PRIu32 " grow: %s\n",
					request->freelist_id, strerror(status));
			}
			break;
		}

		case ROGUE_FWIF_FWCCB_CMD_FREELISTS_RECONSTRUCTION & 0xffff:
		{
			sFreeListReconstructions++;
			rogue_fwif_kccb_cmd reply;
			status_t status = pvr_free_list_process_reconstruct_req(env,
				firmware,
				(const rogue_fwif_fwccb_cmd_freelists_reconstruction_data*)
					words, lookup_free_list, NULL, &reply);
			bigtime_t start = system_time();
			while (status == B_BUSY && system_time() - start < 100000) {
				snooze(20);
				status = pvr_kccb_send_cmd(env, firmware, &reply, NULL);
			}
			if (status != B_OK) {
				POWERVR_TRACE("free list reconstruction: %s\n",
					strerror(status));
			}
			break;
		}

		case 107:
			// ROGUE_FWIF_FWCCB_CMD_UPDATE_STATS: Linux ignores it too
			break;

		default:
			POWERVR_TRACE("firmware event %" B_PRIu32 "\n", type);
			break;
	}
}


//	#pragma mark - HWRT data sets


static Dataset*
find_dataset(Client* client, int32 handle)
{
	for (DatasetList::Iterator iterator = client->datasets.GetIterator();
			Dataset* dataset = iterator.Next();) {
		if (dataset->handle == handle)
			return dataset;
	}
	return NULL;
}


static status_t
create_dataset(Client* client, const powervr_create_hwrt_dataset& request,
	Dataset** _dataset)
{
	FreeList* local = find_free_list(client,
		request.free_lists[POWERVR_HWRT_FREE_LIST_LOCAL]);
	FreeList* global = NULL;
	if (request.free_lists[POWERVR_HWRT_FREE_LIST_GLOBAL] >= 0) {
		global = find_free_list(client,
			request.free_lists[POWERVR_HWRT_FREE_LIST_GLOBAL]);
		if (global == NULL)
			return B_BAD_VALUE;
	}
	if (local == NULL)
		return B_BAD_VALUE;

	pvr_hwrt_create_args args;
	memset(&args, 0, sizeof(args));
	args.tpc_dev_addr = request.tpc_address;
	args.tpc_size = request.tpc_size;
	args.tpc_stride = request.tpc_stride;
	args.vheap_table_dev_addr = request.vheap_table_address;
	args.rtc_dev_addr = request.rtc_address;
	for (int i = 0; i < 2; i++) {
		args.rt_data[i].pm_mlist_dev_addr
			= request.rt_data[i].pm_mlist_address;
		args.rt_data[i].macrotile_array_dev_addr
			= request.rt_data[i].macrotile_array_address;
		args.rt_data[i].region_header_dev_addr
			= request.rt_data[i].region_header_address;
	}
	args.free_lists[ROGUE_FW_LOCAL_FREELIST] = &local->list;
	args.free_lists[ROGUE_FW_GLOBAL_FREELIST]
		= global != NULL ? &global->list : NULL;
	args.width = request.width;
	args.height = request.height;
	args.samples = request.samples;
	args.layers = request.layers;
	args.isp_merge_lower_x = request.isp_merge_lower_x;
	args.isp_merge_lower_y = request.isp_merge_lower_y;
	args.isp_merge_scale_x = request.isp_merge_scale_x;
	args.isp_merge_scale_y = request.isp_merge_scale_y;
	args.isp_merge_upper_x = request.isp_merge_upper_x;
	args.isp_merge_upper_y = request.isp_merge_upper_y;
	args.region_header_size = request.region_header_size;

	Dataset* dataset = new(std::nothrow) Dataset;
	if (dataset == NULL)
		return B_NO_MEMORY;
	memset(&dataset->set, 0, sizeof(dataset->set));

	const pvr_ctx_env& env = sDevice->ContextEnvironment();
	status_t status = pvr_hwrt_dataset_create(env, sDeviceDesc, args,
		&dataset->set);
	if (status == B_OK) {
		status = pvr_mmu_flush_exec(env, sDevice->Firmware(), client->mmu,
			PVR_MMU_SYNC_LEVEL_2_FLAGS);
		if (status != B_OK)
			pvr_hwrt_dataset_destroy(env, &dataset->set);
	}
	if (status != B_OK) {
		delete dataset;
		return status;
	}

	dataset->handle = ++client->nextHandle;
	dataset->released = false;
	client->datasets.Add(dataset);
	*_dataset = dataset;
	return B_OK;
}


static bool
release_dataset(Client* client, Dataset* dataset)
{
	const pvr_ctx_env& env = sDevice->ContextEnvironment();
	if (!dataset->released && sDevice->IsRunning()) {
		status_t status = B_ERROR;
		for (int attempt = 0; attempt < 4 && status != B_OK; attempt++) {
			if (attempt > 0)
				sDevice->ProcessFirmwareEvents();
			status = pvr_hwrt_dataset_cleanup(env, sDevice->Firmware(),
				&dataset->set, CLEANUP_TIMEOUT / 4);
		}
		if (status != B_OK) {
			POWERVR_TRACE("HWRT data set not released by the firmware: "
				"%s\n", strerror(status));
			return false;
		}
	}
	dataset->released = true;
	pvr_hwrt_dataset_destroy(env, &dataset->set);
	client->datasets.Remove(dataset);
	delete dataset;
	return true;
}


//	#pragma mark - job submission


static uint32
job_type(uint32 type)
{
	switch (type) {
		case POWERVR_JOB_GEOMETRY:
			return PVR_JOB_TYPE_GEOMETRY;
		case POWERVR_JOB_FRAGMENT:
			return PVR_JOB_TYPE_FRAGMENT;
		case POWERVR_JOB_COMPUTE:
			return PVR_JOB_TYPE_COMPUTE;
		default:
			return PVR_JOB_TYPE_TRANSFER_FRAG;
	}
}


//!	The counter of the last timeline value of a queue of the context.
static uint32*
queue_counter(Context* context, pvr_gpu_context* queue)
{
	if (context->type != POWERVR_CONTEXT_RENDER)
		return &context->lastSequence;
	return queue == &context->render.geom
		? &context->geometryValue : &context->fragmentValue;
}


/*!	POWERVR_SUBMIT_JOBS: the jobs are checked, parsed and given their
	timeline values, then queued all at once, as pvr_submit_jobs() does.
	A geometry job followed by a fragment job of the same context and data
	set (Mesa's partial render job) goes as one combined kick. Jobs are not
	made to wait for anything: the client orders them by waiting itself.
*/
static status_t
submit_jobs(Client* client, powervr_job* requests, uint32 count)
{
	if (count == 0 || count > MAX_SUBMIT_JOBS)
		return B_BAD_VALUE;
	if (sDevice->IsLost())
		return B_DEV_NOT_READY;

	pvr_job* jobs = (pvr_job*)calloc(count, sizeof(pvr_job));
	uint8* streams = (uint8*)malloc(count * MAX_STREAM_SIZE);
	MemoryDeleter jobsDeleter(jobs);
	MemoryDeleter streamsDeleter(streams);
	if (jobs == NULL || streams == NULL)
		return B_NO_MEMORY;

	Context* contexts[MAX_SUBMIT_JOBS];
	uint32 nextValue[MAX_SUBMIT_JOBS];
	for (uint32 i = 0; i < count; i++) {
		const powervr_job& request = requests[i];
		if (request.stream_size == 0 || request.stream_size > MAX_STREAM_SIZE
			|| !IS_USER_ADDRESS(request.stream)
			|| request.type > POWERVR_JOB_TRANSFER) {
			return B_BAD_VALUE;
		}
		uint8* stream = streams + i * MAX_STREAM_SIZE;
		if (user_memcpy(stream, request.stream, request.stream_size) != B_OK)
			return B_BAD_ADDRESS;

		Context* context = find_context(client, request.context);
		if (context == NULL)
			return B_BAD_VALUE;
		const bool renderJob = request.type == POWERVR_JOB_GEOMETRY
			|| request.type == POWERVR_JOB_FRAGMENT;
		if (renderJob != (context->type == POWERVR_CONTEXT_RENDER))
			return B_BAD_VALUE;
		contexts[i] = context;

		pvr_job_args args;
		memset(&args, 0, sizeof(args));
		args.type = job_type(request.type);
		args.flags = request.flags;
		args.stream = stream;
		args.stream_size = request.stream_size;
		args.id = ++sNextJobID;
		if (renderJob) {
			Dataset* dataset = find_dataset(client, request.hwrt_dataset);
			if (dataset == NULL || request.hwrt_index >= ROGUE_FWIF_NUM_RTDATAS)
				return B_BAD_VALUE;
			args.render = &context->render;
			args.hwrt = &dataset->set.data[request.hwrt_index];
		} else {
			if (request.hwrt_dataset != -1)
				return B_BAD_VALUE;
			args.context = &context->gpu;
		}
		status_t status = pvr_job_init(sDeviceDesc, args, &jobs[i]);
		if (status != B_OK)
			return status;

		// timeline values: one more per job on each queue
		uint32 value = *queue_counter(context, jobs[i].queue) + 1;
		for (uint32 j = 0; j < i; j++) {
			if (jobs[j].queue == jobs[i].queue)
				value = nextValue[j] + 1;
		}
		if (context->type != POWERVR_CONTEXT_RENDER && value == 0)
			value = 1;
		if (value - queue_value(jobs[i].queue) > MAX_JOBS_IN_FLIGHT)
			return B_WOULD_BLOCK;
		nextValue[i] = value;
		jobs[i].value = value;

		// Mesa's partial render job depends on the geometry job before it
		jobs[i].depends_on_previous = i > 0
			&& request.type == POWERVR_JOB_FRAGMENT
			&& (request.flags & POWERVR_FRAGMENT_PARTIAL_RENDER) != 0
			&& requests[i - 1].type == POWERVR_JOB_GEOMETRY;
	}

	const pvr_ctx_env& env = sDevice->ContextEnvironment();
	sSubmits++;
	sync_mapped_buffers(client);
	status_t status = pvr_mmu_flush_exec(env, sDevice->Firmware(),
		client->mmu, 0);
	if (status != B_OK)
		return status;

	// a full CCB drains as the firmware runs, which may need a free list
	// grow answered first
	uint32 submitted = 0;
	bigtime_t start = system_time();
	while (true) {
		status = pvr_jobs_submit(env, sDevice->Firmware(), jobs, count,
			&submitted);
		if (status != B_WOULD_BLOCK || system_time() - start > 1000000)
			break;
		sDevice->ProcessFirmwareEvents();
		snooze(50);
	}
	if (status != B_OK && submitted == 0)
		return status;

	// the values of the submitted jobs are used, the others not
	for (uint32 i = 0; i < submitted; i++) {
		Context* context = contexts[i];
		*queue_counter(context, jobs[i].queue) = jobs[i].value;
		if (context->type == POWERVR_CONTEXT_RENDER) {
			uint32 sequence = ++context->lastSequence;
			RenderJob& entry
				= context->renderJobs[sequence % RENDER_JOB_RING];
			entry.sequence = sequence;
			entry.queue = jobs[i].queue;
			entry.value = jobs[i].value;
		}
		requests[i].sequence = context->lastSequence;
		client->jobsSubmitted++;
	}
	return status;
}


//	#pragma mark - clients


//!	Called with the device lock held, from ProcessFirmwareEvents().
static void
context_reset(void* cookie, uint32 contextID, uint32 reason, uint32 flags,
	uint64 faultAddress)
{
	for (ClientList::Iterator clients = sClients.GetIterator();
			Client* client = clients.Next();) {
		for (ContextList::Iterator contexts = client->contexts.GetIterator();
				Context* context = contexts.Next();) {
			if (context->id != contextID)
				continue;
			context->resetFlags |= POWERVR_WAIT_CONTEXT_RESET;
			if ((flags & 1) != 0) {		// CONTEXT_RESET_FLAG_PF
				context->resetFlags |= POWERVR_WAIT_PAGE_FAULT;
				context->faultAddress = faultAddress;
			}
			context->resetReason = reason;
			return;
		}
	}
}


static status_t
create_client(Client** _client)
{
	Client* client = new(std::nothrow) Client;
	if (client == NULL)
		return B_NO_MEMORY;
	client->mmu = NULL;
	client->memoryCreated = false;
	new(&client->freeLists) FreeListList;
	new(&client->datasets) DatasetList;
	client->nextHandle = 0;
	client->jobsSubmitted = 0;
	client->jobsCompleted = 0;

	status_t status = pvr_mmu_context_create(sDevice->MMUEnvironment(),
		&client->mmu);
	if (status == B_OK) {
		memset(&client->memory, 0, sizeof(client->memory));
		status = pvr_fw_mem_context_create(sDevice->ContextEnvironment(),
			client->mmu, &client->memory);
		client->memoryCreated = status == B_OK;
	}
	if (status != B_OK) {
		if (client->mmu != NULL)
			pvr_mmu_context_destroy(client->mmu);
		delete client;
		return status;
	}
	*_client = client;
	return B_OK;
}


/*!	Frees a client, unless the firmware keeps one of its contexts: then
	returns false and leaves everything (page tables, memory context,
	buffers) to free_parked_clients().
*/
static bool
release_client(Client* client)
{
	const pvr_ctx_env& env = sDevice->ContextEnvironment();
	// jobs reference their contexts and data sets, data sets their free
	// lists, free lists their page list mapping
	while (Context* context = client->contexts.Head()) {
		if (!release_context(client, context))
			return false;
	}
	while (Dataset* dataset = client->datasets.Head()) {
		if (!release_dataset(client, dataset))
			return false;
	}
	while (FreeList* freeList = client->freeLists.Head()) {
		if (release_free_list(client, freeList) != B_OK)
			return false;
	}
	while (Mapping* mapping = client->mappings.Head())
		remove_mapping(client, mapping);
	if (client->mmu != NULL && sDevice->IsRunning()) {
		pvr_mmu_flush_exec(env, sDevice->Firmware(), client->mmu,
			PVR_MMU_SYNC_LEVEL_2_FLAGS);
	}
	if (client->memoryCreated)
		pvr_fw_mem_context_destroy(env, &client->memory);
	if (client->mmu != NULL)
		pvr_mmu_context_destroy(client->mmu);
	while (Buffer* buffer = client->buffers.Head())
		delete_buffer(client, buffer);
	delete client;
	return true;
}


//!	With the firmware halted: nothing can use their memory any more.
static void
free_parked_clients()
{
	while (Client* client = sParkedClients.RemoveHead()) {
		for (ContextList::Iterator iterator = client->contexts.GetIterator();
				Context* context = iterator.Next();) {
			context->released = true;
		}
		for (DatasetList::Iterator iterator = client->datasets.GetIterator();
				Dataset* dataset = iterator.Next();) {
			dataset->released = true;
		}
		for (FreeListList::Iterator iterator
				= client->freeLists.GetIterator();
				FreeList* freeList = iterator.Next();) {
			freeList->released = true;
		}
		release_client(client);
	}
}


//	#pragma mark - device hooks


static void
stop_device()
{
	sDevice->Stop();
	free_parked_clients();
	sDevice->ReleaseMemory();
}


static status_t
powervr_open(const char* name, uint32 flags, void** _cookie)
{
	MutexLocker locker(sDevice->LockObject());

	if (sDevice->IsLost())
		return B_DEV_NOT_READY;
	status_t status = sDevice->Start();
	if (status != B_OK)
		return status;

	Client* client;
	status = create_client(&client);
	if (status != B_OK) {
		if (sClients.IsEmpty() && sParkedClients.IsEmpty())
			stop_device();
		return status;
	}
	sClients.Add(client);
	*_cookie = client;
	return B_OK;
}


static status_t
powervr_close(void* cookie)
{
	return B_OK;
}


static status_t
powervr_free(void* cookie)
{
	MutexLocker locker(sDevice->LockObject());
	Client* client = (Client*)cookie;
	sDevice->ProcessFirmwareEvents();
	sClients.Remove(client);
	if (!release_client(client))
		sParkedClients.Add(client);
	if (sClients.IsEmpty())
		stop_device();
	return B_OK;
}


static status_t
powervr_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
powervr_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


template<typename Type>
static status_t
copy_in(Type& value, const void* buffer, size_t length)
{
	if (length != sizeof(Type) || buffer == NULL || !IS_USER_ADDRESS(buffer))
		return B_BAD_VALUE;
	return user_memcpy(&value, buffer, sizeof(Type));
}


template<typename Type>
static status_t
copy_out(void* buffer, const Type& value)
{
	return user_memcpy(buffer, &value, sizeof(Type));
}


static status_t
powervr_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	Client* client = (Client*)cookie;

	switch (op) {
		case POWERVR_GET_INFO:
		{
			powervr_info info;
			memset(&info, 0, sizeof(info));
			info.api_version = POWERVR_JH7110_API_VERSION;
			info.core_clock_mhz = sDevice->CoreClock() / 1000000;
			info.bvnc = sDevice->BVNC();
			info.firmware_major = sDevice->FirmwareMajor();
			info.firmware_minor = sDevice->FirmwareMinor();
			info.firmware_build = sDevice->FirmwareBuild();
			info.general_heap_base = POWERVR_GENERAL_HEAP_BASE;
			info.general_heap_size = POWERVR_GENERAL_HEAP_SIZE;
			info.page_size = B_PAGE_SIZE;
			if (length != sizeof(info) || !IS_USER_ADDRESS(buffer))
				return B_BAD_VALUE;
			return copy_out(buffer, info);
		}

		case POWERVR_CREATE_BUFFER:
		{
			powervr_create_buffer request;
			status_t status = copy_in(request, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			Buffer* created;
			status = create_buffer(client, request.size, request.flags,
				&created, &request.address);
			if (status != B_OK)
				return status;
			request.size = created->size;
			request.handle = created->handle;
			request.area = created->userArea;
			return copy_out(buffer, request);
		}

		case POWERVR_IMPORT_AREA:
		{
			powervr_import_area request;
			status_t status = copy_in(request, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			Buffer* imported;
			// version 1 and 2 clients left the flags field (then
			// "reserved") zero
			status = import_area(client, request.area, request.offset,
				request.size, request.flags, &imported);
			if (status != B_OK)
				return status;
			request.size = imported->size;
			request.handle = imported->handle;
			return copy_out(buffer, request);
		}

		case POWERVR_SYNC_MEMORY:
		{
			// Beacon, version 3
			powervr_sync_memory request;
			status_t status = copy_in(request, buffer, length);
			if (status != B_OK)
				return status;
			if (request.flags != 0)
				return B_BAD_VALUE;
			if (request.handle < 0)
				return sync_user_memory(request.address, request.size);
			MutexLocker locker(sDevice->LockObject());
			Buffer* found = find_buffer(client, request.handle);
			if (found == NULL || request.offset > found->size
				|| request.size > found->size - request.offset) {
				return B_BAD_VALUE;
			}
			if ((found->flags & POWERVR_BUFFER_UNCACHED) != 0)
				return B_OK;
			bigtime_t begin = system_time();
			sync_buffer_range(found, request.offset, request.size);
			atomic_add64(&sClientSyncTime, system_time() - begin);
			atomic_add64((int64*)&sClientSyncBytes, request.size);
			return B_OK;
		}

		case POWERVR_DELETE_BUFFER:
		{
			int32 handle;
			status_t status = copy_in(handle, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			Buffer* found = find_buffer(client, handle);
			if (found == NULL)
				return B_BAD_VALUE;
			if (found->mappingCount > 0)
				return B_BUSY;
			delete_buffer(client, found);
			return B_OK;
		}

		case POWERVR_SET_BUFFER_CPU_ACCESS:
		{
			powervr_buffer_cpu_access request;
			status_t status = copy_in(request, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			Buffer* found = find_buffer(client, request.handle);
			if (found == NULL
				|| (found->flags & (POWERVR_BUFFER_SYNC_WHEN_MAPPED
					| POWERVR_BUFFER_UNCACHED)) == 0
				|| (request.access == 0 && found->cpuAccessCount == 0)) {
				return B_BAD_VALUE;
			}
			if ((found->flags & POWERVR_BUFFER_UNCACHED) != 0) {
				// nothing in the caches to keep in step
				found->cpuAccessCount += request.access != 0 ? 1 : -1;
				return B_OK;
			}
			// The first and the last access sync the buffer: stale lines go
			// before the CPU reads what the GPU wrote, and what the CPU
			// wrote reaches memory before the GPU reads it.
			if (request.access != 0) {
				if (found->cpuAccessCount++ == 0)
					sync_buffer(found);
			} else if (--found->cpuAccessCount == 0)
				sync_buffer(found);
			return B_OK;
		}

		case POWERVR_MAP_BUFFER:
		{
			powervr_map_buffer request;
			status_t status = copy_in(request, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			Buffer* found = find_buffer(client, request.handle);
			if (found == NULL)
				return B_BAD_VALUE;
			uint64 size = request.size != 0
				? request.size : found->size - request.offset;
			if ((request.offset | size | request.device_address)
					% B_PAGE_SIZE != 0
				|| request.offset > found->size
				|| size > found->size - request.offset || size == 0
				|| pvr_find_heap_containing(request.device_address, size)
					== NULL
				|| (request.flags & ~POWERVR_MAP_READ_ONLY) != 0) {
				return B_BAD_VALUE;
			}
			if (overlaps_mapping(client, request.device_address, size))
				return B_BUSY;

			Mapping* mapping = new(std::nothrow) Mapping;
			if (mapping == NULL)
				return B_NO_MEMORY;
			status = map_buffer(client, found, request.offset, size,
				request.device_address,
				(request.flags & POWERVR_MAP_READ_ONLY) != 0
					? PVR_MMU_MAP_READ_ONLY : 0);
			if (status != B_OK) {
				delete mapping;
				return status;
			}
			mapping->buffer = found;
			mapping->deviceAddress = request.device_address;
			mapping->offset = request.offset;
			mapping->size = size;
			mapping->pinCount = 0;
			found->mappingCount++;
			client->mappings.Add(mapping);
			return B_OK;
		}

		case POWERVR_UNMAP_BUFFER:
		{
			powervr_unmap_buffer request;
			status_t status = copy_in(request, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			for (MappingList::Iterator iterator
					= client->mappings.GetIterator();
					Mapping* mapping = iterator.Next();) {
				if (mapping->deviceAddress == request.device_address
					&& (request.size == 0 || request.size == mapping->size)) {
					if (mapping->pinCount > 0)
						return B_BUSY;
					remove_mapping(client, mapping);
					return pvr_mmu_flush_exec(sDevice->ContextEnvironment(),
						sDevice->Firmware(), client->mmu, 0);
				}
			}
			return B_BAD_VALUE;
		}

		case POWERVR_CREATE_CONTEXT:
		{
			// version 1 clients pass the request without the static state
			const size_t version1Size
				= offsetof(powervr_create_context, static_state);
			powervr_create_context request;
			memset(&request, 0, sizeof(request));
			if ((length != sizeof(request) && length != version1Size)
				|| buffer == NULL || !IS_USER_ADDRESS(buffer)
				|| user_memcpy(&request, buffer, length) != B_OK) {
				return B_BAD_VALUE;
			}
			MutexLocker locker(sDevice->LockObject());
			Context* context;
			status_t status = create_context(client, request, &context);
			if (status != B_OK)
				return status;
			request.handle = context->handle;
			return user_memcpy(buffer, &request, length);
		}

		case POWERVR_DELETE_CONTEXT:
		{
			int32 handle;
			status_t status = copy_in(handle, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			Context* context = find_context(client, handle);
			if (context == NULL)
				return B_BAD_VALUE;
			if (context->waiters > 0)
				return B_BUSY;
			return release_context(client, context) ? B_OK : B_BUSY;
		}

		case POWERVR_SUBMIT_COMPUTE:
		{
			powervr_submit_compute request;
			status_t status = copy_in(request, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			Context* context = find_context(client, request.context);
			if (context == NULL || context->type != POWERVR_CONTEXT_COMPUTE)
				return B_BAD_VALUE;
			status = submit_compute(client, context, request,
				&request.sequence);
			if (status != B_OK)
				return status;
			return copy_out(buffer, request);
		}

		case POWERVR_WAIT:
		{
			powervr_wait request;
			status_t status = copy_in(request, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			Context* context = find_context(client, request.context);
			if (context == NULL)
				return B_BAD_VALUE;
			if (!sequence_reached(context->lastSequence, request.sequence))
				return B_BAD_VALUE;
			// the context stays while it is waited for (DELETE_CONTEXT
			// refuses it), even with the lock dropped
			pvr_gpu_context* queue;
			uint32 value;
			wait_target(context, request.sequence, &queue, &value);
			context->waiters++;
			locker.Unlock();

			atomic_add((int32*)&sWaits, 1);
			bigtime_t waitStart = system_time();
			status = wait_for(queue, value, request.sequence,
				request.timeout, &request.completed);
			atomic_add64(&sWaitTime, system_time() - waitStart);

			locker.Lock();
			context->waiters--;
			sDevice->ProcessFirmwareEvents();
			if (status == B_OK) {
				// the CPU reads what the GPU wrote: drop stale cache lines
				sync_mapped_buffers(client);
				client->jobsCompleted++;
			}
			request.flags = context->resetFlags;
			request.reset_reason = context->resetReason;
			request.fault_address = context->faultAddress;
			context->resetFlags = 0;
			locker.Unlock();
			status_t copyStatus = copy_out(buffer, request);
			return status != B_OK ? status : copyStatus;
		}

		case POWERVR_CREATE_FREE_LIST:
		{
			powervr_create_free_list request;
			status_t status = copy_in(request, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			FreeList* freeList;
			status = create_free_list(client, request, &freeList);
			if (status != B_OK)
				return status;
			request.handle = freeList->handle;
			return copy_out(buffer, request);
		}

		case POWERVR_DELETE_FREE_LIST:
		{
			int32 handle;
			status_t status = copy_in(handle, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			FreeList* freeList = find_free_list(client, handle);
			if (freeList == NULL)
				return B_BAD_VALUE;
			return release_free_list(client, freeList);
		}

		case POWERVR_CREATE_HWRT_DATASET:
		{
			powervr_create_hwrt_dataset request;
			status_t status = copy_in(request, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			Dataset* dataset;
			status = create_dataset(client, request, &dataset);
			if (status != B_OK)
				return status;
			request.handle = dataset->handle;
			return copy_out(buffer, request);
		}

		case POWERVR_DELETE_HWRT_DATASET:
		{
			int32 handle;
			status_t status = copy_in(handle, buffer, length);
			if (status != B_OK)
				return status;
			MutexLocker locker(sDevice->LockObject());
			Dataset* dataset = find_dataset(client, handle);
			if (dataset == NULL)
				return B_BAD_VALUE;
			return release_dataset(client, dataset) ? B_OK : B_BUSY;
		}

		case POWERVR_SUBMIT_JOBS:
		{
			powervr_submit_jobs request;
			status_t status = copy_in(request, buffer, length);
			if (status != B_OK)
				return status;
			if (request.count == 0 || request.count > MAX_SUBMIT_JOBS
				|| !IS_USER_ADDRESS(request.jobs)) {
				return B_BAD_VALUE;
			}
			powervr_job jobs[MAX_SUBMIT_JOBS];
			size_t size = request.count * sizeof(powervr_job);
			if (user_memcpy(jobs, request.jobs, size) != B_OK)
				return B_BAD_ADDRESS;
			MutexLocker locker(sDevice->LockObject());
			status = submit_jobs(client, jobs, request.count);
			locker.Unlock();
			if (user_memcpy(request.jobs, jobs, size) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}

		case POWERVR_GET_PERF_COUNTERS:
		{
			// ROGUE_CR_PERF_* (pvr_rogue_cr_defs.h)
			if (length != sizeof(powervr_perf_counters)
				|| !IS_USER_ADDRESS(buffer)) {
				return B_BAD_VALUE;
			}
			MutexLocker locker(sDevice->LockObject());
			if (!sDevice->IsRunning())
				return B_DEV_NOT_READY;
			powervr_perf_counters counters;
			memset(&counters, 0, sizeof(counters));
			counters.time = system_time();
			counters.core_clock_mhz = sDevice->CoreClock() / 1000000;
			counters.ta_phases = sDevice->ReadRegister(0x6008);
			counters.fragment_phases = sDevice->ReadRegister(0x6010);
			counters.compute_phases = sDevice->ReadRegister(0x6018);
			counters.ta_cycles = sDevice->ReadRegister(0x6020);
			counters.fragment_cycles = sDevice->ReadRegister(0x6028);
			counters.compute_cycles = sDevice->ReadRegister(0x6030);
			counters.ta_or_fragment_cycles = sDevice->ReadRegister(0x6038);
			counters.slc_read_stalls = sDevice->ReadRegister(0x60b8);
			counters.slc_write_stalls = sDevice->ReadRegister(0x60c0);
			locker.Unlock();
			return copy_out(buffer, counters);
		}

		case POWERVR_GET_STATISTICS:
		{
			if (length != sizeof(powervr_statistics)
				|| !IS_USER_ADDRESS(buffer)) {
				return B_BAD_VALUE;
			}
			MutexLocker locker(sDevice->LockObject());
			sDevice->ProcessFirmwareEvents();
			powervr_statistics statistics;
			memset(&statistics, 0, sizeof(statistics));
			statistics.jobs_submitted = client->jobsSubmitted;
			statistics.jobs_completed = client->jobsCompleted;
			statistics.interrupts = sDevice->interrupts;
			statistics.mmu_page_faults = sDevice->mmuPageFaults;
			statistics.hardware_recoveries = sDevice->hardwareRecoveries;
			statistics.firmware_restarts = sDevice->firmwareStarts;
			statistics.free_list_grows = sFreeListGrows;
			statistics.free_list_reconstructions = sFreeListReconstructions;
			statistics.cache_sync_megabytes = sCacheSyncBytes >> 20;
			statistics.cache_sync_milliseconds = sCacheSyncTime / 1000;
			statistics.wait_milliseconds = atomic_get64(&sWaitTime) / 1000;
			statistics.submits = sSubmits;
			statistics.waits = atomic_get((int32*)&sWaits);
			statistics.client_sync_megabytes
				= atomic_get64((int64*)&sClientSyncBytes) >> 20;
			statistics.client_sync_milliseconds
				= atomic_get64(&sClientSyncTime) / 1000;
			locker.Unlock();
			return copy_out(buffer, statistics);
		}
	}

	return B_DEV_INVALID_IOCTL;
}


static device_hooks sHooks = {
	powervr_open,
	powervr_close,
	powervr_free,
	powervr_control,
	powervr_read,
	powervr_write,
};


//	#pragma mark - driver API


/*!	Beacon K1 M7: the SoC, from the device tree. The K1 counts only where
	this kernel has the K1 helpers (PowerVRDevice::K1Supported()), its
	device tree has the GPU (vendor "img,rgx" node or the mainline
	"spacemit,k1-gpu" compatible, or at least the SoC compatible) and the
	settings do not say "k1_gpu false"; else POWERVR_SOC_JH7110, which
	init_hardware() checks as before.
*/
static powervr_soc
detect_soc()
{
	if (gFDT == NULL || !PowerVRDevice::K1Supported())
		return POWERVR_SOC_JH7110;
	if (fdt_node_offset_by_compatible(gFDT, -1, "spacemit,k1-gpu") < 0
		&& fdt_node_offset_by_compatible(gFDT, -1, "img,img-bxe-2-32") < 0
		&& fdt_node_offset_by_compatible(gFDT, -1, "img,rgx") < 0
		&& fdt_node_offset_by_compatible(gFDT, -1, "spacemit,k1-x") < 0
		&& fdt_node_offset_by_compatible(gFDT, -1, "ky,x1") < 0
		&& fdt_node_offset_by_compatible(gFDT, -1, "spacemit,k1") < 0) {
		// riscv_soc_is_k1() said K1; trust it (DT naming varies)
		dprintf("powervr_jh7110: K1: no GPU node in the device tree, "
			"using the K1 defaults\n");
	}
	if (!PowerVRDevice::K1Enabled()) {
		dprintf("powervr_jh7110: K1: off (k1_gpu false in the settings)\n");
		return (powervr_soc)-1;
	}
	return POWERVR_SOC_K1;
}


status_t
init_hardware()
{
	// the GPU is only touched when the device is opened
	if (sSoc == POWERVR_SOC_K1 || detect_soc() == POWERVR_SOC_K1)
		return B_OK;
	if (gFDT == NULL
		|| (fdt_node_offset_by_compatible(gFDT, -1, "starfive,jh7110") < 0
			&& fdt_node_offset_by_compatible(gFDT, -1, "starfive,jh7110s")
				< 0)) {
		return B_DEVICE_NOT_FOUND;
	}
	// Beacon 0.7: the JH7110S (VisionFive 2 Lite) has the same BXE-4-32 GPU;
	// one image for all three boards.
	return B_OK;
}


//	#pragma mark - Beacon: GPU thermal limit


/*!	A thread reads the SoC temperature (jh7110_thermal's temperature
	module) once a second and keeps the GPU clock limit: one step down
	(594 -> 396 -> 297 -> 198 MHz) at or above THERMAL_DOWN_DECI, at most
	every THERMAL_DOWN_HOLD; straight to the lowest at THERMAL_CRITICAL_DECI;
	one step up below THERMAL_UP_DECI after THERMAL_UP_HOLD at a level.
	A running GPU gets the new clock while no job is queued (device lock
	held, every queue idle; after THERMAL_FORCE_AFTER of trying, at once).
	Without a temperature the limit is 396 MHz (the earlier default), or
	the settings' core_clock_mhz. Changes go to the syslog, at most one
	line per THERMAL_LOG_INTERVAL.
*/
#define THERMAL_INTERVAL		1000000		// 1 s
#define THERMAL_DOWN_DECI		700			// 70.0 C (the CPU guard's too)
#define THERMAL_UP_DECI			620
#define THERMAL_CRITICAL_DECI	800
#define THERMAL_DOWN_HOLD		5000000
#define THERMAL_UP_HOLD			15000000
#define THERMAL_FORCE_AFTER		3000000
#define THERMAL_LOG_INTERVAL	30000000
#define THERMAL_NO_SENSOR_CLOCK	396000000

static const uint64 kThermalLevels[] = {
	594000000, 396000000, 297000000, 198000000
};

static thread_id sThermalThread = -1;
static sem_id sThermalWake = -1;
static volatile bool sThermalQuit = false;


//!	Called with the device lock held: no job queued on any context.
static bool
gpu_idle()
{
	for (ClientList::Iterator clients = sClients.GetIterator();
			Client* client = clients.Next();) {
		for (ContextList::Iterator contexts = client->contexts.GetIterator();
				Context* context = contexts.Next();) {
			if (context->released)
				continue;
			if (context->type == POWERVR_CONTEXT_RENDER) {
				if (!sequence_reached(queue_value(&context->render.geom),
						context->geometryValue)
					|| !sequence_reached(queue_value(&context->render.frag),
						context->fragmentValue)) {
					return false;
				}
			} else if (!sequence_reached(queue_value(&context->gpu),
					context->lastSequence)) {
				return false;
			}
		}
	}
	return true;
}


static status_t
thermal_thread(void*)
{
	jh7110_thermal_temperature_module_info* sensor = NULL;
	uint32 level = 0;
	bigtime_t levelSince = system_time();
	bigtime_t pendingSince = 0;
	bigtime_t lastLog = 0;
	int32 unlogged = 0;
	uint64 maxClock = 0;
	bool explicitMax = false;
	bool limitOn = true;
	uint32 round = 0;
	bool first = true;

	while (!sThermalQuit) {
		if (round++ % 10 == 0)
			maxClock = PowerVRDevice::SettingsMaxClock(&explicitMax, &limitOn);
		if (sensor == NULL && (round - 1) % 10 == 0 && get_module(
				JH7110_THERMAL_TEMPERATURE_MODULE_NAME,
				(module_info**)&sensor) != B_OK) {
			sensor = NULL;
		}
		int32 deci = 0;
		bool haveTemperature = sensor != NULL
			&& sensor->read_temperature(&deci) == B_OK;

		// the highest level within maxClock
		uint32 top = 0;
		while (top + 1 < B_COUNT_OF(kThermalLevels)
			&& kThermalLevels[top] > maxClock) {
			top++;
		}
		uint32 bottom = B_COUNT_OF(kThermalLevels) - 1;
		if (level < top)
			level = top;

		uint64 limit;
		bigtime_t now = system_time();
		if (!haveTemperature || !limitOn) {
			// no limit to keep: the settings' clock, else the old default
			limit = explicitMax
				? maxClock : min_c(maxClock, THERMAL_NO_SENSOR_CLOCK);
			level = top;
		} else {
			if (deci >= THERMAL_CRITICAL_DECI) {
				if (level != bottom) {
					level = bottom;
					levelSince = now;
				}
			} else if (deci >= THERMAL_DOWN_DECI) {
				if (level < bottom && (first
						|| now - levelSince >= THERMAL_DOWN_HOLD)) {
					level++;
					levelSince = now;
				}
			} else if (deci < THERMAL_UP_DECI && level > top
				&& now - levelSince >= THERMAL_UP_HOLD) {
				level--;
				levelSince = now;
			}
			limit = min_c(maxClock, kThermalLevels[level]);
		}

		uint64 previousClock = sDevice->CoreClock();
		if (limit != sDevice->ClockLimit()) {
			sDevice->SetClockLimit(limit);
			pendingSince = now;
		}

		// a running GPU: change the clock between jobs
		bool changed = false;
		for (int i = 0; pendingSince != 0 && i < 100 && !sThermalQuit; i++) {
			{
				MutexLocker locker(sDevice->LockObject());
				if (!sDevice->IsRunning()) {
					// applies at the next power-up
					pendingSince = 0;
					break;
				}
				bool force = system_time() - pendingSince
					>= THERMAL_FORCE_AFTER;
				if (force || gpu_idle()) {
					sDevice->ApplyCoreClock();
					pendingSince = 0;
					changed = sDevice->CoreClock() != previousClock;
					break;
				}
			}
			snooze(2000);
		}

		if (changed || first) {
			if (first || lastLog == 0
				|| now - lastLog >= THERMAL_LOG_INTERVAL) {
				char temperature[32];
				if (haveTemperature) {
					snprintf(temperature, sizeof(temperature), "%" B_PRId32
						".%" B_PRId32 " C", deci / 10,
						deci % 10 < 0 ? -(deci % 10) : deci % 10);
				} else
					strlcpy(temperature, "no temperature", sizeof(temperature));
				dprintf("powervr_jh7110: GPU clock limit %" B_PRIu64 " MHz at "
					"%s%s (GPU %s at %" B_PRIu32 " MHz, %" B_PRId32 " changes "
					"not logged)\n", limit / 1000000, temperature,
					!limitOn ? ", thermal limit off" : "",
					sDevice->IsRunning() ? "running" : "off",
					sDevice->CoreClock() / 1000000, unlogged);
				lastLog = now;
				unlogged = 0;
			} else
				unlogged++;
		}
		first = false;

		acquire_sem_etc(sThermalWake, 1, B_RELATIVE_TIMEOUT, THERMAL_INTERVAL);
	}

	if (sensor != NULL)
		put_module(JH7110_THERMAL_TEMPERATURE_MODULE_NAME);
	return B_OK;
}


status_t
init_driver()
{
	// Beacon K1 M7
	sSoc = detect_soc();
	if (sSoc != POWERVR_SOC_JH7110 && sSoc != POWERVR_SOC_K1)
		return B_DEVICE_NOT_FOUND;
	sDevice = new(std::nothrow) PowerVRDevice(sSoc);
	if (sDevice == NULL)
		return B_NO_MEMORY;
	sDevice->SetResetHook(context_reset, NULL);
	sDevice->SetEventHook(firmware_event, NULL);
	if (sSoc == POWERVR_SOC_K1)
		pvr_device_desc_init_bxe_2_32(&sDeviceDesc);
	else
		pvr_device_desc_init_bxe_4_32(&sDeviceDesc);
	new(&sClients) ClientList;
	new(&sParkedClients) ClientList;

	// Beacon: GPU thermal limit (JH7110 only: the K1 has no sensor driver
	// and its own clock steps; Beacon K1 M7)
	if (sSoc != POWERVR_SOC_JH7110)
		return B_OK;
	sThermalQuit = false;
	sThermalWake = create_sem(0, "powervr thermal");
	if (sThermalWake >= 0) {
		sThermalThread = spawn_kernel_thread(thermal_thread,
			"powervr thermal limit", B_LOW_PRIORITY, NULL);
		if (sThermalThread >= 0)
			resume_thread(sThermalThread);
	}
	return B_OK;
}


void
uninit_driver()
{
	if (sThermalThread >= 0) {
		sThermalQuit = true;
		release_sem(sThermalWake);
		status_t result;
		wait_for_thread(sThermalThread, &result);
		sThermalThread = -1;
	}
	if (sThermalWake >= 0) {
		delete_sem(sThermalWake);
		sThermalWake = -1;
	}
	delete sDevice;
	sDevice = NULL;
}


const char**
publish_devices()
{
	return sDeviceNames;
}


device_hooks*
find_device(const char* name)
{
	return &sHooks;
}
