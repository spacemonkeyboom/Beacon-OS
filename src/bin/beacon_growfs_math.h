/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * Beacon: the pure decision logic of beacon_growfs (fill the SD card on
 * first boot). No Haiku APIs here, so the host test can compile it as is.
 * See docs/beacon/FILL-CARD.md.
 */
#ifndef BEACON_GROWFS_MATH_H
#define BEACON_GROWFS_MATH_H


#include <stdint.h>
#include <string.h>


namespace beacon_growfs {


static const int64_t kMiB = 1024 * 1024;
static const int64_t kMinGrowth = 32 * kMiB;
	// below this the partition is considered to fill the card already
static const int64_t kMBRLimit = (int64_t)0xffffffffLL * 512;
	// an MBR entry ends before sector 2^32


// The BFS super block fields the decision needs (little endian on disk).
struct bfs_layout {
	bool	valid;
	int64_t	block_size;
	int64_t	num_blocks;
	int64_t	ag_shift;
	int64_t	blocks_per_ag;		// bitmap blocks per allocation group
	int64_t	num_ags;
	int64_t	log_start_block;
	int64_t	log_length;
	bool	log_clean;			// log_start == log_end
};


static inline int64_t
read_le(const uint8_t* p, int bytes)
{
	int64_t value = 0;
	for (int i = bytes - 1; i >= 0; i--)
		value = (value << 8) | p[i];
	if (bytes == 4 && (value & 0x80000000LL) != 0)
		value -= 0x100000000LL;
	return value;
}


/*!	\a data holds the first 1024 bytes of the partition. */
static inline bfs_layout
parse_bfs_super_block(const uint8_t* data)
{
	bfs_layout layout;
	memset(&layout, 0, sizeof(layout));

	const uint8_t* sb = data + 512;
	const int64_t kMagic1 = 0x42465331;	// 'BFS1'
	const int64_t kMagic2 = (int32_t)0xdd121031;
	const int64_t kMagic3 = 0x15b6830e;
	if (read_le(sb + 32, 4) != kMagic1 || read_le(sb + 68, 4) != kMagic2
		|| read_le(sb + 112, 4) != kMagic3)
		return layout;

	layout.block_size = read_le(sb + 40, 4);
	layout.num_blocks = read_le(sb + 48, 8);
	layout.blocks_per_ag = read_le(sb + 72, 4);
	layout.ag_shift = read_le(sb + 76, 4);
	layout.num_ags = read_le(sb + 80, 4);
	int64_t logGroup = read_le(sb + 88, 4);
	int64_t logStart = read_le(sb + 92, 2);
	layout.log_length = read_le(sb + 94, 2);
	layout.log_start_block = (logGroup << layout.ag_shift) + logStart;
	layout.log_clean = read_le(sb + 96, 8) == read_le(sb + 104, 8);

	layout.valid = layout.block_size >= 1024 && layout.block_size <= 8192
		&& layout.ag_shift >= 1 && layout.ag_shift <= 16
		&& layout.blocks_per_ag >= 1 && layout.num_ags >= 1
		&& layout.num_blocks >= 10 && logGroup == 0;
	return layout;
}


/*!	Largest size in bytes the volume can grow to in place, i.e. the room
	reserved for the block bitmap in front of the log (mirrors
	Volume::_GrowToDevice() in the BFS add-on). 0 if no room was reserved.
*/
static inline int64_t
bfs_max_size(const bfs_layout& layout)
{
	if (!layout.valid)
		return 0;
	int64_t groupBlocks = (int64_t)1 << layout.ag_shift;
	if (groupBlocks != layout.blocks_per_ag * layout.block_size * 8)
		return 0;
	int64_t bitmapEnd = 1 + layout.num_ags * layout.blocks_per_ag;
	if (layout.log_start_block <= bitmapEnd)
		return 0;
	int64_t maxGroups = (layout.log_start_block - 1) / layout.blocks_per_ag;
	if (maxGroups > 65535)
		maxGroups = 65535;
	return maxGroups * groupBlocks * layout.block_size;
}


enum action {
	ACTION_NONE = 0,		// fills the card (or as much as BFS can use): done
	ACTION_RESIZE,			// grow the partition entry to new_size
	ACTION_WAIT_REBOOT,		// partition grown, BFS grows at the next mount
	ACTION_SKIP_LAYOUT,		// another partition follows: never touch
	ACTION_SKIP_NO_ROOM,	// BFS has no room reserved (older image)
	ACTION_SKIP_INVALID		// not a usable BFS volume / bad numbers
};


struct partition_facts {
	int64_t	device_size;
	int64_t	offset;				// of our partition, from device start
	int64_t	size;				// of our partition
	int64_t	content_size;		// BFS size as the kernel sees it
	bool	partition_follows;	// any other partition at a higher offset
};


struct decision {
	action	what;
	int64_t	new_size;			// for ACTION_RESIZE
	int64_t	target_size;		// what the partition should end up as
};


static inline decision
decide(const partition_facts& facts, const bfs_layout& layout)
{
	decision result = { ACTION_SKIP_INVALID, 0, 0 };

	if (!layout.valid || facts.offset <= 0 || facts.size <= 0
		|| facts.device_size < facts.offset + facts.size)
		return result;
	if (facts.partition_follows) {
		result.what = ACTION_SKIP_LAYOUT;
		return result;
	}

	int64_t maxFs = bfs_max_size(layout);
	if (maxFs == 0) {
		result.what = ACTION_SKIP_NO_ROOM;
		return result;
	}

	// where the partition should end: card end, MBR limit, BFS limit
	int64_t end = facts.device_size;
	if (end > kMBRLimit)
		end = kMBRLimit;
	if (end > facts.offset + maxFs)
		end = facts.offset + maxFs;
	end -= end % kMiB;
	int64_t target = end - facts.offset;
	target -= target % layout.block_size;
	result.target_size = target;

	if (target > facts.size + kMinGrowth) {
		result.what = ACTION_RESIZE;
		result.new_size = target;
		return result;
	}

	// partition is as big as it gets; has the file system caught up?
	int64_t fsSize = layout.num_blocks * layout.block_size;
	int64_t groupBytes = ((int64_t)1 << layout.ag_shift) * layout.block_size;
	if (fsSize + groupBytes <= facts.size && fsSize < maxFs) {
		// BFS grows by whole groups and only by at least one group
		result.what = ACTION_WAIT_REBOOT;
		return result;
	}

	result.what = ACTION_NONE;
	return result;
}


static inline const char*
action_name(action what)
{
	switch (what) {
		case ACTION_NONE: return "none";
		case ACTION_RESIZE: return "resize";
		case ACTION_WAIT_REBOOT: return "wait-reboot";
		case ACTION_SKIP_LAYOUT: return "skip-layout";
		case ACTION_SKIP_NO_ROOM: return "skip-no-room";
		case ACTION_SKIP_INVALID: return "skip-invalid";
	}
	return "?";
}


}	// namespace beacon_growfs


#endif	// BEACON_GROWFS_MATH_H
