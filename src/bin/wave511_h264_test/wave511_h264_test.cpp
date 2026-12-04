/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * wave511_h264_test: hardware H.264 decode proof for the JH7110 Wave511.
 *
 * Reads an MP4 with one avc1 video track, turns the track into an
 * Annex-B stream (SPS and PPS from avcC, then every sample with its NAL
 * length prefixes replaced by start codes), hands it to
 * /dev/video/wave511/<n> with the WAVE511_DECODE_TEST ioctl, prints the
 * result, and writes the first displayed luma plane as a PGM.
 *
 *   wave511_h264_test [clip.mp4] [frame0.pgm]
 *   wave511_h264_test --stream [--frames N] [--nv12] [--ref-yuv ref.yuv]
 *       [--yuv-out frame0.yuv] [--planes] [--one-fence] [--plain-copy]
 *       [clip.mp4]
 *
 * --stream uses the version-6 streaming API (WAVE511_STREAM_*): feeds the
 * stream in 64 KiB chunks, pulls frames as they come, writes the first
 * frame as raw I420, compares Y and chroma with an ffmpeg raw yuv420p
 * file (ffmpeg -i clip.mp4 -frames:v N -f rawvideo -pix_fmt yuv420p
 * ref.yuv) and prints frames/s including the copy-out.
 *
 * --planes (version 7) fetches with WAVE511_STREAM_GET_FRAME_PLANES into
 * three separately allocated planes with padded strides (the shape of an
 * AVFrame), and prints the Flush64 and copy time per frame. --one-fence
 * and --plain-copy set the WAVE511_OPEN_* test switches.
 *
 * Defaults: /boot/home/h264.mp4 and /boot/home/wave511-frame0.pgm.
 *
 * Build with -DWAVE511_HOST_TEST on a Linux host to only write the
 * Annex-B stream (for comparison with ffmpeg's h264_mp4toannexb).
 *
 * This file contains no third-party code.
 */


#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <vector>

#ifndef WAVE511_HOST_TEST
#	include <OS.h>
#	include "wave511_ioctl.h"
#endif


// Software (ffmpeg) decode of the nf-vid clip: 320x180, 40 frames,
// 53095 bytes, sha256 caa37859...c4577ee. FNV-1a 32 over frame 0 luma.
static const uint32_t kRefClipSize = 53095;
static const uint32_t kRefFrame0Fnv = 0xa6980bb5;


struct box {
	size_t	start;		// first byte of the box header
	size_t	body;		// first byte after the header
	size_t	end;
	char	type[5];
};


#ifndef WAVE511_HOST_TEST
static uint32_t
fnv1a(const uint8_t* p, size_t n)
{
	uint32_t hash = 0x811c9dc5u;
	for (size_t i = 0; i < n; i++)
		hash = (hash ^ p[i]) * 0x01000193u;
	return hash;
}
#endif


static uint32_t
be32(const uint8_t* p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
		| ((uint32_t)p[2] << 8) | p[3];
}


static uint16_t
be16(const uint8_t* p)
{
	return (uint16_t)((p[0] << 8) | p[1]);
}


// Finds the first child of `type` in [from, to). Returns false if absent
// or malformed.
static bool
find_box(const std::vector<uint8_t>& d, size_t from, size_t to,
	const char* type, box& out)
{
	size_t o = from;
	while (o + 8 <= to) {
		uint64_t size = be32(&d[o]);
		size_t header = 8;
		if (size == 1) {
			if (o + 16 > to)
				return false;
			size = ((uint64_t)be32(&d[o + 8]) << 32) | be32(&d[o + 12]);
			header = 16;
		} else if (size == 0)
			size = to - o;
		if (size < header || size > to - o)
			return false;
		if (memcmp(&d[o + 4], type, 4) == 0) {
			out.start = o;
			out.body = o + header;
			out.end = o + (size_t)size;
			memcpy(out.type, type, 4);
			out.type[4] = '\0';
			return true;
		}
		o += (size_t)size;
	}
	return false;
}


static bool
find_path(const std::vector<uint8_t>& d, const box& parent,
	const char* const* path, box& out)
{
	box cur = parent;
	for (; *path != NULL; path++) {
		box next;
		if (!find_box(d, cur.body, cur.end, *path, next))
			return false;
		cur = next;
	}
	out = cur;
	return true;
}


struct track {
	uint32_t				width;
	uint32_t				height;
	uint32_t				lengthSize;
	std::vector<std::vector<uint8_t> >	sps;
	std::vector<std::vector<uint8_t> >	pps;
	std::vector<uint64_t>	offsets;	// per sample
	std::vector<uint32_t>	sizes;
};


static bool
parse_avc_track(const std::vector<uint8_t>& d, const box& trak, track& t)
{
	static const char* const kStbl[] = { "mdia", "minf", "stbl", NULL };
	box stbl;
	if (!find_path(d, trak, kStbl, stbl))
		return false;

	box stsd;
	if (!find_box(d, stbl.body, stbl.end, "stsd", stsd)
		|| stsd.body + 8 > stsd.end)
		return false;
	box avc1;
	if (!find_box(d, stsd.body + 8, stsd.end, "avc1", avc1)
		|| avc1.body + 78 > avc1.end)
		return false;
	t.width = be16(&d[avc1.body + 24]);
	t.height = be16(&d[avc1.body + 26]);

	box avcC;
	if (!find_box(d, avc1.body + 78, avc1.end, "avcC", avcC)
		|| avcC.body + 7 > avcC.end)
		return false;
	const uint8_t* p = &d[avcC.body];
	const uint8_t* e = &d[0] + avcC.end;
	t.lengthSize = (p[4] & 3) + 1;
	uint32_t count = p[5] & 0x1f;
	p += 6;
	for (uint32_t i = 0; i < count; i++) {
		if (p + 2 > e || p + 2 + be16(p) > e)
			return false;
		t.sps.push_back(std::vector<uint8_t>(p + 2, p + 2 + be16(p)));
		p += 2 + be16(p);
	}
	if (p + 1 > e)
		return false;
	count = *p++;
	for (uint32_t i = 0; i < count; i++) {
		if (p + 2 > e || p + 2 + be16(p) > e)
			return false;
		t.pps.push_back(std::vector<uint8_t>(p + 2, p + 2 + be16(p)));
		p += 2 + be16(p);
	}

	box stsz, stsc, stco;
	if (!find_box(d, stbl.body, stbl.end, "stsz", stsz)
		|| !find_box(d, stbl.body, stbl.end, "stsc", stsc))
		return false;
	bool co64 = false;
	if (!find_box(d, stbl.body, stbl.end, "stco", stco)) {
		if (!find_box(d, stbl.body, stbl.end, "co64", stco))
			return false;
		co64 = true;
	}

	// stsz
	if (stsz.body + 12 > stsz.end)
		return false;
	uint32_t fixed = be32(&d[stsz.body + 4]);
	uint32_t samples = be32(&d[stsz.body + 8]);
	if (fixed == 0 && stsz.body + 12 + (size_t)samples * 4 > stsz.end)
		return false;
	for (uint32_t i = 0; i < samples; i++)
		t.sizes.push_back(fixed != 0 ? fixed : be32(&d[stsz.body + 12 + i * 4]));

	// chunk offsets
	if (stco.body + 8 > stco.end)
		return false;
	uint32_t chunks = be32(&d[stco.body + 4]);
	size_t entry = co64 ? 8 : 4;
	if (stco.body + 8 + (size_t)chunks * entry > stco.end)
		return false;
	std::vector<uint64_t> chunkOffset(chunks);
	for (uint32_t i = 0; i < chunks; i++) {
		const uint8_t* q = &d[stco.body + 8 + i * entry];
		chunkOffset[i] = co64 ? (((uint64_t)be32(q) << 32) | be32(q + 4))
			: be32(q);
	}

	// stsc: runs of chunks with the same samples-per-chunk
	if (stsc.body + 8 > stsc.end)
		return false;
	uint32_t runs = be32(&d[stsc.body + 4]);
	if (stsc.body + 8 + (size_t)runs * 12 > stsc.end || runs == 0)
		return false;
	uint32_t sample = 0;
	for (uint32_t r = 0; r < runs && sample < samples; r++) {
		const uint8_t* q = &d[stsc.body + 8 + r * 12];
		uint32_t first = be32(q);
		uint32_t perChunk = be32(q + 4);
		uint32_t last = r + 1 < runs ? be32(q + 12) - 1 : chunks;
		if (first == 0 || last > chunks)
			return false;
		for (uint32_t c = first; c <= last && sample < samples; c++) {
			uint64_t o = chunkOffset[c - 1];
			for (uint32_t k = 0; k < perChunk && sample < samples; k++) {
				t.offsets.push_back(o);
				o += t.sizes[sample++];
			}
		}
	}
	return t.offsets.size() == t.sizes.size() && !t.sizes.empty();
}


static void
append_nal(std::vector<uint8_t>& out, const uint8_t* nal, size_t size)
{
	static const uint8_t kStart[4] = { 0, 0, 0, 1 };
	out.insert(out.end(), kStart, kStart + 4);
	out.insert(out.end(), nal, nal + size);
}


static bool
to_annexb(const std::vector<uint8_t>& d, const track& t,
	std::vector<uint8_t>& out)
{
	for (size_t i = 0; i < t.sps.size(); i++)
		append_nal(out, t.sps[i].data(), t.sps[i].size());
	for (size_t i = 0; i < t.pps.size(); i++)
		append_nal(out, t.pps[i].data(), t.pps[i].size());

	for (size_t s = 0; s < t.sizes.size(); s++) {
		uint64_t o = t.offsets[s];
		uint64_t end = o + t.sizes[s];
		if (end > d.size())
			return false;
		while (o + t.lengthSize <= end) {
			uint32_t n = 0;
			for (uint32_t k = 0; k < t.lengthSize; k++)
				n = (n << 8) | d[o + k];
			o += t.lengthSize;
			if (n == 0 || o + n > end)
				return false;
			append_nal(out, &d[o], n);
			o += n;
		}
	}
	return true;
}


static bool
read_file(const char* path, std::vector<uint8_t>& d)
{
	FILE* f = fopen(path, "rb");
	if (f == NULL)
		return false;
	uint8_t buf[65536];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		d.insert(d.end(), buf, buf + n);
	fclose(f);
	return true;
}


#ifndef WAVE511_HOST_TEST
struct stream_opts {
	uint32_t	maxFrames;		// 0 = all
	bool		nv12;
	const char*	refYuv;
	const char*	yuvOut;
	bool		planes;			// version 7 GET_FRAME_PLANES
	uint32_t	openFlags;		// WAVE511_OPEN_*
};


// Plane layout used with --planes: strides padded to 64 bytes plus one
// odd 32 (not the picture width) so the driver's stride handling is
// exercised, like an AVFrame from ff_get_buffer.
static uint32_t
padded_stride(uint32_t rowBytes)
{
	return ((rowBytes + 63) & ~63u) + 32;
}


// I420 plane checksums of one tightly packed frame.
static void
plane_sums(const uint8_t* f, uint32_t w, uint32_t h, uint32_t sums[3])
{
	size_t y = (size_t)w * h;
	size_t c = (size_t)((w + 1) / 2) * ((h + 1) / 2);
	sums[0] = fnv1a(f, y);
	sums[1] = fnv1a(f + y, c);
	sums[2] = fnv1a(f + y + c, c);
}


// NV12 -> I420 in place (through a scratch copy of the chroma).
static void
nv12_to_i420(uint8_t* f, uint32_t w, uint32_t h)
{
	size_t y = (size_t)w * h;
	size_t c = (size_t)((w + 1) / 2) * ((h + 1) / 2);
	std::vector<uint8_t> uv(f + y, f + y + 2 * c);
	for (size_t i = 0; i < c; i++) {
		f[y + i] = uv[2 * i];
		f[y + c + i] = uv[2 * i + 1];
	}
}


static int
run_stream(int fd, const std::vector<uint8_t>& stream, const stream_opts& o)
{
	wave511_stream_open op;
	memset(&op, 0, sizeof(op));
	op.version = WAVE511_IOCTL_VERSION;
	op.codec = WAVE511_CODEC_H264;
	op.flags = o.openFlags;
	if (ioctl(fd, WAVE511_STREAM_OPEN, &op, sizeof(op)) != 0) {
		fprintf(stderr, "STREAM_OPEN: %s\n", strerror(errno));
		return 3;
	}

	FILE* ref = NULL;
	if (o.refYuv != NULL) {
		ref = fopen(o.refYuv, "rb");
		if (ref == NULL) {
			fprintf(stderr, "cannot read %s: %s\n", o.refYuv,
				strerror(errno));
			return 1;
		}
	}

	const size_t kChunk = 64 * 1024;
	std::vector<uint8_t> frame((size_t)1920 * 1920 * 3 / 2);
	std::vector<uint8_t> refFrame;
	// --planes: separate planes, padded strides, sized for 1920x1920.
	const uint32_t kMaxDim = 1920;
	uint32_t pStride[3] = { padded_stride(kMaxDim),
		padded_stride(o.nv12 ? kMaxDim : kMaxDim / 2),
		padded_stride(kMaxDim / 2) };
	std::vector<uint8_t> pY((size_t)pStride[0] * kMaxDim);
	std::vector<uint8_t> pCb((size_t)pStride[1] * (kMaxDim / 2));
	std::vector<uint8_t> pCr((size_t)pStride[2] * (kMaxDim / 2));
	uint64_t flushUsSum = 0, copyUsSum = 0;
	size_t pos = 0;
	bool eosSent = false;
	uint32_t frames = 0, matched = 0, mismatched = 0, refFrames = 0;
	uint32_t width = 0, height = 0, idle = 0, feeds = 0, decodes = 0;
	int result = 0;
	bigtime_t start = system_time();
	bigtime_t firstFrame = 0;

	for (;;) {
		bool progress = false;
		bool ringFull = false;
		if (!eosSent) {
			size_t chunk = stream.size() - pos;
			if (chunk > kChunk)
				chunk = kChunk;
			wave511_stream_feed fe;
			memset(&fe, 0, sizeof(fe));
			fe.data = stream.data() + pos;
			fe.size = (uint32)chunk;
			fe.flags = pos + chunk == stream.size() ? WAVE511_FEED_EOS : 0;
			if (ioctl(fd, WAVE511_STREAM_FEED, &fe, sizeof(fe)) != 0) {
				fprintf(stderr, "STREAM_FEED at %zu: %s\n", pos,
					strerror(errno));
				result = 3;
				break;
			}
			feeds++;
			pos += fe.accepted;
			if (fe.accepted == chunk && (fe.flags & WAVE511_FEED_EOS) != 0)
				eosSent = true;
			if (fe.accepted != 0)
				progress = true;
			ringFull = fe.accepted < chunk;
		}

		wave511_stream_decode de;
		memset(&de, 0, sizeof(de));
		// Wait only when there is nothing better to do (ring full or
		// everything fed); otherwise look once and keep feeding.
		de.timeout_us = ringFull || eosSent ? 20000 : 0;
		if (ioctl(fd, WAVE511_STREAM_DECODE, &de, sizeof(de)) != 0) {
			fprintf(stderr, "STREAM_DECODE: %s\n", strerror(errno));
			result = 3;
			break;
		}
		decodes++;
		if (de.pictures != 0)
			progress = true;

		bool stop = false;
		for (;;) {
			wave511_stream_frame fr;
			memset(&fr, 0, sizeof(fr));
			int rc;
			if (o.planes) {
				wave511_stream_frame_planes fp;
				memset(&fp, 0, sizeof(fp));
				fp.version = WAVE511_IOCTL_VERSION;
				fp.format = o.nv12 ? WAVE511_FMT_NV12 : WAVE511_FMT_I420;
				fp.max_width = kMaxDim;
				fp.max_height = kMaxDim;
				fp.plane[0] = pY.data();
				fp.plane[1] = pCb.data();
				fp.plane[2] = o.nv12 ? NULL : pCr.data();
				memcpy(fp.stride, pStride, sizeof(pStride));
				rc = ioctl(fd, WAVE511_STREAM_GET_FRAME_PLANES, &fp,
					sizeof(fp));
				if (rc == 0) {
					fr.width = fp.width;
					fr.height = fp.height;
					fr.sequence = fp.sequence;
					fr.fb_index = fp.fb_index;
					fr.out_flags = fp.out_flags;
					fr.pts = fp.pts;
					fr.pic_type = fp.pic_type;
					uint32_t w = fp.width, h = fp.height;
					uint32_t cw = (w + 1) / 2, ch = (h + 1) / 2;
					// Pack into `frame` (the version-6 layout) for the
					// checks below; this copy is not timed by the driver.
					uint8_t* out = frame.data();
					for (uint32_t r = 0; r < h; r++)
						memcpy(out + (size_t)r * w,
							pY.data() + (size_t)r * pStride[0], w);
					out += (size_t)w * h;
					if (o.nv12) {
						for (uint32_t r = 0; r < ch; r++)
							memcpy(out + (size_t)r * 2 * cw,
								pCb.data() + (size_t)r * pStride[1], 2 * cw);
					} else {
						for (uint32_t r = 0; r < ch; r++)
							memcpy(out + (size_t)r * cw,
								pCb.data() + (size_t)r * pStride[1], cw);
						out += (size_t)cw * ch;
						for (uint32_t r = 0; r < ch; r++)
							memcpy(out + (size_t)r * cw,
								pCr.data() + (size_t)r * pStride[2], cw);
					}
					fr.bytes = (uint32_t)((size_t)w * h + 2 * (size_t)cw * ch);
					flushUsSum += fp.flush_us;
					copyUsSum += fp.copy_us;
				}
			} else {
				fr.format = o.nv12 ? WAVE511_FMT_NV12 : WAVE511_FMT_I420;
				fr.buffer = frame.data();
				fr.size = (uint32)frame.size();
				rc = ioctl(fd, WAVE511_STREAM_GET_FRAME, &fr, sizeof(fr));
			}
			if (rc != 0) {
				if (errno != B_WOULD_BLOCK) {
					fprintf(stderr, "STREAM_GET_FRAME%s: %s\n",
						o.planes ? "_PLANES" : "", strerror(errno));
					result = 3;
					stop = true;
				}
				break;
			}
			progress = true;
			if (frames == 0)
				firstFrame = system_time() - start;
			width = fr.width;
			height = fr.height;
			if (o.nv12)
				nv12_to_i420(frame.data(), fr.width, fr.height);
			size_t bytes = fr.bytes;
			uint32_t sums[3];
			plane_sums(frame.data(), fr.width, fr.height, sums);
			if (frames == 0) {
				printf("frame 0: %ux%u seq %u fb %u type %#x%s, fnv1a Y %#08x"
					" Cb %#08x Cr %#08x\n", fr.width, fr.height, fr.sequence,
					fr.fb_index, fr.pic_type,
					(fr.out_flags & WAVE511_FRAME_ERROR) != 0
						? " (decoder error)" : "", sums[0], sums[1], sums[2]);
				FILE* f = fopen(o.yuvOut, "wb");
				if (f != NULL) {
					fwrite(frame.data(), 1, bytes, f);
					fclose(f);
					printf("wrote %s (I420 %ux%u)\n", o.yuvOut, fr.width,
						fr.height);
				}
			}
			if (ref != NULL) {
				refFrame.resize(bytes);
				if (fread(refFrame.data(), 1, bytes, ref) == bytes) {
					refFrames++;
					uint32_t rsums[3];
					plane_sums(refFrame.data(), fr.width, fr.height, rsums);
					bool same = memcmp(rsums, sums, sizeof(sums)) == 0;
					if (same)
						matched++;
					else {
						if (mismatched < 4) {
							printf("frame %u MISMATCH: Y %#08x/%#08x Cb %#08x/"
								"%#08x Cr %#08x/%#08x (ours/ref)\n", frames,
								sums[0], rsums[0], sums[1], rsums[1], sums[2],
								rsums[2]);
						}
						mismatched++;
					}
					if (frames == 0) {
						printf("reference frame 0: Y %#08x Cb %#08x Cr %#08x:"
							" %s\n", rsums[0], rsums[1], rsums[2],
							same ? "MATCH" : "MISMATCH");
					}
				}
			}
			frames++;
			if (o.maxFrames != 0 && frames >= o.maxFrames) {
				stop = true;
				break;
			}
		}
		if (stop)
			break;
		if ((de.status_flags & WAVE511_SF_END) != 0 && de.frames_ready == 0)
			break;
		idle = progress ? 0 : idle + 1;
		if (idle > 200) {
			fprintf(stderr, "no progress (flags %#x, fed %zu of %zu)\n",
				de.status_flags, pos, stream.size());
			result = 3;
			break;
		}
	}
	bigtime_t elapsed = system_time() - start;
	if (ref != NULL)
		fclose(ref);

	wave511_stream_info info;
	memset(&info, 0, sizeof(info));
	if (ioctl(fd, WAVE511_STREAM_INFO, &info, sizeof(info)) == 0) {
		printf("stream: phase %u error %s, %ux%u coded %ux%u crop l%u r%u t%u"
			" b%u profile %u, min fb %u, %u buffers, stride %u\n", info.phase,
			strerror(info.last_error), info.display_width, info.display_height,
			info.pic_width, info.pic_height, info.crop_left, info.crop_right,
			info.crop_top, info.crop_bottom, info.profile, info.min_fb,
			info.fb_count, info.stride);
		printf("decoded %u displayed %u fetched %u dropped %u errors %u,"
			" starvations %u, fed %llu consumed %llu bytes\n",
			info.frames_decoded, info.frames_displayed, info.frames_fetched,
			info.frames_dropped, info.frame_errors, info.starvations,
			(unsigned long long)info.bytes_fed,
			(unsigned long long)info.bytes_consumed);
		if (info.frames_decoded != 0 && info.decode_usecs > 0) {
			printf("VPU time %lld us (%.1f frames/s), copy-out %lld us"
				" (%.2f ms/frame)\n", (long long)info.decode_usecs,
				info.frames_decoded * 1e6 / (double)info.decode_usecs,
				(long long)info.copy_usecs, info.frames_fetched != 0
					? info.copy_usecs / 1000.0 / info.frames_fetched : 0.0);
			if (info.version >= 7 && info.frames_fetched != 0) {
				printf("copy-out split: Flush64 %.2f ms/frame, copy %.2f"
					" ms/frame (%s, %s, %s)\n",
					info.flush_usecs / 1000.0 / info.frames_fetched,
					(info.copy_usecs - info.flush_usecs) / 1000.0
						/ info.frames_fetched,
					o.planes ? "GET_FRAME_PLANES" : "GET_FRAME",
					(o.openFlags & WAVE511_OPEN_FLUSH_ONE_FENCE) != 0
						? "one fence" : "fence per line",
					(o.openFlags & WAVE511_OPEN_PLAIN_COPY) != 0
						? "plain copy" : "unrolled copy");
			}
		}
		if (o.planes && frames != 0) {
			printf("planes: per-call Flush64 %.2f ms/frame, copy %.2f"
				" ms/frame (strides %u/%u/%u)\n",
				flushUsSum / 1000.0 / frames, copyUsSum / 1000.0 / frames,
				pStride[0], pStride[1], pStride[2]);
		}
	}
	printf("%u frames %ux%u in %lld us, %.1f frames/s including feed and"
		" copy-out (first frame after %lld us; %u feeds, %u decode calls)\n",
		frames, width, height, (long long)elapsed,
		elapsed > 0 ? frames * 1e6 / (double)elapsed : 0.0,
		(long long)firstFrame, feeds, decodes);
	if (ref != NULL) {
		printf("reference %s: %u frames compared, %u match, %u mismatch:"
			" %s\n", o.refYuv, refFrames, matched, mismatched,
			refFrames != 0 && mismatched == 0 ? "MATCH" : "MISMATCH");
	}
	if (result != 0)
		return result;
	if (frames == 0)
		return 1;
	if (ref != NULL && (refFrames == 0 || mismatched != 0))
		return 2;
	return 0;
}
#endif	// !WAVE511_HOST_TEST


int
main(int argc, char** argv)
{
	// wave511_h264_test [options] [clip.mp4] [frame0.pgm]
	// Options (diagnostics, ioctl version 2):
	//   --ref 0xFNV        expected frame-0 luma FNV-1a
	//   --flush-l2         stream 4 MiB through the L2 before each picture
	//   --flush-ring       Flush64 the whole ring before each picture
	//   --flush-frames     Flush64 every frame/task buffer before each picture
	//   --no-explicit-end  W5_BS_OPTION without the explicit-end bit
	//   --no-rd-rewrite    do not rewrite W5_BS_RD_PTR before each picture
	//   --secaxi-zero      secondary AXI size 0 at CREATE_INSTANCE
	//   --verbose          syslog pointers for every picture
	//   --selftest         CPU cache self-test first (does Flush64 evict?)
	//   --ring KIB         bitstream ring size (64..16384, default 1024)
	//   --work KIB         work buffer size (1024..4096, default 1784)
	//   --bsopt 0xBITS     bits ORed into W5_BS_OPTION (e.g. 0x80000000)
	//   --flags 0xBITS     raw WAVE511_TF_* bits, ORed with the above
	//   --heal-disp        clear every display flag after each picture
	//   --no-rescue        fail at the first DEC_PIC timeout (no rescue)
	//   --extra-fb N       frame buffers beyond min fb + 1 (0..8)
	//   --task-pct N       task buffer size in percent (50..400, default 100)
	//   --vlc-num N        VLC buffers in the task layout (1..4, default 3)
	//   --cq-depth N       command queue depth (1..4, default 4)
	//   --linux-layout     Linux wave5 layout: --vlc-num 2 --cq-depth 2
	//                      (the layout that stalled on 2026-12-03)
	// Streaming API (ioctl version 6):
	//   --stream           use WAVE511_STREAM_* instead of the one-shot test
	//   --frames N         stop after N frames (default: whole clip)
	//   --nv12             fetch NV12 (converted back to I420 for checks)
	//   --ref-yuv FILE     ffmpeg raw yuv420p frames to compare Y+Cb+Cr
	//   --yuv-out FILE     first frame as I420 (default
	//                      /boot/home/wave511-frame0.yuv)
	// Version 7:
	//   --planes           WAVE511_STREAM_GET_FRAME_PLANES (caller planes,
	//                      padded strides), Flush64/copy time per frame
	//   --one-fence        WAVE511_OPEN_FLUSH_ONE_FENCE (test switch)
	//   --plain-copy       WAVE511_OPEN_PLAIN_COPY (version-6 copy loop)
	// The built-in reference applies only to the 320x180 nf-vid clip;
	// --ref gives one for any other clip (FNV-1a 32 of ffmpeg's raw
	// yuv420p frame-0 luma, display size, row order).
	const char* clip = "/boot/home/h264.mp4";
	const char* pgm = "/boot/home/wave511-frame0.pgm";
	bool haveRef = false;
	uint32_t ref = 0;
	int positional = 0;
	uint32_t flags = 0, ringKib = 0, workKib = 0, bsopt = 0, extraFb = 0;
	uint32_t taskPct = 0, vlcNum = 0, cqDepth = 0;
	bool streamMode = false, nv12 = false, planes = false;
	uint32_t openFlags = 0;
	uint32_t maxFrames = 0;
	const char* refYuv = NULL;
	const char* yuvOut = "/boot/home/wave511-frame0.yuv";
	static const struct { const char* name; uint32_t bit; } kFlagOpts[] = {
		{ "--flush-l2", 1u << 0 }, { "--flush-ring", 1u << 1 },
		{ "--flush-frames", 1u << 2 }, { "--no-explicit-end", 1u << 3 },
		{ "--no-rd-rewrite", 1u << 4 }, { "--secaxi-zero", 1u << 5 },
		{ "--verbose", 1u << 6 }, { "--selftest", 1u << 7 },
		{ "--heal-disp", 1u << 8 }, { "--no-rescue", 1u << 9 },
	};
	for (int i = 1; i < argc; i++) {
		bool matched = false;
		for (size_t f = 0; f < sizeof(kFlagOpts) / sizeof(kFlagOpts[0]); f++) {
			if (strcmp(argv[i], kFlagOpts[f].name) == 0) {
				flags |= kFlagOpts[f].bit;
				matched = true;
			}
		}
		if (matched)
			continue;
		if (strcmp(argv[i], "--ref") == 0 && i + 1 < argc) {
			ref = (uint32_t)strtoul(argv[++i], NULL, 0);
			haveRef = true;
		} else if (strcmp(argv[i], "--ring") == 0 && i + 1 < argc) {
			ringKib = (uint32_t)strtoul(argv[++i], NULL, 0);
		} else if (strcmp(argv[i], "--work") == 0 && i + 1 < argc) {
			workKib = (uint32_t)strtoul(argv[++i], NULL, 0);
		} else if (strcmp(argv[i], "--bsopt") == 0 && i + 1 < argc) {
			bsopt = (uint32_t)strtoul(argv[++i], NULL, 0);
		} else if (strcmp(argv[i], "--extra-fb") == 0 && i + 1 < argc) {
			extraFb = (uint32_t)strtoul(argv[++i], NULL, 0);
		} else if (strcmp(argv[i], "--task-pct") == 0 && i + 1 < argc) {
			taskPct = (uint32_t)strtoul(argv[++i], NULL, 0);
		} else if (strcmp(argv[i], "--vlc-num") == 0 && i + 1 < argc) {
			vlcNum = (uint32_t)strtoul(argv[++i], NULL, 0);
		} else if (strcmp(argv[i], "--cq-depth") == 0 && i + 1 < argc) {
			cqDepth = (uint32_t)strtoul(argv[++i], NULL, 0);
		} else if (strcmp(argv[i], "--linux-layout") == 0) {
			vlcNum = 2;
			cqDepth = 2;
		} else if (strcmp(argv[i], "--stream") == 0) {
			streamMode = true;
		} else if (strcmp(argv[i], "--nv12") == 0) {
			nv12 = true;
		} else if (strcmp(argv[i], "--planes") == 0) {
			planes = true;
		} else if (strcmp(argv[i], "--one-fence") == 0) {
			openFlags |= WAVE511_OPEN_FLUSH_ONE_FENCE;
		} else if (strcmp(argv[i], "--plain-copy") == 0) {
			openFlags |= WAVE511_OPEN_PLAIN_COPY;
		} else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
			maxFrames = (uint32_t)strtoul(argv[++i], NULL, 0);
		} else if (strcmp(argv[i], "--ref-yuv") == 0 && i + 1 < argc) {
			refYuv = argv[++i];
		} else if (strcmp(argv[i], "--yuv-out") == 0 && i + 1 < argc) {
			yuvOut = argv[++i];
		} else if (strcmp(argv[i], "--flags") == 0 && i + 1 < argc) {
			flags |= (uint32_t)strtoul(argv[++i], NULL, 0);
		} else if (strncmp(argv[i], "--", 2) == 0) {
			fprintf(stderr, "unknown option %s\n", argv[i]);
			return 1;
		} else if (positional == 0) {
			clip = argv[i];
			positional++;
		} else if (positional == 1) {
			pgm = argv[i];
			positional++;
		}
	}

	std::vector<uint8_t> d;
	if (!read_file(clip, d)) {
		fprintf(stderr, "cannot read %s: %s\n", clip, strerror(errno));
		return 1;
	}

	box file = { 0, 0, d.size(), "" };
	box moov;
	if (!find_box(d, 0, d.size(), "moov", moov)) {
		fprintf(stderr, "%s: no moov box (fragmented files are not "
			"supported)\n", clip);
		return 1;
	}
	(void)file;

	track t;
	bool found = false;
	size_t from = moov.body;
	box trak;
	while (!found && find_box(d, from, moov.end, "trak", trak)) {
		track candidate;
		if (parse_avc_track(d, trak, candidate)) {
			t = candidate;
			found = true;
		}
		from = trak.end;
	}
	if (!found) {
		fprintf(stderr, "%s: no avc1 track\n", clip);
		return 1;
	}

	std::vector<uint8_t> stream;
	if (!to_annexb(d, t, stream)) {
		fprintf(stderr, "%s: bad sample data\n", clip);
		return 1;
	}
	printf("clip %s: %ux%u, %zu samples, %zu SPS, %zu PPS, NAL length %u, "
		"Annex-B %zu bytes\n", clip, t.width, t.height, t.sizes.size(),
		t.sps.size(), t.pps.size(), t.lengthSize, stream.size());

#ifdef WAVE511_HOST_TEST
	FILE* f = fopen(pgm, "wb");
	if (f == NULL)
		return 1;
	fwrite(stream.data(), 1, stream.size(), f);
	fclose(f);
	printf("wrote Annex-B to %s\n", pgm);
	return 0;
#else
	int fd = -1;
	char dev[64];
	for (int i = 1; i <= 4 && fd < 0; i++) {
		snprintf(dev, sizeof(dev), "/dev/video/wave511/%d", i);
		fd = open(dev, O_RDWR);
	}
	if (fd < 0) {
		fprintf(stderr, "no /dev/video/wave511/<n>: %s\n", strerror(errno));
		return 1;
	}

	wave511_info info;
	memset(&info, 0, sizeof(info));
	if (ioctl(fd, WAVE511_GET_INFO, &info, sizeof(info)) != 0) {
		fprintf(stderr, "%s: GET_INFO: %s\n", dev, strerror(errno));
		close(fd);
		return 1;
	}
	printf("%s: ioctl version %u (min %u, features %#x) product %#x"
		" firmware_running %u pc %#x\n", dev, info.version,
		info.min_version, info.features, info.product_code,
		info.firmware_running, info.vcpu_pc);
	if ((planes || openFlags != 0) && (info.version < 7
			|| (planes && (info.features & WAVE511_FEATURE_FRAME_PLANES) == 0))) {
		fprintf(stderr, "%s: driver is version %u; --planes, --one-fence and"
			" --plain-copy need version 7\n", dev, info.version);
		close(fd);
		return 1;
	}
	if (!info.firmware_running) {
		printf("loading firmware (WAVE511_LOAD_FIRMWARE)...\n");
		bigtime_t fwStart = system_time();
		int fwResult = ioctl(fd, WAVE511_LOAD_FIRMWARE, NULL, 0);
		int fwError = errno;
		printf("firmware load %s after %lld us\n",
			fwResult == 0 ? "ok" : strerror(fwError),
			(long long)(system_time() - fwStart));
		if (fwResult != 0) {
			fprintf(stderr, "firmware did not start; grep wave511 in "
				"/boot/system/var/log/syslog\n");
			close(fd);
			return 1;
		}
	}

	if (streamMode) {
		stream_opts o = { maxFrames, nv12, refYuv, yuvOut, planes,
			openFlags };
		int rc = run_stream(fd, stream, o);
		close(fd);
		return rc;
	}

	std::vector<uint8_t> luma((size_t)t.width * t.height);
	wave511_decode_test req;
	memset(&req, 0, sizeof(req));
	req.version = WAVE511_IOCTL_VERSION;
	req.stream = stream.data();
	req.stream_size = (uint32)stream.size();
	req.max_frames = maxFrames != 0 && maxFrames < t.sizes.size()
		? maxFrames : (uint32)t.sizes.size();
	req.display_width = t.width;
	req.display_height = t.height;
	req.y_out = luma.data();
	req.y_out_size = (uint32)luma.size();
	static_assert(WAVE511_TF_EVICT_L2 == 1u << 0
		&& WAVE511_TF_SELFTEST == 1u << 7
		&& WAVE511_TF_HEAL_DISP == 1u << 8
		&& WAVE511_TF_NO_RESCUE == 1u << 9, "option bits match the driver");
	req.flags = flags;
	req.ring_kib = ringKib;
	req.work_kib = workKib;
	req.bs_option_set = bsopt;
	req.extra_fb = extraFb;
	req.task_pct = taskPct;
	req.vlc_num = vlcNum;
	req.cq_depth = cqDepth;
	if (flags != 0 || ringKib != 0 || workKib != 0 || bsopt != 0
		|| extraFb != 0 || taskPct != 0 || vlcNum != 0 || cqDepth != 0) {
		printf("options: flags %#x ring %u KiB work %u KiB bsopt %#x"
			" extra fb %u task %u%% vlc num %u cq depth %u\n", flags, ringKib,
			workKib, bsopt, extraFb, taskPct, vlcNum, cqDepth);
	}

	bigtime_t start = system_time();
	int result = ioctl(fd, WAVE511_DECODE_TEST, &req, sizeof(req));
	int error = errno;
	bigtime_t elapsed = system_time() - start;
	close(fd);

	char name[5];
	name[0] = (char)(req.product_name >> 24);
	name[1] = (char)(req.product_name >> 16);
	name[2] = (char)(req.product_name >> 8);
	name[3] = (char)req.product_name;
	name[4] = '\0';
	printf("ioctl %s (%d) after %lld us\n", result == 0 ? "ok"
		: strerror(error), result, (long long)elapsed);
	printf("stage %u status %s fail_reason %#x\n", req.stage,
		strerror(req.status), req.fail_reason);
	printf("vpu %s fw %#x, picture %ux%u, min fb %u\n", name,
		req.fw_version, req.pic_width, req.pic_height, req.min_fb);
	printf("frames decoded %u displayed %u in %lld us", req.frames_decoded,
		req.frames_displayed, (long long)req.decode_usecs);
	if (req.decode_usecs > 0) {
		printf(" (%.1f frames/s)",
			req.frames_decoded * 1e6 / (double)req.decode_usecs);
	}
	printf("\n");
	printf("stream consumed %u bytes (%#x) in %u fills\n",
		req.consumed_bytes, req.consumed_bytes, req.fills);
	if (req.timeout_pc != 0 || req.timeout_reason != 0) {
		printf("timeout: vcpu pc %#x reason %#x (full dump in syslog)\n",
			req.timeout_pc, req.timeout_reason);
		printf("first timeout: display flags %#x queue %#x debug reason %#x\n",
			req.timeout_disp_idc, req.timeout_queue, req.timeout_debug);
	}
	printf("task buffer %u bytes (vlc %u, param %u), written up to %u;"
		" work written up to %u\n", req.task_bytes, req.vlc_bytes,
		req.param_bytes, req.task_hw, req.work_hw);
	printf("rescues %u (kinds %#x: 1 reports, 2 display flags, 4 all flags),"
		" most display flags left set %u, most reports held %u\n",
		req.rescues, req.rescue_kinds, req.disp_leak_max, req.report_max);
	if ((flags & WAVE511_TF_SELFTEST) != 0) {
		printf("cache selftest, 1 MiB read: cached %u us, after Flush64 %u us,"
			" after 4 MiB eviction %u us, data %s\n", req.st_warm_us,
			req.st_flushed_us, req.st_evicted_us,
			req.st_data_ok ? "kept" : "CHANGED");
		if (req.st_evicted_us > req.st_warm_us) {
			double f = (double)(req.st_flushed_us - (double)req.st_warm_us)
				/ (double)(req.st_evicted_us - (double)req.st_warm_us);
			printf("  Flush64 effect: %.0f%% of a full eviction (100%% ="
				" Flush64 evicts, ~0%% = it does not)\n", f * 100.0);
		}
	}
	if (req.frames_displayed == 0)
		return 1;

	printf("first frame luma fnv1a %#08x%s\n", req.first_y_fnv1a,
		req.first_y_untouched ? " (buffer untouched: VPU wrote nothing)"
			: "");
	if (!haveRef && d.size() == kRefClipSize && t.width == 320
		&& t.height == 180) {
		ref = kRefFrame0Fnv;
		haveRef = true;
	}
	if (haveRef) {
		printf("reference (ffmpeg software) %#08x: %s\n", ref,
			req.first_y_fnv1a == ref ? "MATCH" : "MISMATCH");
	} else
		printf("no reference for this clip (pass --ref 0x...)\n");

	FILE* f = fopen(pgm, "wb");
	if (f != NULL) {
		fprintf(f, "P5\n%u %u\n255\n", t.width, t.height);
		fwrite(luma.data(), 1, luma.size(), f);
		fclose(f);
		printf("wrote %s\n", pgm);
	}
	if (result != 0 || req.status != 0)
		return 3;
	return !haveRef || req.first_y_fnv1a == ref ? 0 : 2;
#endif
}
