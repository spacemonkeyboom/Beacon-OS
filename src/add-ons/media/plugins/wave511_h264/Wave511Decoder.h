/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 */
#ifndef WAVE511_DECODER_H
#define WAVE511_DECODER_H


#include <image.h>

#include "DecoderPlugin.h"
#include "YuvConvert.h"


class SoftwareFallback;


class Wave511Decoder : public Decoder {
public:
								Wave511Decoder();
	virtual						~Wave511Decoder();

	virtual	void				GetCodecInfo(media_codec_info* codecInfo);
	virtual	status_t			Setup(media_format* ioEncodedFormat,
									const void* infoBuffer, size_t infoSize);
	virtual	status_t			NegotiateOutputFormat(
									media_format* ioDecodedFormat);
	virtual	status_t			SeekedTo(int64 frame, bigtime_t time);
	virtual	status_t			Decode(void* buffer, int64* frameCount,
									media_header* mediaHeader,
									media_decode_info* info = 0);

			// for SoftwareFallback: replayed chunks first, then the
			// extractor's
			status_t			SoftwareChunk(const void** buffer,
									size_t* size, media_header* header);

private:
	struct ReplayChunk {
		uint8*			data;
		size_t			size;
		media_header	header;
	};

			status_t			_ParseExtradata(const uint8* data,
									size_t size);
			status_t			_OpenHardware();
			void				_CloseHardware();
			status_t			_Ioctl(uint32 op, void* buffer, size_t size);
			status_t			_DecodeHardware(void* buffer,
									media_header* header);
			status_t			_NextAccessUnit();
			status_t			_TakeFrame(void* buffer,
									media_header* header, bool* got);
			status_t			_EnsureScratch(uint32 width, uint32 height);
			status_t			_FailOver(const char* reason);
			status_t			_DecodeSoftware(void* buffer,
									int64* frameCount,
									media_header* header,
									media_decode_info* info);
			void				_ReplayAdd(const void* data, size_t size,
									const media_header& header);
			void				_ReplayClear();

	// stream
			media_format		fInputFormat;
			uint8*				fInfo;
			size_t				fInfoSize;
			int					fNalLengthSize;	// 0: chunks are Annex-B
			uint8*				fHeaders;		// Annex-B SPS + PPS
			size_t				fHeadersSize;
			uint32				fProfile;
			uint32				fWidth;
			uint32				fHeight;

	// output
			media_format		fOutputFormat;
			bool				fNegotiated;
			color_space			fOutSpace;
			uint32				fOutBytesPerRow;
			yuv_matrix			fMatrix;
			YuvConverter*		fConverter;

	// hardware session
			int					fDevice;
			int					fApi;
			bool				fHardwareTried;
			bool				fNeedHeaders;
			bool				fEosFed;
			bool				fHardwareEnd;
			int32				fFifoUsed;
			bigtime_t			fStallStart;
			uint8*				fUnit;			// Annex-B access unit
			size_t				fUnitCapacity;
			size_t				fUnitSize;
			size_t				fUnitOffset;
			bool				fUnitPending;
			bool				fUnitHasPts;
			bool				fUnitEos;
			bigtime_t			fUnitPts;
			uint8*				fScratch;		// tight I420 picture
			size_t				fScratchSize;
			uint32				fScratchWidth;
			uint32				fScratchHeight;
			int64				fFrame;
			bigtime_t			fLastPts;
			bigtime_t			fLastShownPts;
			bool				fShownAny;
			uint32				fFramesOut;

	// software fallback
			SoftwareFallback*	fSoftware;
			bool				fSoftwareActive;
			ReplayChunk*		fReplay;
			int32				fReplayCount;
			int32				fReplayRead;
			size_t				fReplayBytes;
			bool				fReplayOverflow;
			bool				fSkipShown;
};


#endif	// WAVE511_DECODER_H
