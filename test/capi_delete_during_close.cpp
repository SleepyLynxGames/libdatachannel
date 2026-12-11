/**
 * Copyright (c) 2026 Mattias Edlund
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// rtcDeletePeerConnection() must wait for a Closed state or ICE state callback that a remote close
// is running on another thread, so the user pointer is not used after it returns.

#include "test.hpp"
#include <rtc/rtc.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

using namespace std::chrono_literals;

namespace {

enum class Mode {
	None,
	SleepInStateClosed,  // the Closed state callback runs while the pc is deleted
	SleepInIceClosed,    // the Closed ICE state callback runs while the pc is deleted
	DeleteInStateClosed, // the Closed state callback deletes its own pc: must not deadlock
};

const char *modeName(Mode mode) {
	switch (mode) {
	case Mode::SleepInStateClosed:
		return "sleep in Closed state callback";
	case Mode::SleepInIceClosed:
		return "sleep in Closed ICE state callback";
	case Mode::DeleteInStateClosed:
		return "delete in Closed state callback";
	default:
		return "none";
	}
}

struct Peer {
	Mode mode;
	std::atomic<int> pc = -1;
	Peer *other = nullptr;
	std::atomic<bool> connected = false;
	std::atomic<bool> inClosedCallback = false;
	std::atomic<bool> deletedInCallback = false;
	std::atomic<bool> deleted = false; // set once rtcDeletePeerConnection() has returned
	std::atomic<int> lateCalls = 0;    // callbacks still running after that
};

void checkDeleted(Peer *peer) {
	if (peer->deleted)
		++peer->lateCalls;
}

void RTC_API descriptionCallback(int, const char *sdp, const char *type, void *ptr) {
	auto peer = static_cast<Peer *>(ptr);
	checkDeleted(peer);
	rtcSetRemoteDescription(peer->other->pc, sdp, type);
}

void RTC_API candidateCallback(int, const char *cand, const char *mid, void *ptr) {
	auto peer = static_cast<Peer *>(ptr);
	checkDeleted(peer);
	rtcAddRemoteCandidate(peer->other->pc, cand, mid);
}

void RTC_API stateChangeCallback(int pc, rtcState state, void *ptr) {
	auto peer = static_cast<Peer *>(ptr);
	checkDeleted(peer);
	if (state == RTC_CONNECTED)
		peer->connected = true;

	if (state == RTC_CLOSED) {
		if (peer->mode == Mode::SleepInStateClosed) {
			peer->inClosedCallback = true;
			std::this_thread::sleep_for(500ms);
		} else if (peer->mode == Mode::DeleteInStateClosed) {
			// Must not wait for this running callback, or it would deadlock
			rtcDeletePeerConnection(pc);
			peer->deleted = true;
			peer->deletedInCallback = true;
			return;
		}
	}
	checkDeleted(peer);
}

void RTC_API iceStateChangeCallback(int, rtcIceState state, void *ptr) {
	auto peer = static_cast<Peer *>(ptr);
	checkDeleted(peer);
	if (state == RTC_ICE_CLOSED && peer->mode == Mode::SleepInIceClosed) {
		peer->inClosedCallback = true;
		std::this_thread::sleep_for(500ms);
	}
	checkDeleted(peer);
}

int createPeerConnection(Peer *peer) {
	rtcConfiguration config = {};
	int pc = rtcCreatePeerConnection(&config);
	if (pc < 0)
		return pc;

	rtcSetUserPointer(pc, peer);
	rtcSetLocalDescriptionCallback(pc, descriptionCallback);
	rtcSetLocalCandidateCallback(pc, candidateCallback);
	rtcSetStateChangeCallback(pc, stateChangeCallback);
	rtcSetIceStateChangeCallback(pc, iceStateChangeCallback);
	return pc;
}

template <typename Pred> bool waitFor(Pred pred, std::chrono::milliseconds timeout) {
	auto end = std::chrono::steady_clock::now() + timeout;
	while (!pred()) {
		if (std::chrono::steady_clock::now() >= end)
			return false;
		std::this_thread::sleep_for(10ms);
	}
	return true;
}

TestResult run(Mode mode) {
	// Peer 1 is closed remotely by peer 2 and deleted while its Closed callback runs
	Peer peer1, peer2;
	peer1.mode = mode;
	peer2.mode = Mode::None;
	peer1.other = &peer2;
	peer2.other = &peer1;

	TestResult result(true);
	peer1.pc = createPeerConnection(&peer1);
	peer2.pc = createPeerConnection(&peer2);
	if (peer1.pc < 0 || peer2.pc < 0) {
		result = TestResult(false, "rtcCreatePeerConnection failed");
		goto cleanup;
	}

	// A data channel starts negotiation and makes the close reach the remote side over SCTP
	if (rtcCreateDataChannel(peer1.pc, "test") < 0) {
		result = TestResult(false, "rtcCreateDataChannel failed");
		goto cleanup;
	}

	if (!waitFor([&] { return peer1.connected && peer2.connected; }, 10s)) {
		result = TestResult(false, "PeerConnection is not connected");
		goto cleanup;
	}

	rtcClosePeerConnection(peer2.pc);

	if (mode == Mode::DeleteInStateClosed) {
		if (!waitFor([&] { return peer1.deletedInCallback.load(); }, 10s)) {
			result = TestResult(false, "Closed callback did not delete its PeerConnection");
			goto cleanup;
		}
		peer1.pc = -1;
	} else {
		if (!waitFor([&] { return peer1.inClosedCallback.load(); }, 10s)) {
			result = TestResult(false, "Remote close did not call the Closed callback");
			goto cleanup;
		}
		rtcDeletePeerConnection(peer1.pc); // must wait for the running Closed callback
		peer1.pc = -1;
		peer1.deleted = true;
	}

	// Give a callback that wasn't waited for the time to finish and be counted
	std::this_thread::sleep_for(1s);
	if (peer1.lateCalls != 0)
		result = TestResult(false, "A callback ran after rtcDeletePeerConnection returned");

cleanup:
	if (peer1.pc >= 0)
		rtcDeletePeerConnection(peer1.pc);
	if (peer2.pc >= 0)
		rtcDeletePeerConnection(peer2.pc);
	return result;
}

} // namespace

TestResult test_capi_delete_during_close() {
	for (auto mode :
	     {Mode::SleepInStateClosed, Mode::SleepInIceClosed, Mode::DeleteInStateClosed}) {
		auto result = run(mode);
		if (!result.success)
			return TestResult(false, result.err_reason + " (" + modeName(mode) + ")");
	}
	return TestResult(true);
}
