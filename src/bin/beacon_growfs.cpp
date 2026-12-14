/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * beacon_growfs: make the Beacon SD card image fill the card (like Raspberry
 * Pi OS does on first boot). See docs/beacon/FILL-CARD.md.
 *
 * Step 1 (this tool, run from launch_daemon at boot): grow the MBR entry of
 * the boot BFS partition to the end of the card. Only the partition table
 * entry changes; the mounted volume is not touched.
 * Step 2 (the BFS add-on, next boot): Volume::_GrowToDevice() grows the
 * volume to its larger partition at mount time, before anything uses it.
 *
 * 0.7.1 (M9): GPT cards too (the one-card JH7110 + K1 image): the tool then
 * rewrites the GPT itself (beacon_growfs_gpt.h): backup entry array and
 * header at the new end of the card, then the primary entries + header,
 * then the protective MBR size. The kernel's partition map is not changed
 * in place; it reads the new table on the next boot, like the MBR path.
 *
 * The tool is a no-op (logs why) unless all of these hold: the boot volume
 * is BFS on a primary partition of an Intel (MBR) or GPT partition map on a real
 * disk device (not a file/image), it is the physically last partition, and
 * the volume was made with room to grow (grow_reserve). Other partitions
 * (EFI, VF2 FAT) are never touched; the kernel's partition map add-on also
 * refuses to overlap a following partition.
 */


#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <DiskDevice.h>
#include <DiskDeviceRoster.h>
#include <DiskDeviceTypes.h>
#include <OS.h>
#include <Partition.h>
#include <Path.h>

#include <ddm_userland_interface_defs.h>
#include <syscalls.h>

#include "beacon_growfs_math.h"
#include "beacon_growfs_gpt.h"


using namespace beacon_growfs;


static const char* kLogPath = "/boot/system/var/log/beacon_growfs.log";
static const char* kStateDir = "/boot/system/settings/beacon";
static const char* kDoneFile = "/boot/system/settings/beacon/fill-card.done";
static const char* kStateFile = "/boot/system/settings/beacon/fill-card.state";

static FILE* sLog = NULL;
static bool sDryRun = false;


static void
log(const char* format, ...)
{
	char buffer[1024];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);

	time_t now = time(NULL);
	struct tm tm;
	char stamp[32];
	strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", localtime_r(&now, &tm));

	printf("%s\n", buffer);
	if (sLog != NULL) {
		fprintf(sLog, "%s beacon_growfs: %s\n", stamp, buffer);
		fflush(sLog);
	}
}


static void
write_file(const char* path, const char* text)
{
	if (sDryRun)
		return;
	mkdir(kStateDir, 0755);
	FILE* file = fopen(path, "w");
	if (file == NULL) {
		log("cannot write %s: %s", path, strerror(errno));
		return;
	}
	fprintf(file, "%s\n", text);
	fclose(file);
	sync();
}


static void
mark_done(const char* reason)
{
	char text[512];
	time_t now = time(NULL);
	snprintf(text, sizeof(text), "%s (%s)", reason, ctime(&now));
	// ctime() ends in a newline
	char* newline = strchr(text, '\n');
	if (newline != NULL)
		memmove(newline, newline + 1, strlen(newline));
	write_file(kDoneFile, text);
	write_file(kStateFile, "done");
	log("done: %s", reason);
}


static int64_t
mib(int64_t bytes)
{
	return bytes / kMiB;
}


/*!	Finds the change counters of the device (parent) and our partition, as
	the private resize syscall wants them (BPartition does not expose them).
*/
static status_t
get_change_counters(partition_id deviceID, partition_id parentID,
	partition_id childID, int32* parentCounter, int32* childCounter)
{
	size_t neededSize = 0;
	status_t status = _kern_get_disk_device_data(deviceID, false, NULL, 0,
		&neededSize);
	if (status != B_OK && status != B_BUFFER_OVERFLOW)
		return status;

	void* buffer = malloc(neededSize);
	if (buffer == NULL)
		return B_NO_MEMORY;
	status = _kern_get_disk_device_data(deviceID, false,
		(user_disk_device_data*)buffer, neededSize, &neededSize);
	if (status != B_OK) {
		free(buffer);
		return status;
	}

	bool foundParent = false;
	bool foundChild = false;
	user_partition_data* stack[64];
	int depth = 0;
	stack[depth++]
		= &((user_disk_device_data*)buffer)->device_partition_data;
	while (depth > 0) {
		user_partition_data* data = stack[--depth];
		if (data->id == parentID) {
			*parentCounter = data->change_counter;
			foundParent = true;
		}
		if (data->id == childID) {
			*childCounter = data->change_counter;
			foundChild = true;
		}
		for (int32 i = 0; i < data->child_count && depth < 64; i++)
			stack[depth++] = data->children[i];
	}
	free(buffer);

	return foundParent && foundChild ? B_OK : B_ENTRY_NOT_FOUND;
}


/*!	GPT card: finds the entry that starts at \a firstLba, grows it to end at
	\a newLast and moves the backup GPT to the end of the card
	(\a totalSectors). Write order: backup entries + backup header (outside
	every partition), primary header + entries (LBA 1-33, one write), then
	the protective MBR's size field.
*/
static status_t
grow_gpt(const char* devicePath, uint64_t totalSectors, uint64_t firstLba,
	uint64_t newLast)
{
	int fd = open(devicePath, O_RDWR);
	if (fd < 0)
		return errno;

	status_t status = B_OK;
	uint8_t* table = NULL;
	do {
		uint8_t primary[kGptSector];
		if (read_pos(fd, kGptSector, primary, kGptSector) != kGptSector) {
			status = B_IO_ERROR;
			break;
		}
		gpt_header_info info = gpt_parse_header(primary);
		if (!info.valid || info.entries_lba != 2) {
			log("GPT: primary header not valid or entries not at LBA 2");
			status = B_BAD_DATA;
			break;
		}
		size_t arrayBytes = (size_t)info.entry_count * info.entry_size;
		size_t arraySectors = (arrayBytes + kGptSector - 1) / kGptSector;
		if (2 + arraySectors > info.first_usable) {
			status = B_BAD_DATA;
			break;
		}
		// LBA 1 + entries, read and written as one block
		size_t tableBytes = (1 + arraySectors) * kGptSector;
		table = (uint8_t*)malloc(tableBytes);
		if (table == NULL) {
			status = B_NO_MEMORY;
			break;
		}
		if (read_pos(fd, kGptSector, table, tableBytes)
				!= (ssize_t)tableBytes) {
			status = B_IO_ERROR;
			break;
		}
		uint8_t* entries = table + kGptSector;

		int32 index = -1;
		for (uint32 i = 0; i < info.entry_count; i++) {
			if (gpt_entry_used(entries, info.entry_size, i)
				&& gpt_entry_first(entries, info.entry_size, i) == firstLba) {
				index = i;
				break;
			}
		}
		if (index < 0) {
			log("GPT: no entry starts at LBA %" B_PRIu64, firstLba);
			status = B_ENTRY_NOT_FOUND;
			break;
		}

		uint8_t newPrimary[kGptSector];
		uint8_t newBackup[kGptSector];
		uint64_t backupEntriesLba = 0;
		if (!gpt_grow(primary, entries, arraySectors * kGptSector,
				totalSectors, index, newLast, newPrimary, newBackup,
				backupEntriesLba)) {
			log("GPT: entry %" B_PRId32 " cannot grow to LBA %" B_PRIu64
				" on a card of %" B_PRIu64 " sectors", index + 1, newLast,
				totalSectors);
			status = B_BAD_VALUE;
			break;
		}
		log("GPT: entry %" B_PRId32 " LBA %" B_PRIu64 "-%" B_PRIu64
			", backup header at LBA %" B_PRIu64, index + 1, firstLba, newLast,
			totalSectors - 1);

		// 1. backup entries + header at the new end of the card
		if (write_pos(fd, backupEntriesLba * kGptSector, entries,
				arraySectors * kGptSector)
					!= (ssize_t)(arraySectors * kGptSector)
			|| write_pos(fd, (totalSectors - 1) * kGptSector, newBackup,
				kGptSector) != kGptSector
			|| fsync(fd) != 0) {
			status = errno != 0 ? errno : B_IO_ERROR;
			break;
		}
		// 2. primary header + entries
		memcpy(table, newPrimary, kGptSector);
		if (write_pos(fd, kGptSector, table, tableBytes)
				!= (ssize_t)tableBytes || fsync(fd) != 0) {
			status = errno != 0 ? errno : B_IO_ERROR;
			break;
		}
		// 3. protective MBR: partition 1 (type 0xee) covers the whole card
		uint8_t mbr[kGptSector];
		if (read_pos(fd, 0, mbr, kGptSector) == kGptSector
			&& mbr[510] == 0x55 && mbr[511] == 0xaa && mbr[446 + 4] == 0xee) {
			uint64_t count = totalSectors - 1;
			if (count > 0xffffffffULL)
				count = 0xffffffffULL;
			gpt_put_le(mbr + 446 + 12, count, 4);
			write_pos(fd, 0, mbr, kGptSector);
			fsync(fd);
		}
	} while (false);

	free(table);
	close(fd);
	return status;
}


static int
run(const char* mountPoint)
{
	BDiskDeviceRoster roster;
	BDiskDevice device;
	BPartition* partition = NULL;
	status_t status = roster.FindPartitionByMountPoint(mountPoint, &device,
		&partition);
	if (status != B_OK || partition == NULL) {
		log("no partition for %s: %s; nothing to do", mountPoint,
			strerror(status));
		return 0;
	}

	BPath devicePath;
	device.GetPath(&devicePath);
	BPath partitionPath;
	partition->GetPath(&partitionPath);
	log("boot volume %s on %s (device %s, %" B_PRId64 " MiB)",
		mountPoint, partitionPath.Path(), devicePath.Path(),
		mib(device.Size()));

	if (device.IsFile()) {
		mark_done("boot device is a file/image, not a card");
		return 0;
	}
	if (device.IsReadOnlyMedia() || partition->IsReadOnly()) {
		mark_done("boot device is read-only");
		return 0;
	}

	BPartition* parent = partition->Parent();
	if (parent == NULL || parent->ID() != device.ID()) {
		mark_done("boot partition is not a primary partition of the disk");
		return 0;
	}
	bool gpt = device.ContentType() != NULL
		&& strcmp(device.ContentType(), kPartitionTypeEFI) == 0;
	if (device.ContentType() == NULL
		|| (!gpt && strcmp(device.ContentType(), kPartitionTypeIntel) != 0)) {
		mark_done("disk uses neither an MBR (Intel) nor a GPT partition map; "
			"not supported");
		return 0;
	}
	if (gpt && device.BlockSize() != kGptSector) {
		mark_done("GPT disk with a block size other than 512; not supported");
		return 0;
	}
	if (partition->ContentType() == NULL
		|| strcmp(partition->ContentType(), kPartitionTypeBFS) != 0) {
		mark_done("boot volume is not BFS");
		return 0;
	}

	partition_facts facts;
	facts.device_size = device.Size();
	if (gpt) {
		// the partition must end before the backup entry array (32 sectors
		// for 128 entries of 128 bytes) and the backup header
		facts.device_size -= 33 * (int64_t)kGptSector;
	}
	facts.offset = partition->Offset();
	facts.size = partition->Size();
	facts.content_size = partition->ContentSize();
	facts.partition_follows = false;
	for (int32 i = 0; i < device.CountChildren(); i++) {
		BPartition* child = device.ChildAt(i);
		if (child == partition)
			continue;
		log("  other partition %" B_PRId32 ": offset %" B_PRId64 " MiB, "
			"%" B_PRId64 " MiB, %s", child->Index() + 1, mib(child->Offset()),
			mib(child->Size()),
			child->ContentType() != NULL ? child->ContentType() : "-");
		if (child->Offset() > facts.offset)
			facts.partition_follows = true;
	}

	// read the BFS super block (read-only open of the mounted partition)
	uint8_t superBlock[1024];
	int fd = open(partitionPath.Path(), O_RDONLY);
	if (fd < 0 || read_pos(fd, 0, superBlock, sizeof(superBlock))
			!= (ssize_t)sizeof(superBlock)) {
		log("cannot read the super block from %s: %s; will retry next boot",
			partitionPath.Path(), strerror(errno));
		if (fd >= 0)
			close(fd);
		return 1;
	}
	close(fd);
	bfs_layout layout = parse_bfs_super_block(superBlock);

	log("partition: offset %" B_PRId64 " MiB, size %" B_PRId64 " MiB; BFS %"
		B_PRId64 " MiB, can grow to %" B_PRId64 " MiB", mib(facts.offset),
		mib(facts.size), mib(layout.num_blocks * layout.block_size),
		mib(bfs_max_size(layout)));

	decision result = decide(facts, layout);
	log("decision: %s", action_name(result.what));

	switch (result.what) {
		case ACTION_NONE:
			mark_done("the boot volume fills the card");
			return 0;
		case ACTION_SKIP_LAYOUT:
			mark_done("another partition follows the boot partition "
				"(image made before fill-card); not touched");
			return 0;
		case ACTION_SKIP_NO_ROOM:
			mark_done("the BFS volume has no room reserved to grow "
				"(image made before fill-card); not touched");
			return 0;
		case ACTION_SKIP_INVALID:
			mark_done("unexpected partition or super block values; "
				"not touched");
			return 0;
		case ACTION_WAIT_REBOOT:
			log("the partition already fills the card; the file system "
				"grows on the next restart");
			write_file(kStateFile, "restart-pending");
			return 0;
		case ACTION_RESIZE:
			break;
	}

	log("growing partition %" B_PRId32 " from %" B_PRId64 " MiB to %"
		B_PRId64 " MiB (card %" B_PRId64 " MiB)", partition->Index() + 1,
		mib(facts.size), mib(result.new_size), mib(facts.device_size));
	if (sDryRun) {
		log("dry run: nothing written");
		return 0;
	}

	if (gpt) {
		status = grow_gpt(devicePath.Path(), device.Size() / kGptSector,
			partition->Offset() / kGptSector,
			(partition->Offset() + result.new_size) / kGptSector - 1);
		if (status != B_OK) {
			log("rewriting the GPT failed: %s; will retry next boot",
				strerror(status));
			return 1;
		}
		sync();
		log("GPT updated (backup header moved to the end of the card); the "
			"file system grows to fill it on the next restart");
		write_file(kStateFile, "restart-pending");
		return 0;
	}

	int32 parentCounter = 0;
	int32 childCounter = 0;
	status = get_change_counters(device.ID(), device.ID(), partition->ID(),
		&parentCounter, &childCounter);
	if (status != B_OK) {
		log("cannot get the partition change counters: %s; will retry next "
			"boot", strerror(status));
		return 1;
	}

	// Only the partition entry: the content size stays as it is, so the
	// kernel does not try to resize the mounted BFS volume. The BFS add-on
	// grows the volume at the next mount. (BPartition::Resize() cannot be
	// used: it insists on resizing the content too, which the BFS disk
	// system does not offer for a mounted volume.)
	status = _kern_resize_partition(device.ID(), &parentCounter,
		partition->ID(), &childCounter, result.new_size,
		partition->ContentSize());
	if (status != B_OK) {
		log("resizing the partition failed: %s; nothing changed, will retry "
			"next boot", strerror(status));
		return 1;
	}
	sync();

	log("partition table updated; the file system grows to fill it on the "
		"next restart");
	write_file(kStateFile, "restart-pending");
	return 0;
}


static int
notify_user()
{
	// wait (up to two minutes) for the boot-time run to decide
	for (int i = 0; i < 24; i++) {
		FILE* file = fopen(kStateFile, "r");
		char state[64] = "";
		if (file != NULL) {
			if (fgets(state, sizeof(state), file) == NULL)
				state[0] = '\0';
			fclose(file);
		}
		if (strncmp(state, "restart-pending", 15) == 0) {
			// The launch job no longer "requires" Deskbar (a skipped job
			// that required it kept first-login from launching); wait for
			// Deskbar here so the notification has somewhere to show.
			system("/boot/system/bin/waitfor -m application/x-vnd.Be-TSKB");
			system("/bin/notify --type important --group 'SD card' "
				"--title 'Using the whole SD card' "
				"'Restart once to make the full card available.' &");
			return 0;
		}
		if (strncmp(state, "done", 4) == 0)
			return 0;
		snooze(5000000);
	}
	return 0;
}


static void
usage()
{
	fprintf(stderr, "Usage: beacon_growfs [--first-boot] [--dry-run] "
		"[--notify] [<mount point>]\n"
		"Grows the boot partition to fill the card (see "
		"docs/beacon/FILL-CARD.md).\n"
		"  --first-boot  do nothing if %s exists\n"
		"  --dry-run     only report what would be done\n"
		"  --notify      tell the user when a restart is needed\n",
		kDoneFile);
}


int
main(int argc, char** argv)
{
	bool firstBoot = false;
	bool notify = false;
	const char* mountPoint = "/boot";

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--first-boot") == 0)
			firstBoot = true;
		else if (strcmp(argv[i], "--dry-run") == 0 || strcmp(argv[i], "-n") == 0)
			sDryRun = true;
		else if (strcmp(argv[i], "--notify") == 0)
			notify = true;
		else if (argv[i][0] == '-') {
			usage();
			return 1;
		} else
			mountPoint = argv[i];
	}

	if (notify)
		return notify_user();

	if (firstBoot && access(kDoneFile, F_OK) == 0)
		return 0;

	if (!sDryRun)
		sLog = fopen(kLogPath, "a");

	int result = run(mountPoint);
	// errors never stop the boot: launch_daemon ignores our exit code
	if (sLog != NULL)
		fclose(sLog);
	return result;
}
