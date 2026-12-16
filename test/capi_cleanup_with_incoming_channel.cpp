/**
 * Copyright (c) 2026 Mattias Edlund
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// A remote data channel that reaches its peer connection while rtcCleanup() runs, after it took
// the objects out of the C API maps, must not be added to the emptied maps, where nothing would
// delete it.
//
// To make that happen every time, peer 2's SCTP thread is held in a message callback until
// rtcCleanup() has emptied the maps, so the open message of a channel peer 1 created just before
// is processed afterwards. Peer 1's own message callback holds rtcCleanup() meanwhile: destroying
// a channel waits for its running callbacks, and channels are destroyed before peer connections,
// so peer 2 is still alive and still calls its data channel callback.

#include "test.hpp"
#include <rtc/rtc.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <memory>
#include <thread>

using namespace std::chrono_literals;

namespace {

struct Peer {
	std::atomic<int> pc = -1;
	Peer *other = nullptr;
	std::atomic<int> dc = -1; // the first data channel, created by peer 1 or received by peer 2
	std::atomic<bool> open = false;
	std::atomic<bool> inMessageCallback = false;
};

// Set by peer 2's message callback: it saw rtcCleanup() erase the user pointers, and it returned
std::atomic<bool> userPointersErased = false;
std::atomic<bool> peer2Released = false;

template <typename Pred> bool waitFor(Pred pred, std::chrono::milliseconds timeout) {
	auto end = std::chrono::steady_clock::now() + timeout;
	while (!pred()) {
		if (std::chrono::steady_clock::now() >= end)
			return false;
		std::this_thread::sleep_for(10ms);
	}
	return true;
}

void RTC_API descriptionCallback(int, const char *sdp, const char *type, void *ptr) {
	auto peer = static_cast<Peer *>(ptr);
	rtcSetRemoteDescription(peer->other->pc, sdp, type);
}

void RTC_API candidateCallback(int, const char *cand, const char *mid, void *ptr) {
	auto peer = static_cast<Peer *>(ptr);
	rtcAddRemoteCandidate(peer->other->pc, cand, mid);
}

void RTC_API openCallback(int, void *ptr) { static_cast<Peer *>(ptr)->open = true; }

// Peer 2: hold its SCTP thread until rtcCleanup() has erased the user pointers
void RTC_API peer2MessageCallback(int, const char *, int, void *ptr) {
	auto peer = static_cast<Peer *>(ptr);
	if (peer->inMessageCallback.exchange(true))
		return;
	int pc = peer->pc;
	userPointersErased = waitFor([pc] { return rtcGetUserPointer(pc) == nullptr; }, 20s);
	peer2Released = true;
}

// Peer 1: hold rtcCleanup(), which destroys this channel, while peer 2 processes the open message.
// That can't be observed through the C API once the maps are empty, so give it ample time: the
// message was already received, peer 2 processes it as soon as its own callback returns. Too short
// a hold could only hide the bug, never fail the fixed code.
void RTC_API peer1MessageCallback(int, const char *, int, void *ptr) {
	auto peer = static_cast<Peer *>(ptr);
	if (peer->inMessageCallback.exchange(true))
		return;
	if (waitFor([] { return peer2Released.load(); }, 20s))
		std::this_thread::sleep_for(1s);
}

void RTC_API dataChannelCallback(int, int dc, void *ptr) {
	auto peer = static_cast<Peer *>(ptr);
	int expected = -1;
	if (!peer->dc.compare_exchange_strong(expected, dc))
		return; // only the first one is used

	rtcSetOpenCallback(dc, openCallback);
	rtcSetMessageCallback(dc, peer2MessageCallback);
	if (rtcIsOpen(dc))
		peer->open = true;
}

int createPeerConnection(Peer *peer) {
	rtcConfiguration config = {};
	int pc = rtcCreatePeerConnection(&config);
	if (pc < 0)
		return pc;

	rtcSetUserPointer(pc, peer);
	rtcSetLocalDescriptionCallback(pc, descriptionCallback);
	rtcSetLocalCandidateCallback(pc, candidateCallback);
	rtcSetDataChannelCallback(pc, dataChannelCallback);
	return pc;
}

} // namespace

TestResult test_capi_cleanup_with_incoming_channel() {
	Peer peer1, peer2;
	peer1.other = &peer2;
	peer2.other = &peer1;
	userPointersErased = false;
	peer2Released = false;

	// On an early failure, release peer 1's held callback and erase everything, so no callback
	// uses the peers on this stack frame after it returns
	auto fail = [](const char *reason) {
		peer2Released = true;
		rtcCleanup();
		return TestResult(false, reason);
	};

	peer1.pc = createPeerConnection(&peer1);
	peer2.pc = createPeerConnection(&peer2);
	if (peer1.pc < 0 || peer2.pc < 0)
		return fail("rtcCreatePeerConnection failed");

	int dc = rtcCreateDataChannel(peer1.pc, "first");
	if (dc < 0)
		return fail("rtcCreateDataChannel failed");
	peer1.dc = dc;
	rtcSetOpenCallback(dc, openCallback);
	rtcSetMessageCallback(dc, peer1MessageCallback);

	if (!waitFor([&] { return peer1.open && peer2.open; }, 10s))
		return fail("DataChannel is not open");

	// Hold both peers' SCTP threads in a message callback
	rtcSendMessage(peer2.dc, "hold", -1);
	rtcSendMessage(peer1.dc, "hold", -1);
	if (!waitFor([&] { return peer1.inMessageCallback && peer2.inMessageCallback; }, 10s))
		return fail("Message callbacks were not called");

	// Peer 2 can only process the open message of this channel once rtcCleanup() has started
	int late = rtcCreateDataChannel(peer1.pc, "late");
	if (late < 0)
		return fail("rtcCreateDataChannel failed");
	std::this_thread::sleep_for(200ms);

	// The peer connections are deliberately not deleted
	auto done = std::make_shared<std::promise<void>>();
	auto future = done->get_future();
	std::thread([done] {
		rtcCleanup();
		done->set_value();
	}).detach();

	if (future.wait_for(30s) == std::future_status::timeout) {
		// rtcCleanup() is stuck destroying objects, so later tests can't rely on a clean state
		std::cerr << "Test 'WebRTC C API cleanup with an incoming DataChannel' failed: "
		             "rtcCleanup() is stuck"
		          << std::endl;
		std::_Exit(EXIT_FAILURE);
	}

	if (!userPointersErased)
		return TestResult(false, "rtcCleanup() did not erase the user pointers");

	// Peer 2's channel would have the next IDs
	for (int id = late + 1; id <= late + 8; ++id)
		if (rtcGetDataChannelStream(id) >= 0)
			return TestResult(false, "A DataChannel was added during rtcCleanup() and left behind");

	return TestResult(true);
}
