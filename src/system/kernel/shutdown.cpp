/*
 * Copyright 2009, Olivier Coursière. All rights reserved.
 * Copyright 2004, Axel Dörfler, axeld@pinc-software.de. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include <kernel.h>
#include <syscalls.h>
#include <team.h>
#include <thread.h>

#include <stdio.h>


/*!	Beacon: wait (bounded) until every team except the kernel and \a self has
	gone. kill_team() only sends SIGKILL; a dying team still closes its files,
	and a BFS close can start a transaction (size/last_modified index update,
	freeing a deleted-while-open file). If that happens after the final sync()
	the board resets with a dirty log ("Replay log, disk was not correctly
	unmounted" on the next boot). A team stuck in a driver call cannot die
	until the call returns, so this gives up after \a timeout.
*/
static void
wait_for_teams_to_exit(team_id self, bigtime_t timeout)
{
	bigtime_t start = system_time();
	int32 left = 0;
	while (true) {
		left = 0;
		int32 cookie = 0;
		team_info info;
		while (get_next_team_info(&cookie, &info) == B_OK) {
			if (info.team != B_SYSTEM_TEAM && info.team != self)
				left++;
		}
		if (left == 0 || system_time() - start >= timeout)
			break;
		snooze(20000);
	}

	if (left == 0) {
		dprintf("shutdown: all teams gone after %" B_PRId64 " ms\n",
			(system_time() - start) / 1000);
		return;
	}

	dprintf("shutdown: %" B_PRId32 " team(s) still alive after %" B_PRId64
		" ms, going on:\n", left, timeout / 1000);
	int32 cookie = 0;
	team_info info;
	while (get_next_team_info(&cookie, &info) == B_OK) {
		if (info.team != B_SYSTEM_TEAM && info.team != self)
			dprintf("shutdown:   team %" B_PRId32 " %s\n", info.team, info.args);
	}
}


status_t
system_shutdown(bool reboot)
{
	int32 cookie = 0;
	team_info info;
	team_id self = team_get_current_team_id();

	// Beacon: drivers watch this; e.g. the bwfm Wi-Fi driver stops all SDIO
	// traffic and fails firmware commands at once from here on.
	gKernelShutdown = true;

	// Beacon: write out what the user-space shutdown left behind before
	// anything else happens.
	sync();

	// Now shutdown all system services!
	// TODO: Once we are sure we can shutdown the system on all hardware
	// checking reboot may not be necessary anymore.
	if (reboot) {
		while (get_next_team_info(&cookie, &info) == B_OK) {
			if (info.team == B_SYSTEM_TEAM)
				continue;
			kill_team(info.team);
		}

		// Beacon: let the killed teams finish dying (closing their files)
		// before the last sync, see wait_for_teams_to_exit().
		wait_for_teams_to_exit(self, 3000000);
	}

	// Beacon: sync twice: the first pass can still start BFS log writes
	// (block cache write-back callbacks); the second one finds the log
	// empty, so the volume is clean when the board resets.
	sync();
	sync();
	dprintf("shutdown: file systems synced, %s\n",
		reboot ? "restarting" : "powering off");

	return arch_cpu_shutdown(reboot);
}


//	#pragma mark -


status_t
_user_shutdown(bool reboot)
{
	if (geteuid() != 0)
		return B_NOT_ALLOWED;
	return system_shutdown(reboot);
}

