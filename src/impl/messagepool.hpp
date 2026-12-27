/**
 * Copyright (c) 2026 SleepyLynx Games
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef RTC_IMPL_MESSAGE_POOL_H
#define RTC_IMPL_MESSAGE_POOL_H

#include "common.hpp"
#include "message.hpp"

#include <array>
#include <atomic>
#include <mutex>

namespace rtc::impl {

// Keeps released messages of up to MaxMessageSize bytes for reuse, each with its reference count and
// the memory of its bytes, so steady traffic of small messages doesn't allocate.
//
// At most MaxBlocks messages, in use or kept, are from the pool. Each takes the memory of the largest
// one, so further messages in a backlog are allocated with their own size instead.
//
// Messages may be released on any thread, and after the cleanup. They are only kept between start()
// and stop().
class MessagePool final {
public:
	static constexpr size_t MaxMessageSize = 1500; // fits a packet
	static constexpr size_t MaxBlocks = 256;       // about 450 KB in total

	static MessagePool &Instance();

	MessagePool(const MessagePool &) = delete;
	MessagePool &operator=(const MessagePool &) = delete;
	MessagePool(MessagePool &&) = delete;
	MessagePool &operator=(MessagePool &&) = delete;

	void start();
	void stop(); // frees the kept messages

	message_ptr make(const byte *data, size_t size, Message::Type type, unsigned int stream);

private:
	struct Block;
	template <typename T> struct ControlAllocator;

	// Threads prefer different lists, so they rarely wait for each other
	static constexpr size_t ListsCount = 8;
	struct List {
		std::mutex mutex;
		Block *head = nullptr;
		std::atomic<size_t> count = 0;  // written with the mutex locked
		std::array<byte, 128> padding; // keeps the mutexes in different cache lines
	};

	MessagePool() = default;
	~MessagePool() = default;

	static size_t ThreadIndex();

	Block *take();   // null if empty
	Block *create(); // null if there are MaxBlocks
	void destroy(Block *block) noexcept;
	void release(Block *block) noexcept;

	std::array<List, ListsCount> mLists;
	std::atomic<size_t> mBlocksCount = 0; // in use or kept
	std::atomic<bool> mStarted = false;
};

// Makes a message with a copy of the data, reusing a released one if possible
message_ptr make_pooled_message(const byte *data, size_t size,
                                Message::Type type = Message::Binary, unsigned int stream = 0);

// Converts a received message, moving its bytes out if possible
message_variant take_variant(message_ptr message);

} // namespace rtc::impl

#endif
