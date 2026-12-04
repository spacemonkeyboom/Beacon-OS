/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * Host test of beacon_growfs' decision logic against real super blocks.
 * Build: g++ -I../../../../../../bin growfs_math_test.cpp -o growfs_math_test
 * Usage: growfs_math_test <bfs image file> <offset> <partition size>
 *            <device size> <follows 0|1> [<partition offset>]
 *        (the partition offset defaults to the file offset)
 * Prints the decision; the shell test checks it.
 */
#include <stdio.h>
#include <stdlib.h>

#include "beacon_growfs_math.h"

using namespace beacon_growfs;

int
main(int argc, char** argv)
{
	if (argc != 6 && argc != 7) {
		fprintf(stderr, "usage: %s <image> <offset> <size> <device size> "
			"<follows>\n", argv[0]);
		return 2;
	}
	FILE* file = fopen(argv[1], "rb");
	if (file == NULL)
		return 2;
	uint8_t data[1024];
	if (fseek(file, atoll(argv[2]), SEEK_SET) != 0
		|| fread(data, 1, sizeof(data), file) != sizeof(data))
		return 2;
	fclose(file);

	bfs_layout layout = parse_bfs_super_block(data);
	partition_facts facts;
	facts.offset = atoll(argc == 7 ? argv[6] : argv[2]);
	facts.size = atoll(argv[3]);
	facts.device_size = atoll(argv[4]);
	facts.content_size = layout.num_blocks * layout.block_size;
	facts.partition_follows = atoi(argv[5]) != 0;

	decision result = decide(facts, layout);
	printf("%s new_size=%lld target=%lld max=%lld\n", action_name(result.what),
		(long long)result.new_size, (long long)result.target_size,
		(long long)bfs_max_size(layout));
	return 0;
}
