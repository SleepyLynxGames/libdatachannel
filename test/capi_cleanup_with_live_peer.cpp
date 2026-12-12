/**
 * Copyright (c) 2026 Mattias Edlund
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// rtcCleanup() must not deadlock when a peer connection with state callbacks is still alive.
// Destroying it calls the Closed callbacks, and the C API wrappers around them take the lock that
// rtcCleanup() used to hold while it destroyed the objects.

#include "test.hpp"
#include <rtc/rtc.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <thread>

using namespace std::chrono_literals;

namespace {

std::atomic<int> calls = 0; // callbacks called during rtcCleanup(), after it erased the user pointer
int user = 0;

void RTC_API stateChangeCallback(int, rtcState, void *) { ++calls; }

void RTC_API iceStateChangeCallback(int, rtcIceState, void *) { ++calls; }

} // namespace

TestResult test_capi_cleanup_with_live_peer() {
	rtcConfiguration config = {};
	int pc = rtcCreatePeerConnection(&config);
	if (pc < 0)
		return TestResult(false, "rtcCreatePeerConnection failed");

	rtcSetUserPointer(pc, &user);
	rtcSetStateChangeCallback(pc, stateChangeCallback);
	rtcSetIceStateChangeCallback(pc, iceStateChangeCallback);
	calls = 0;

	// The peer connection is deliberately not deleted. rtcCleanup() itself waits up to 10s for the
	// global cleanup, so a deadlock is a call that is still running well after that.
	auto done = std::make_shared<std::promise<void>>();
	auto future = done->get_future();
	std::thread([done] {
		rtcCleanup();
		done->set_value();
	}).detach();

	if (future.wait_for(20s) == std::future_status::timeout) {
		// The thread is stuck holding the C API lock, so no later test could run
		std::cerr << "Test 'WebRTC C API cleanup with a live PeerConnection' failed: rtcCleanup() "
		             "deadlocked"
		          << std::endl;
		std::_Exit(EXIT_FAILURE);
	}

	if (calls != 0)
		return TestResult(false, "A callback ran after rtcCleanup() erased its user pointer");

	return TestResult(true);
}
