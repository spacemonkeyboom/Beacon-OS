/*
 * Copyright 2009, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */
#include "TimeComputer.h"

#include <OS.h>


// Beacon: a drift outside this range is not a clock, it is a broken time
// base (see AddTimeStamp()). Sound cards differ from the system clock by
// well under 1%.
static const double kMinDrift = 0.5;
static const double kMaxDrift = 2.0;
// Outside this wider range the time base itself is broken: rebase.
static const double kBrokenMinDrift = 0.1;
static const double kBrokenMaxDrift = 10.0;


TimeComputer::TimeComputer()
	:
	fRealTime(0),
	fPerformanceTime(0),
	fDrift(1),
	fFrameRate(1000000),
	fUsecsPerFrame(1),
	fPerformanceTimeBase(0),
	fFrameBase(0),
	fResetTimeBase(true),
	fFirstEntry(0),
	fLastEntry(0)
{
}


void
TimeComputer::Init(float frameRate, bigtime_t realBaseTime,
	bigtime_t performanceBaseTime)
{
	// Beacon: performanceBaseTime lets a restarted output continue its old
	// timeline instead of jumping back to 0 (see MultiAudioNode).
	fRealTime = realBaseTime;
	fPerformanceTime = performanceBaseTime;
	fDrift = 1;
	fResetTimeBase = true;
	SetFrameRate(frameRate);
}


void
TimeComputer::SetFrameRate(float frameRate)
{
	if (frameRate == fFrameRate)
		return;

	fFrameRate = frameRate;
	fUsecsPerFrame = (double)1000000 / fFrameRate;
	fResetTimeBase = true;
	fFirstEntry = 0;
	fLastEntry = 0;
}


void
TimeComputer::AddTimeStamp(bigtime_t realTime, uint64 frames)
{
	bigtime_t estimatedPerformanceTime = fPerformanceTime
		+ bigtime_t((realTime - fRealTime) * fDrift);

	fRealTime = realTime;

	// Beacon: the driver's frame count went backwards (its output was
	// restarted, e.g. k1_audio switching between HDMI and the headphone jack
	// while playing, without the node calling Init()). (frames - fFrameBase)
	// would wrap around as uint64 and give a nonsense performance time and
	// a drift <= 0, and BTimeSource::PublishTime() calls debugger() for
	// that: media_addon_server died (Orange Pi RV2, `audio_output jack`,
	// 2026-12-09). Rebase on the extrapolated time instead.
	if (!fResetTimeBase && frames < fFrameBase)
		fResetTimeBase = true;

	if (fResetTimeBase) {
		// use the extrapolated performance time at the given real time
		fPerformanceTime = estimatedPerformanceTime;
		fPerformanceTimeBase = estimatedPerformanceTime;
		fFrameBase = frames;
		fResetTimeBase = false;
		_AddEntry(fRealTime, fPerformanceTime);
		fFirstEntry = fLastEntry;
		return;
	}

	// add entry
	bigtime_t performanceTime = fPerformanceTimeBase
		+ bigtime_t((frames - fFrameBase) * fUsecsPerFrame);
	_AddEntry(realTime, performanceTime);

	// Update performance time and drift. We don't use the given
	// performance time directly, but average it with the estimated
	// performance time.
	fPerformanceTime = (performanceTime + estimatedPerformanceTime) / 2;

	Entry& entry = fEntries[fFirstEntry];
	if (fRealTime <= entry.realTime)
		return;		// Beacon: no time has passed; keep the last drift
	double drift = double(fPerformanceTime - entry.performanceTime)
		/ double(fRealTime - entry.realTime);
	if (drift >= kMinDrift && drift <= kMaxDrift) {
		fDrift = drift;
		return;
	}
	if (drift > kBrokenMinDrift && drift < kBrokenMaxDrift) {
		// Beacon: a late or early buffer while the averaging window is
		// still short: keep the last good drift, keep the window.
		return;
	}

	// Beacon: a broken time base (a jump in the frame count, a long stall):
	// keep the last good drift and start the averaging over from here.
	fPerformanceTime = estimatedPerformanceTime;
	fPerformanceTimeBase = estimatedPerformanceTime;
	fFrameBase = frames;
	_AddEntry(fRealTime, fPerformanceTime);
	fFirstEntry = fLastEntry;
}


void
TimeComputer::_AddEntry(bigtime_t realTime, bigtime_t performanceTime)
{
	fLastEntry = (fLastEntry + 1) % kEntryCount;
	Entry& entry = fEntries[fLastEntry];
	entry.realTime = realTime;
	entry.performanceTime = performanceTime;

	if (fLastEntry == fFirstEntry)
		fFirstEntry = (fFirstEntry + 1) % kEntryCount;
}
