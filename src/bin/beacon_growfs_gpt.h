/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * beacon_growfs (0.7.1): GPT support. Pure functions on sector buffers, so
 * the same code runs in the tool and in host tests. See
 * docs/beacon/FILL-CARD.md "GPT cards".
 *
 * Growing the last partition of a GPT card needs more than the entry: the
 * backup header and entry array must move to the new end of the card, and
 * the primary header's last usable LBA and alternate LBA change with them
 * (UEFI spec 2.10, 5.3). Disk and partition GUIDs, names and every other
 * entry stay as they are.
 */
#ifndef BEACON_GROWFS_GPT_H
#define BEACON_GROWFS_GPT_H


#include <stdint.h>
#include <string.h>


namespace beacon_growfs {


static const uint32_t kGptSector = 512;
static const uint32_t kGptHeaderSize = 92;


static inline uint32_t
gpt_crc32(const uint8_t* data, size_t length, uint32_t crc = 0)
{
	crc = ~crc;
	for (size_t i = 0; i < length; i++) {
		crc ^= data[i];
		for (int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
	}
	return ~crc;
}


static inline uint64_t
gpt_le(const uint8_t* p, int bytes)
{
	uint64_t value = 0;
	for (int i = bytes - 1; i >= 0; i--)
		value = (value << 8) | p[i];
	return value;
}


static inline void
gpt_put_le(uint8_t* p, uint64_t value, int bytes)
{
	for (int i = 0; i < bytes; i++) {
		p[i] = value & 0xff;
		value >>= 8;
	}
}


struct gpt_header_info {
	bool		valid;
	uint64_t	current_lba;
	uint64_t	alternate_lba;
	uint64_t	first_usable;
	uint64_t	last_usable;
	uint64_t	entries_lba;
	uint32_t	entry_count;
	uint32_t	entry_size;
	uint32_t	entries_crc;
};


//! \a sector is one 512-byte sector holding a GPT header.
static inline gpt_header_info
gpt_parse_header(const uint8_t* sector)
{
	gpt_header_info info;
	memset(&info, 0, sizeof(info));
	if (memcmp(sector, "EFI PART", 8) != 0)
		return info;
	uint32_t size = (uint32_t)gpt_le(sector + 12, 4);
	if (size < kGptHeaderSize || size > kGptSector)
		return info;
	uint8_t copy[kGptSector];
	memcpy(copy, sector, size);
	memset(copy + 16, 0, 4);
	if (gpt_crc32(copy, size) != (uint32_t)gpt_le(sector + 16, 4))
		return info;
	info.current_lba = gpt_le(sector + 24, 8);
	info.alternate_lba = gpt_le(sector + 32, 8);
	info.first_usable = gpt_le(sector + 40, 8);
	info.last_usable = gpt_le(sector + 48, 8);
	info.entries_lba = gpt_le(sector + 72, 8);
	info.entry_count = (uint32_t)gpt_le(sector + 80, 4);
	info.entry_size = (uint32_t)gpt_le(sector + 84, 4);
	info.entries_crc = (uint32_t)gpt_le(sector + 88, 4);
	info.valid = info.entry_size >= 128 && info.entry_size <= 512
		&& info.entry_count >= 1 && info.entry_count <= 1024
		&& info.last_usable >= info.first_usable;
	return info;
}


static inline uint64_t
gpt_entry_first(const uint8_t* entries, uint32_t entrySize, uint32_t index)
{
	return gpt_le(entries + index * entrySize + 32, 8);
}


static inline uint64_t
gpt_entry_last(const uint8_t* entries, uint32_t entrySize, uint32_t index)
{
	return gpt_le(entries + index * entrySize + 40, 8);
}


static inline bool
gpt_entry_used(const uint8_t* entries, uint32_t entrySize, uint32_t index)
{
	const uint8_t* type = entries + index * entrySize;
	for (int i = 0; i < 16; i++) {
		if (type[i] != 0)
			return true;
	}
	return false;
}


/*!	Rewrites a GPT for a card of \a totalSectors sectors with entry
	\a index ending at \a newLast. \a primary is the primary header sector
	(LBA 1), \a entries the entry array (\a entriesBytes, a multiple of 512).
	On success fills \a newPrimary and \a newBackup (header sectors) and
	updates \a entries in place; the caller writes the entries at the
	primary entries LBA and at \a backupEntriesLba, the backup header at
	totalSectors - 1, the primary header at LBA 1. Returns false (and
	changes nothing) if the numbers do not allow it.
*/
static inline bool
gpt_grow(const uint8_t* primary, uint8_t* entries, size_t entriesBytes,
	uint64_t totalSectors, uint32_t index, uint64_t newLast,
	uint8_t* newPrimary, uint8_t* newBackup, uint64_t& backupEntriesLba)
{
	gpt_header_info info = gpt_parse_header(primary);
	if (!info.valid || info.current_lba != 1 || index >= info.entry_count)
		return false;
	size_t arrayBytes = (size_t)info.entry_count * info.entry_size;
	if (arrayBytes > entriesBytes)
		return false;
	if (gpt_crc32(entries, arrayBytes) != info.entries_crc)
		return false;
	uint64_t arraySectors = (arrayBytes + kGptSector - 1) / kGptSector;
	if (totalSectors < info.first_usable + arraySectors + 2)
		return false;

	uint64_t lastUsable = totalSectors - 2 - arraySectors;
	backupEntriesLba = totalSectors - 1 - arraySectors;
	uint64_t first = gpt_entry_first(entries, info.entry_size, index);
	uint64_t oldLast = gpt_entry_last(entries, info.entry_size, index);
	if (!gpt_entry_used(entries, info.entry_size, index) || newLast < oldLast
		|| newLast > lastUsable || first > newLast)
		return false;
	// it must stay the physically last partition
	for (uint32_t i = 0; i < info.entry_count; i++) {
		if (i == index || !gpt_entry_used(entries, info.entry_size, i))
			continue;
		if (gpt_entry_last(entries, info.entry_size, i) >= first)
			return false;
	}

	gpt_put_le(entries + index * info.entry_size + 40, newLast, 8);
	uint32_t entriesCrc = gpt_crc32(entries, arrayBytes);

	uint32_t headerSize = (uint32_t)gpt_le(primary + 12, 4);
	memcpy(newPrimary, primary, kGptSector);
	gpt_put_le(newPrimary + 32, totalSectors - 1, 8);	// alternate LBA
	gpt_put_le(newPrimary + 48, lastUsable, 8);
	gpt_put_le(newPrimary + 88, entriesCrc, 4);
	memset(newPrimary + 16, 0, 4);
	gpt_put_le(newPrimary + 16, gpt_crc32(newPrimary, headerSize), 4);

	memcpy(newBackup, newPrimary, kGptSector);
	gpt_put_le(newBackup + 24, totalSectors - 1, 8);	// current LBA
	gpt_put_le(newBackup + 32, 1, 8);					// alternate LBA
	gpt_put_le(newBackup + 72, backupEntriesLba, 8);
	memset(newBackup + 16, 0, 4);
	gpt_put_le(newBackup + 16, gpt_crc32(newBackup, headerSize), 4);
	return true;
}


}	// namespace beacon_growfs


#endif	// BEACON_GROWFS_GPT_H
