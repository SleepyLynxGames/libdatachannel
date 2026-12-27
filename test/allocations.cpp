/**
 * Copyright (c) 2026 SleepyLynx Games
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

/*
 * Checks that sending and receiving small messages over a connected data channel makes no
 * allocations in the library once it is warmed up, and that rtcSetAllocators() works.
 *
 * Allocations are counted by replacing operator new for the test program. That leaves out the C
 * libraries below, like usrsctp, which call malloc(). If the library replaces operator new itself,
 * they are counted with rtcSetAllocators(), which also covers usrsctp if its version supports it.
 */

#include "rtc/rtc.h"
#include "test.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace std;
using namespace chrono_literals;

// The library doesn't reuse messages with these sanitizers
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_HWADDRESS__)
#define NO_REUSE 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(hwaddress_sanitizer) ||                      \
    __has_feature(memory_sanitizer)
#define NO_REUSE 1
#endif
#endif
#ifndef NO_REUSE
#define NO_REUSE 0
#endif

static atomic<size_t> newCount = 0;
static atomic<size_t> usedBytes = 0;

// Precedes each block, and keeps its alignment
static const size_t HeaderSize = 16;

// A DLL has its own operators, so replacing them here would not count its allocations, and objects
// which one side allocates and the other frees would corrupt the heap
#if !RTC_REPLACE_OPERATOR_NEW && (!defined(_WIN32) || defined(RTC_STATIC))

void *operator new(size_t size) {
	void *memory = malloc(size + HeaderSize);
	if (!memory)
		throw bad_alloc();

	++newCount;
	usedBytes += size;
	*static_cast<size_t *>(memory) = size;
	return static_cast<char *>(memory) + HeaderSize;
}

void operator delete(void *ptr) noexcept {
	if (!ptr)
		return;

	void *memory = static_cast<char *>(ptr) - HeaderSize;
	usedBytes -= *static_cast<size_t *>(memory);
	free(memory);
}

void operator delete(void *ptr, size_t) noexcept { operator delete(ptr); }

#endif

namespace {

atomic<size_t> mallocCount = 0;
atomic<size_t> freeCount = 0;

// Marks the memory, so that freeing it with the wrong function is detected
struct Header {
	uint64_t mark;
	size_t size;
};
static_assert(sizeof(Header) <= HeaderSize);
const uint64_t Mark = 0x6c6f63617465644dull;

void *countingMalloc(size_t size) {
	void *memory = malloc(size + HeaderSize);
	if (!memory)
		return 0;

#if RTC_REPLACE_OPERATOR_NEW
	++newCount;
	usedBytes += size;
#endif
	++mallocCount;
	*static_cast<Header *>(memory) = {Mark, size};
	return static_cast<char *>(memory) + HeaderSize;
}

void countingFree(void *ptr) {
	void *memory = static_cast<char *>(ptr) - HeaderSize;
	auto *header = static_cast<Header *>(memory);
	if (header->mark != Mark) {
		cerr << "Memory of another allocator was freed" << endl;
		abort();
	}
#if RTC_REPLACE_OPERATOR_NEW
	usedBytes -= header->size;
#endif
	header->mark = 0;
	++freeCount;
	free(memory);
}

// Replaces the allocators of the library while it exists
class AllocatorsGuard {
public:
	AllocatorsGuard() {
		rtcCleanup();
		if (rtcSetAllocators(countingMalloc, countingFree) != RTC_ERR_SUCCESS)
			throw runtime_error("Failed to set the allocators");
	}
	~AllocatorsGuard() {
		rtcCleanup();
		rtcSetAllocators(0, 0);
	}
};

void check(bool condition, const char *what) { // must not allocate
	if (!condition)
		throw runtime_error(what);
}

// Two peer connections of the C API with a data channel between them. Messages are received with
// callbacks, or with rtcReceiveMessage() when polling.
class Link {
public:
	Link(bool polling = false) : mPolling(polling) {
		rtcConfiguration config = {};
		config.disableAutoNegotiation = true;
		for (int i = 0; i < 2; ++i) {
			mPeers[i].link = this;
			mPeers[i].pc = rtcCreatePeerConnection(&config);
			check(mPeers[i].pc >= 0, "Failed to create a peer connection");
			rtcSetUserPointer(mPeers[i].pc, &mPeers[i]);
		}
		mPeers[0].other = &mPeers[1];
		mPeers[1].other = &mPeers[0];

		for (auto &peer : mPeers) {
			rtcSetLocalDescriptionCallback(
			    peer.pc, [](int, const char *sdp, const char *type, void *ptr) {
				    rtcSetRemoteDescription(static_cast<Peer *>(ptr)->other->pc, sdp, type);
				    if (string(type) == "offer")
					    rtcSetLocalDescription(static_cast<Peer *>(ptr)->other->pc, "answer");
			    });
			rtcSetLocalCandidateCallback(
			    peer.pc, [](int, const char *cand, const char *mid, void *ptr) {
				    rtcAddRemoteCandidate(static_cast<Peer *>(ptr)->other->pc, cand, mid);
			    });
		}
		rtcSetDataChannelCallback(mPeers[1].pc, [](int, int dc, void *ptr) {
			static_cast<Peer *>(ptr)->link->open(*static_cast<Peer *>(ptr), dc);
		});

		int dc = rtcCreateDataChannel(mPeers[0].pc, "test");
		check(dc >= 0, "Failed to create a data channel");
		rtcSetOpenCallback(dc, [](int id, void *ptr) {
			static_cast<Peer *>(ptr)->link->open(*static_cast<Peer *>(ptr), id);
		});
		rtcSetLocalDescription(mPeers[0].pc, "offer");

		unique_lock lock(mMutex);
		check(mCondition.wait_for(lock, 10s, [&]() { return mPeers[0].dc && mPeers[1].dc; }),
		      "Data channel is not open");
	}

	~Link() {
		for (auto &peer : mPeers) {
			if (peer.dc)
				rtcDeleteDataChannel(peer.dc);
			rtcDeletePeerConnection(peer.pc);
		}
	}

	// Sends from a peer to the other, a negative size means a string of that length
	void send(int from, uint32_t seed, int size) {
		char data[MaxSize + 1];
		fill(data, seed, abs(size));
		data[abs(size)] = '\0';
		check(rtcSendMessage(mPeers[from].dc, data, size >= 0 ? size : -1) >= 0, "Failed to send");
	}

	void expect(int at, uint32_t seed, int size) {
		unique_lock lock(mMutex);
		mPeers[at].expected.push_back({seed, size});
	}

	void reserve(size_t count) {
		for (auto &peer : mPeers)
			peer.expected.reserve(count);
	}

	// Waits until all the expected messages arrived intact and in order
	void wait() {
		if (mPolling)
			poll();

		unique_lock lock(mMutex);
		check(mCondition.wait_for(lock, 20s,
		                          [&]() {
			                          return mBroken || all_of(begin(mPeers), end(mPeers), [](auto &p) {
				                                 return p.received == p.expected.size();
			                                 });
		                          }),
		      "Messages did not arrive");
		check(!mBroken, "A message arrived damaged or out of order");
		for (auto &peer : mPeers) {
			peer.expected.clear();
			peer.received = 0;
		}
	}

	// Leaves the messages for a peer in the queue of its channel until resume()
	void pause(int at) { rtcSetMessageCallback(mPeers[at].dc, 0); }

	void waitAvailable(int at, int amount) {
		const auto deadline = chrono::steady_clock::now() + 20s;
		while (rtcGetAvailableAmount(mPeers[at].dc) < amount) {
			check(chrono::steady_clock::now() < deadline, "Messages did not arrive");
			this_thread::sleep_for(1ms);
		}
	}

	void resume(int at) { listen(mPeers[at].dc); }

	static const int MaxSize = 100000;

private:
	struct Expected {
		uint32_t seed;
		int size;
	};

	struct Peer {
		Link *link = 0;
		Peer *other = 0;
		int pc = 0;
		int dc = 0;
		vector<Expected> expected;
		size_t received = 0;
	};

	// Never writes zeros, so that the data can be a string
	static void fill(char *data, uint32_t seed, int size) {
		for (int i = 0; i < size; ++i)
			data[i] = char(1 + (seed * 31 + uint32_t(i)) % 255);
	}

	static void listen(int dc) {
		rtcSetMessageCallback(dc, [](int, const char *data, int size, void *ptr) {
			auto *peer = static_cast<Peer *>(ptr);
			peer->link->receive(*peer, data, size);
		});
	}

	void open(Peer &peer, int dc) {
		rtcSetUserPointer(dc, &peer);
		if (!mPolling)
			listen(dc);

		unique_lock lock(mMutex);
		peer.dc = dc;
		mCondition.notify_all();
	}

	// Receives until all the expected messages arrived
	void poll() {
		const auto deadline = chrono::steady_clock::now() + 20s;
		while (!mBroken && any_of(begin(mPeers), end(mPeers),
		                          [](auto &p) { return p.received < p.expected.size(); })) {
			check(chrono::steady_clock::now() < deadline, "Messages did not arrive");
			bool idle = true;
			for (auto &peer : mPeers)
				while (receiveNext(peer))
					idle = false;

			if (idle)
				this_thread::sleep_for(50us);
		}
	}

	bool receiveNext(Peer &peer) {
		static char buffer[MaxSize + 1];
		// Neither asking for the size nor a too small buffer removes the message
		int expected = 0;
		int ret = rtcReceiveMessage(peer.dc, 0, &expected);
		if (ret == RTC_ERR_NOT_AVAIL)
			return false;

		check(ret == RTC_ERR_SUCCESS, "Failed to get the size of a message");
		if (expected != 0) {
			int size = abs(expected) - 1;
			check(rtcReceiveMessage(peer.dc, buffer, &size) == RTC_ERR_TOO_SMALL,
			      "Received a message in a too small buffer");
			check(size == expected, "Wrong size for a too small buffer");
		}
		int size = abs(expected);
		check(rtcReceiveMessage(peer.dc, buffer, &size) == RTC_ERR_SUCCESS, "Failed to receive");
		receive(peer, buffer, size);
		return true;
	}

	void receive(Peer &peer, const char *data, int size) {
		static thread_local char reference[MaxSize + 1];
		unique_lock lock(mMutex);
		if (peer.received < peer.expected.size()) {
			const auto [seed, expectedSize] = peer.expected[peer.received];
			fill(reference, seed, abs(expectedSize));
			reference[abs(expectedSize)] = '\0';
			// The size of a string is negative and counts the terminator
			const int length = expectedSize >= 0 ? expectedSize : -expectedSize + 1;
			if (size != (expectedSize >= 0 ? length : -length) ||
			    memcmp(data, reference, size_t(length)) != 0)
				mBroken = true;
		} else {
			mBroken = true;
		}
		++peer.received;
		mCondition.notify_all();
	}

	const bool mPolling;
	Peer mPeers[2];
	bool mBroken = false;
	mutex mMutex;
	condition_variable mCondition;
};

// Returns the number of allocations while sending messages, with up to batch of them on their way
size_t countAllocations(Link &link, int from, int size, uint32_t count, uint32_t batch) {
	const size_t before = newCount;
	for (uint32_t i = 0; i < count; ++i) {
		link.expect(1 - from, i, size);
		link.send(from, i, size);
		if ((i + 1) % batch == 0)
			link.wait();
	}
	link.wait();
	return newCount - before;
}

} // namespace

static TestResult testSteadyTraffic(bool polling) {
	try {
		rtcInitLogger(RTC_LOG_WARNING, nullptr);

#if RTC_REPLACE_OPERATOR_NEW
		AllocatorsGuard guard;
#endif
		size_t before = newCount;
		Link link(polling);
		if (newCount == before) {
			// A DLL doesn't use the operator new of the program
			cout << "Allocations of the library can't be counted, skipping" << endl;
			return TestResult(true);
		}

		// Bursts of all sizes, which need more messages than are kept for reuse
		const int sizes[] = {1,    100,  1140,  -1,    -100, -1139, 1500,
		                     1501, 1502, -1500, -1501, 0,    5000,  70000};
		link.reserve(2000);
		for (int round = 0; round < 3; ++round) {
			for (uint32_t i = 0; i < 2000; ++i) {
				const int size = sizes[i % (sizeof(sizes) / sizeof(sizes[0]))];
				for (int from = 0; from < 2; ++from) {
					link.expect(1 - from, i, size);
					link.send(from, i, size);
				}
			}
			link.wait();
		}
		this_thread::sleep_for(500ms); // let the last acknowledgements pass

		ostringstream errors;
		const uint32_t count = 500;
		for (int size : {0, 1, 100, 1140, -1, -100, -1139}) {
			for (uint32_t batch : {1, 16}) {
				for (int from = 0; from < 2; ++from) {
					countAllocations(link, from, size, 100, batch); // warm up
					const size_t allocations = countAllocations(link, from, size, count, batch);
					if (allocations > 0 && !NO_REUSE)
						errors << double(allocations) / count << " allocations per "
						       << (size >= 0 ? "binary" : "string") << " message of " << abs(size)
						       << " bytes from peer " << from + 1 << " in batches of " << batch
						       << "; ";
				}
			}
		}
		if (!errors.str().empty())
			return TestResult(false, errors.str());

		return TestResult(true);
	} catch (const exception &e) {
		return TestResult(false, e.what());
	}
}

TestResult test_capi_steady_traffic_allocations() { return testSteadyTraffic(false); }

TestResult test_capi_polling_allocations() { return testSteadyTraffic(true); }

// Small messages waiting in a queue must not each take the memory of a full packet
TestResult test_capi_backlog_memory() {
	try {
		rtcInitLogger(RTC_LOG_WARNING, nullptr);

#if RTC_REPLACE_OPERATOR_NEW
		AllocatorsGuard guard;
#endif
		size_t before = newCount;
		Link link;
		if (newCount == before) {
			cout << "Allocations of the library can't be counted, skipping" << endl;
			return TestResult(true);
		}

		const int size = 10;
		const uint32_t count = 1000; // less than the queue takes
		link.reserve(count);
		link.pause(1);
		const size_t usedBefore = usedBytes;
		for (uint32_t i = 0; i < count; ++i) {
			link.expect(1, i, size);
			link.send(0, i, size);
		}
		link.waitAvailable(1, int(count) * size);
		this_thread::sleep_for(200ms); // let the last acknowledgements pass
		const size_t used = usedBytes;
		const size_t bytes = used > usedBefore ? (used - usedBefore) / count : 0;
		link.resume(1);
		link.wait();

		// Includes the memory kept for reuse, about 450 bytes per message here
		cout << "Memory per waiting message: " << bytes << endl;
		check(bytes < 1000, "Small messages in a backlog take too much memory");
		return TestResult(true);
	} catch (const exception &e) {
		return TestResult(false, e.what());
	}
}

TestResult test_capi_allocators() {
	try {
		rtcInitLogger(RTC_LOG_ERROR, nullptr);

		rtcCleanup();
		check(rtcSetAllocators(countingMalloc, 0) == RTC_ERR_INVALID, "Set without free");
		check(rtcSetAllocators(0, countingFree) == RTC_ERR_INVALID, "Set without malloc");

		constexpr int Rounds = 10;
		size_t first = 0;
		for (int round = 0; round < Rounds; ++round) {
			{
				AllocatorsGuard guard;
				const size_t before = mallocCount;
				{
					Link link;
					check(rtcSetAllocators(0, 0) == RTC_ERR_FAILURE, "Set while initialized");
					for (uint32_t i = 0; i < 1000; ++i) {
						const int size = i % 10 ? 100 : 5000;
						link.expect(1, i, size);
						link.send(0, i, size);
					}
					link.wait();
				}
				cout << "Allocations with the replaced functions: " << mallocCount - before << endl;
#if RTC_REPLACE_OPERATOR_NEW
				check(mallocCount > before, "The replaced functions are not used");
#endif
			}
			// Global objects stay allocated, and the cleanup thread may still be freeing its last blocks,
			// so the count varies slightly. A leak would add at least one block per round.
			const size_t current = mallocCount - freeCount;
			if (round == 0)
				first = current;
			else if (round == Rounds - 1)
				check(current < first + Rounds / 2, "Memory of the replaced functions leaked");
		}
		return TestResult(true);
	} catch (const exception &e) {
		return TestResult(false, e.what());
	}
}
