/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * linlon_test: userland check of /dev/video/linlon/1 (SpacemiT K1 Linlon
 * v52_v76 VPU, driver linlon_k1). Runs over SSH.
 *
 *   linlon_test info        open (brings the VPU up), print LINLON_GET_INFO,
 *                           close (VPU back into reset); exit 0 when the
 *                           hardware id is v52_v76 and the core reset passed
 *   linlon_test reopen <n>  open/close n times (power-cycle path)
 *   linlon_test start [codec] [n]
 *                           open a stream n times (default 1): load the
 *                           firmware, start it, wait for its answers,
 *                           print the stream info, close
 *   linlon_test decode <file> [options]
 *                           decode a raw H.264/HEVC Annex-B stream or a
 *                           VP9/VP8 IVF file; options:
 *       --codec h264|hevc|vp9|vp8   (default: from the file extension)
 *       --frames <n>        stop after n pictures
 *       --compare <file>    ffmpeg framecrc output to check every picture
 *                           against (ffmpeg -i clip -pix_fmt nv12
 *                           -f framecrc clip.framecrc); exit 0 when all match
 *       --crc               print one line per picture (size, adler32)
 *       --yuv <file>        write the pictures (cropped, packed)
 *       --i420              copy out as I420 instead of NV12
 *       --planes            use STREAM_GET_FRAME_PLANES
 *       --chunk <KiB>       Annex-B feed size (default 64)
 *       --seek-at <n>       after n pictures FLUSH and restart from the
 *                           file start (the frame checks start over)
 *       --nc                non-cacheable frame buffers
 *       --no-reorder        firmware output in decode order
 *       --trace             syslog every firmware message
 *       --queue <n>         queue_frames (default 4)
 */


#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <OS.h>

#include "linlon_ioctl.h"


static const char* kStates[] = { "off", "ready", "failed" };
static const char* kPhases[] = { "idle", "open", "seq", "ready", "?", "end",
	"failed" };
static const char* kCodecs[] = { "?", "h264", "hevc", "vp9", "vp8", "mpeg2",
	"mpeg4", "jpeg" };


static void
print_codecs(const char* label, uint32 mask)
{
	printf("%-18s", label);
	for (int i = 1; i < 8; i++) {
		if (mask & (1u << i))
			printf(" %s", kCodecs[i]);
	}
	printf("%s\n", mask == 0 ? " (none)" : "");
}


static int
do_info()
{
	int fd = open(LINLON_DEVICE_PATH, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", LINLON_DEVICE_PATH, strerror(errno));
		return 2;
	}
	linlon_info info;
	memset(&info, 0, sizeof(info));
	if (ioctl(fd, LINLON_GET_INFO, &info, sizeof(info)) != 0) {
		fprintf(stderr, "LINLON_GET_INFO: %s\n", strerror(errno));
		close(fd);
		return 2;
	}
	close(fd);

	printf("ioctl version     %u (min %u), features %#x\n", info.version,
		info.min_version, info.features);
	printf("state             %s, bring-up: %s\n",
		info.state < 3 ? kStates[info.state] : "?",
		strerror(info.bringup_status));
	printf("hardware id       %#010x: product %#x revision %u patch %u%s\n",
		info.hw_id_raw, info.product, info.revision, info.patch,
		(info.product == 0x5662 || info.product == 0x5663)
			? " (Linlon v52_v76)" : "");
	printf("cores/lsids       %u / %u, corelsid %#x\n", info.ncores,
		info.nlsid, info.corelsid);
	printf("fuse/config/prot  %#x / %#x / %#x\n", info.fuse, info.config,
		info.protctrl);
	printf("clock             %u kHz\n", info.clock_khz);
	printf("APMU              pwr_status %#x vpu_pwr_ctrl %#x vpu_clk_res "
		"%#x\n", info.apmu_pwr_status, info.apmu_vpu_pwr_ctrl,
		info.apmu_vpu_clk_res);
	printf("core reset        %u us\n", info.reset_usecs);
	printf("open count        %u\n", info.open_count);
	printf("firmware dir      %s\n", info.firmware_dir);
	print_codecs("firmware decode", info.codecs_decode);
	print_codecs("firmware encode", info.codecs_encode);

	bool ok = info.bringup_status == 0
		&& (info.product == 0x5662 || info.product == 0x5663);
	printf("RESULT            %s\n", ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}


static int
do_reopen(int count)
{
	bigtime_t start = system_time();
	for (int i = 0; i < count; i++) {
		int fd = open(LINLON_DEVICE_PATH, O_RDWR);
		if (fd < 0) {
			fprintf(stderr, "open #%d: %s\n", i, strerror(errno));
			return 2;
		}
		linlon_info info;
		memset(&info, 0, sizeof(info));
		ioctl(fd, LINLON_GET_INFO, &info, sizeof(info));
		close(fd);
		if (info.bringup_status != 0) {
			fprintf(stderr, "open #%d: bring-up %s\n", i,
				strerror(info.bringup_status));
			return 1;
		}
	}
	printf("%d open/close cycles OK, %.1f ms each\n", count,
		(system_time() - start) / 1000.0 / count);
	return 0;
}


// #pragma mark - streams


static uint32
codec_from_name(const char* name)
{
	if (strcmp(name, "h264") == 0)
		return LINLON_CODEC_H264;
	if (strcmp(name, "hevc") == 0 || strcmp(name, "h265") == 0)
		return LINLON_CODEC_HEVC;
	if (strcmp(name, "vp9") == 0)
		return LINLON_CODEC_VP9;
	if (strcmp(name, "vp8") == 0)
		return LINLON_CODEC_VP8;
	return 0;
}


static uint32
codec_from_path(const char* path)
{
	const char* dot = strrchr(path, '.');
	if (dot == NULL)
		return LINLON_CODEC_H264;
	dot++;
	if (strcasecmp(dot, "hevc") == 0 || strcasecmp(dot, "h265") == 0
		|| strcasecmp(dot, "265") == 0) {
		return LINLON_CODEC_HEVC;
	}
	if (strcasecmp(dot, "ivf") == 0)
		return LINLON_CODEC_VP9;
	return LINLON_CODEC_H264;
}


static void
print_stream_info(int fd)
{
	linlon_stream_info info;
	memset(&info, 0, sizeof(info));
	if (ioctl(fd, LINLON_STREAM_INFO, &info, sizeof(info)) != 0) {
		printf("STREAM_INFO: %s\n", strerror(errno));
		return;
	}
	printf("stream            phase %s, error %s, protocol %u.%u\n",
		info.phase < 7 ? kPhases[info.phase] : "?",
		strerror(info.last_error), info.protocol >> 8, info.protocol & 0xff);
	if (info.fw_error_code != 0 || info.fw_message[0] != '\0') {
		printf("firmware says     code %u: %.128s\n", info.fw_error_code,
			info.fw_message);
	}
	printf("frames            alloc %ux%u stride %u, display %ux%u, %u-bit, "
		"min %u, allocated %u\n", info.alloc_width, info.alloc_height,
		info.stride, info.display_width, info.display_height, info.bitdepth,
		info.buffers_min, info.fb_count);
	printf("counts            decoded %u fetched %u dropped %u errors %u "
		"queued %u\n", info.frames_decoded, info.frames_fetched,
		info.frames_dropped, info.frame_errors, info.queued);
	printf("input             ring %u free %u, at fw %u slots; frames at fw "
		"%u; fed %llu consumed %llu\n", info.ring_size, info.ring_free,
		info.slots_at_fw, info.frames_at_fw,
		(unsigned long long)info.bytes_fed,
		(unsigned long long)info.bytes_consumed);
	printf("firmware          messages %u rpc %u (%u pages), pool %u pages, "
		"irqs %u polls %u switch-ins %u idles %u\n", info.messages,
		info.rpc_calls, info.rpc_pages, info.pool_pages, info.irqs,
		info.polls, info.switch_ins, info.idles);
	printf("times             open %lld us, first frame %lld us, copy %lld us "
		"(cache %lld us)\n", (long long)info.open_usecs,
		(long long)info.first_frame_usecs, (long long)info.copy_usecs,
		(long long)info.flush_usecs);
}


static int
open_stream(uint32 codec, uint32 flags, uint32 queue)
{
	int fd = open(LINLON_DEVICE_PATH, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", LINLON_DEVICE_PATH, strerror(errno));
		return -1;
	}
	linlon_stream_open params;
	memset(&params, 0, sizeof(params));
	params.version = LINLON_IOCTL_VERSION;
	params.codec = codec;
	params.queue_frames = queue;
	params.flags = flags;
	bigtime_t start = system_time();
	if (ioctl(fd, LINLON_STREAM_OPEN, &params, sizeof(params)) != 0) {
		fprintf(stderr, "STREAM_OPEN (%s): %s after %lld us (see syslog: "
			"grep linlon_k1 /var/log/syslog)\n", kCodecs[codec & 7],
			strerror(errno), (long long)(system_time() - start));
		close(fd);
		return -1;
	}
	return fd;
}


static int
do_start(uint32 codec, int count)
{
	for (int i = 0; i < count; i++) {
		int fd = open_stream(codec, 0, 2);
		if (fd < 0)
			return 1;
		if (i == 0 || i == count - 1)
			print_stream_info(fd);
		ioctl(fd, LINLON_STREAM_CLOSE, NULL, 0);
		close(fd);
	}
	printf("RESULT            PASS (%d stream start%s)\n", count,
		count == 1 ? "" : "s");
	return 0;
}


// ffmpeg's framecrc muxer: av_adler32_update(0, data, size). Both start
// values are computed so a file made either way compares.
static uint32
adler32(uint32 adler, const uint8* data, size_t size)
{
	uint32 a = adler & 0xffff;
	uint32 b = adler >> 16;
	while (size > 0) {
		size_t n = size < 5552 ? size : 5552;
		size -= n;
		while (n-- > 0) {
			a += *data++;
			b += a;
		}
		a %= 65521;
		b %= 65521;
	}
	return (b << 16) | a;
}


struct crc_line {
	uint32	size;
	uint32	crc;
};


static int
read_framecrc(const char* path, crc_line** _lines)
{
	FILE* file = fopen(path, "r");
	if (file == NULL) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return -1;
	}
	int count = 0;
	int capacity = 1024;
	crc_line* lines = (crc_line*)malloc(capacity * sizeof(crc_line));
	char text[512];
	while (fgets(text, sizeof(text), file) != NULL) {
		if (text[0] == '#')
			continue;
		// "0,          0,          0,        1,  3110400, 0x1234abcd"
		char* crc = strstr(text, "0x");
		if (crc == NULL)
			continue;
		char* comma = crc;
		while (comma > text && comma[-1] != ',')
			comma--;
		char* sizeEnd = comma - 1;
		char* sizeStart = sizeEnd;
		while (sizeStart > text && sizeStart[-1] != ',')
			sizeStart--;
		if (count == capacity) {
			capacity *= 2;
			lines = (crc_line*)realloc(lines, capacity * sizeof(crc_line));
		}
		lines[count].size = strtoul(sizeStart, NULL, 10);
		lines[count].crc = strtoul(crc, NULL, 16);
		count++;
	}
	fclose(file);
	*_lines = lines;
	return count;
}


struct ivf_reader {
	const uint8*	data;
	size_t			size;
	size_t			pos;
};


static bool
ivf_next(ivf_reader& r, const uint8** frame, uint32* frameSize, int64* pts)
{
	if (r.pos == 0) {
		if (r.size < 32 || memcmp(r.data, "DKIF", 4) != 0)
			return false;
		uint16 headerSize = r.data[6] | (r.data[7] << 8);
		r.pos = headerSize;
	}
	if (r.pos + 12 > r.size)
		return false;
	const uint8* p = r.data + r.pos;
	uint32 size = p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32)p[3] << 24);
	int64 timestamp = 0;
	for (int i = 7; i >= 0; i--)
		timestamp = (timestamp << 8) | p[4 + i];
	if (r.pos + 12 + size > r.size)
		return false;
	*frame = p + 12;
	*frameSize = size;
	*pts = timestamp;
	r.pos += 12 + size;
	return true;
}


static int
do_decode(int argc, char** argv)
{
	const char* path = argv[0];
	uint32 codec = codec_from_path(path);
	int maxFrames = 0;
	const char* comparePath = NULL;
	const char* yuvPath = NULL;
	bool printCrc = false;
	bool i420 = false;
	bool usePlanes = false;
	uint32 chunk = 64 * 1024;
	int seekAt = 0;
	uint32 flags = 0;
	uint32 queue = 4;
	for (int i = 1; i < argc; i++) {
		const char* arg = argv[i];
		bool hasValue = i + 1 < argc;
		if (strcmp(arg, "--codec") == 0 && hasValue)
			codec = codec_from_name(argv[++i]);
		else if (strcmp(arg, "--frames") == 0 && hasValue)
			maxFrames = atoi(argv[++i]);
		else if (strcmp(arg, "--compare") == 0 && hasValue)
			comparePath = argv[++i];
		else if (strcmp(arg, "--yuv") == 0 && hasValue)
			yuvPath = argv[++i];
		else if (strcmp(arg, "--crc") == 0)
			printCrc = true;
		else if (strcmp(arg, "--i420") == 0)
			i420 = true;
		else if (strcmp(arg, "--planes") == 0)
			usePlanes = true;
		else if (strcmp(arg, "--chunk") == 0 && hasValue)
			chunk = atoi(argv[++i]) * 1024;
		else if (strcmp(arg, "--seek-at") == 0 && hasValue)
			seekAt = atoi(argv[++i]);
		else if (strcmp(arg, "--nc") == 0)
			flags |= LINLON_OPEN_NC_FRAMES;
		else if (strcmp(arg, "--no-reorder") == 0)
			flags |= LINLON_OPEN_NO_REORDER;
		else if (strcmp(arg, "--trace") == 0)
			flags |= LINLON_OPEN_TRACE;
		else if (strcmp(arg, "--queue") == 0 && hasValue)
			queue = atoi(argv[++i]);
		else {
			fprintf(stderr, "unknown option %s\n", arg);
			return 2;
		}
	}
	if (codec == 0 || chunk == 0) {
		fprintf(stderr, "bad --codec or --chunk\n");
		return 2;
	}
	bool ivf = codec == LINLON_CODEC_VP9 || codec == LINLON_CODEC_VP8;

	FILE* file = fopen(path, "rb");
	if (file == NULL) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return 2;
	}
	fseek(file, 0, SEEK_END);
	size_t size = ftell(file);
	fseek(file, 0, SEEK_SET);
	uint8* data = (uint8*)malloc(size);
	if (data == NULL || fread(data, 1, size, file) != size) {
		fprintf(stderr, "%s: read failed\n", path);
		return 2;
	}
	fclose(file);

	crc_line* expected = NULL;
	int expectedCount = 0;
	if (comparePath != NULL) {
		expectedCount = read_framecrc(comparePath, &expected);
		if (expectedCount <= 0) {
			fprintf(stderr, "%s: no framecrc lines\n", comparePath);
			return 2;
		}
	}
	FILE* yuv = NULL;
	if (yuvPath != NULL) {
		yuv = fopen(yuvPath, "wb");
		if (yuv == NULL) {
			fprintf(stderr, "%s: %s\n", yuvPath, strerror(errno));
			return 2;
		}
	}

	int fd = open_stream(codec, flags, queue);
	if (fd < 0)
		return 1;

	size_t frameBufferSize = 4096 * 2304 * 3 / 2;
	uint8* picture = (uint8*)malloc(frameBufferSize);
	bigtime_t start = system_time();
	bigtime_t lastProgress = start;
	size_t pos = 0;
	ivf_reader ivfReader = { data, size, 0 };
	const uint8* pendingFrame = NULL;
	uint32 pendingSize = 0;
	int64 pendingPts = 0;
	bool eosSent = false;
	int frames = 0;			// since the start (or the seek)
	int totalFrames = 0;
	int mismatches = 0;
	int matchedInit0 = 0;
	int matchedInit1 = 0;
	bool seeked = false;
	int result = 0;
	int64 feedIndex = 0;

	while (true) {
		// feed until the driver has no free slot
		while (!eosSent) {
			linlon_stream_feed feed;
			memset(&feed, 0, sizeof(feed));
			if (ivf) {
				if (pendingFrame == NULL
					&& !ivf_next(ivfReader, &pendingFrame, &pendingSize,
						&pendingPts)) {
					pendingFrame = NULL;
				}
				if (pendingFrame == NULL) {
					feed.flags = LINLON_FEED_EOS;
				} else {
					feed.data = pendingFrame;
					feed.size = pendingSize;
					feed.flags = LINLON_FEED_PTS | LINLON_FEED_END_OF_FRAME;
					feed.pts = pendingPts;
				}
			} else {
				if (pos == size) {
					feed.flags = LINLON_FEED_EOS;
				} else {
					feed.data = data + pos;
					feed.size = size - pos < chunk ? size - pos : chunk;
					feed.flags = LINLON_FEED_PTS;
					feed.pts = feedIndex;
				}
			}
			if (ioctl(fd, LINLON_STREAM_FEED, &feed, sizeof(feed)) != 0) {
				fprintf(stderr, "STREAM_FEED: %s\n", strerror(errno));
				result = 1;
				goto out;
			}
			if (feed.size == 0) {
				eosSent = true;
				break;
			}
			if (feed.accepted == 0)
				break;
			lastProgress = system_time();
			if (ivf) {
				if (feed.accepted == pendingSize)
					pendingFrame = NULL;
				else {
					pendingFrame += feed.accepted;
					pendingSize -= feed.accepted;
				}
			} else {
				pos += feed.accepted;
				feedIndex++;
			}
		}

		linlon_stream_decode decode;
		memset(&decode, 0, sizeof(decode));
		decode.timeout_us = 200000;
		if (ioctl(fd, LINLON_STREAM_DECODE, &decode, sizeof(decode)) != 0) {
			fprintf(stderr, "STREAM_DECODE: %s\n", strerror(errno));
			result = 1;
			goto out;
		}

		while (true) {
			status_t status;
			uint32 width, height, bytes, seq;
			int64 pts;
			uint32 outFlags;
			if (usePlanes) {
				linlon_stream_frame_planes planes;
				memset(&planes, 0, sizeof(planes));
				planes.version = LINLON_IOCTL_VERSION;
				planes.format = i420 ? LINLON_FMT_I420 : LINLON_FMT_NV12;
				planes.max_width = 4096;
				planes.max_height = 2304;
				// packed layout like GET_FRAME, sized for the largest picture
				// first; fixed up below once the size is known
				planes.plane[0] = picture;
				planes.stride[0] = 4096;
				planes.plane[1] = picture + 4096 * 2304;
				planes.stride[1] = i420 ? 2048 : 4096;
				planes.plane[2] = picture + 4096 * 2304 + 2048 * 1152;
				planes.stride[2] = 2048;
				status = ioctl(fd, LINLON_STREAM_GET_FRAME_PLANES, &planes,
					sizeof(planes)) == 0 ? B_OK : errno;
				width = planes.width;
				height = planes.height;
				seq = planes.sequence;
				pts = planes.pts;
				outFlags = planes.out_flags;
				if (status == B_OK) {
					// repack to the GET_FRAME layout for the checksum
					uint32 cw = (width + 1) / 2;
					uint32 ch = (height + 1) / 2;
					uint8* packed = (uint8*)malloc(width * height + 2 * cw
						* ch);
					for (uint32 y = 0; y < height; y++)
						memcpy(packed + y * width, picture + y * 4096, width);
					uint8* c = packed + width * height;
					if (!i420) {
						for (uint32 y = 0; y < ch; y++) {
							memcpy(c + y * 2 * cw, picture + 4096 * 2304
								+ y * 4096, 2 * cw);
						}
					} else {
						for (uint32 y = 0; y < ch; y++) {
							memcpy(c + y * cw, picture + 4096 * 2304
								+ y * 2048, cw);
							memcpy(c + cw * ch + y * cw, picture + 4096 * 2304
								+ 2048 * 1152 + y * 2048, cw);
						}
					}
					bytes = width * height + 2 * cw * ch;
					memcpy(picture, packed, bytes);
					free(packed);
				} else
					bytes = 0;
			} else {
				linlon_stream_frame frame;
				memset(&frame, 0, sizeof(frame));
				frame.format = i420 ? LINLON_FMT_I420 : LINLON_FMT_NV12;
				frame.size = frameBufferSize;
				frame.buffer = picture;
				status = ioctl(fd, LINLON_STREAM_GET_FRAME, &frame,
					sizeof(frame)) == 0 ? B_OK : errno;
				width = frame.width;
				height = frame.height;
				bytes = frame.bytes;
				seq = frame.sequence;
				pts = frame.pts;
				outFlags = frame.out_flags;
			}
			if (status == B_WOULD_BLOCK)
				break;
			if (status != B_OK) {
				fprintf(stderr, "GET_FRAME: %s\n", strerror(status));
				result = 1;
				goto out;
			}
			lastProgress = system_time();
			uint32 crc0 = adler32(0, picture, bytes);
			uint32 crc1 = adler32(1, picture, bytes);
			if (printCrc) {
				printf("frame %5d seq %5u %ux%u %8u bytes 0x%08x%s pts %lld%s\n",
					frames, seq, width, height, bytes, crc0,
					(outFlags & LINLON_FRAME_ERROR) ? " ERROR" : "",
					(long long)pts,
					(outFlags & LINLON_FRAME_HAS_PTS) ? "" : " (none)");
			}
			if (yuv != NULL)
				fwrite(picture, 1, bytes, yuv);
			if (expected != NULL) {
				if (frames >= expectedCount) {
					if (mismatches++ < 10)
						printf("frame %d: beyond the %d reference frames\n",
							frames, expectedCount);
				} else if (expected[frames].crc == crc0
					&& expected[frames].size == bytes) {
					matchedInit0++;
				} else if (expected[frames].crc == crc1
					&& expected[frames].size == bytes) {
					matchedInit1++;
				} else if (mismatches++ < 10) {
					printf("frame %d: got %u bytes 0x%08x, want %u bytes "
						"0x%08x\n", frames, bytes, crc0,
						expected[frames].size, expected[frames].crc);
				}
			}
			frames++;
			totalFrames++;
			if (maxFrames > 0 && totalFrames >= maxFrames)
				goto done;
			if (seekAt > 0 && !seeked && frames == seekAt) {
				printf("seek: FLUSH after %d pictures, restarting at byte 0\n",
					frames);
				if (ioctl(fd, LINLON_STREAM_FLUSH, NULL, 0) != 0) {
					fprintf(stderr, "STREAM_FLUSH: %s\n", strerror(errno));
					result = 1;
					goto out;
				}
				seeked = true;
				frames = 0;
				pos = 0;
				ivfReader.pos = 0;
				pendingFrame = NULL;
				eosSent = false;
				break;
			}
		}

		if ((decode.status_flags & LINLON_SF_SEQ_CHANGED) != 0) {
			printf("sequence changed: stopping (STREAM_OPEN again needed)\n");
			break;
		}
		if ((decode.status_flags & LINLON_SF_END) != 0) {
			// the EOS flag comes on the last picture, which the loop above
			// has taken already
			break;
		}
		if (system_time() - lastProgress > 5000000) {
			fprintf(stderr, "no progress for 5 s: stalled\n");
			result = 1;
			goto out;
		}
	}

done:
	{
		bigtime_t elapsed = system_time() - start;
		printf("decoded %d pictures in %.2f s: %.1f fps\n", totalFrames,
			elapsed / 1000000.0, totalFrames * 1000000.0 / elapsed);
	}
	if (expected != NULL) {
		bool complete = maxFrames > 0 || frames == expectedCount;
		printf("compare           %d/%d match (%d with adler start 0, %d "
			"with 1), %d mismatches%s\n", matchedInit0 + matchedInit1,
			frames, matchedInit0, matchedInit1, mismatches,
			complete ? "" : ", picture count differs from the reference");
		if (mismatches != 0 || !complete)
			result = 1;
	}

out:
	print_stream_info(fd);
	ioctl(fd, LINLON_STREAM_CLOSE, NULL, 0);
	close(fd);
	if (yuv != NULL)
		fclose(yuv);
	printf("RESULT            %s\n", result == 0 ? "PASS" : "FAIL");
	return result;
}


int
main(int argc, char** argv)
{
	if (argc >= 2 && strcmp(argv[1], "info") == 0)
		return do_info();
	if (argc >= 2 && strcmp(argv[1], "reopen") == 0)
		return do_reopen(argc >= 3 ? atoi(argv[2]) : 10);
	if (argc >= 2 && strcmp(argv[1], "start") == 0) {
		uint32 codec = argc >= 3 ? codec_from_name(argv[2]) : LINLON_CODEC_H264;
		if (codec == 0) {
			fprintf(stderr, "unknown codec %s\n", argv[2]);
			return 2;
		}
		return do_start(codec, argc >= 4 ? atoi(argv[3]) : 1);
	}
	if (argc >= 3 && strcmp(argv[1], "decode") == 0)
		return do_decode(argc - 2, argv + 2);
	fprintf(stderr, "usage: linlon_test info | reopen [n] | start [codec] [n] "
		"| decode <file> [options]\n(see the comment at the top of "
		"linlon_test.cpp)\n");
	return 2;
}
