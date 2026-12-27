/**
 * Copyright (c) 2026 SleepyLynx Games
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "messagepool.hpp"

#include <cstddef>

// Reused memory would hide a use after free from the sanitizers
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_HWADDRESS__)
#define RTC_NO_MESSAGE_REUSE 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(hwaddress_sanitizer) ||                      \
    __has_feature(memory_sanitizer)
#define RTC_NO_MESSAGE_REUSE 1
#endif
#endif
#ifndef RTC_NO_MESSAGE_REUSE
#define RTC_NO_MESSAGE_REUSE 0
#endif

namespace rtc::impl {

struct MessagePool::Block {
	static constexpr size_t ControlSize = 96;

	// One more byte allows to terminate a string
	Block() { message.reserve(MaxMessageSize + 1); }

	bool isReusable() const {
		// The user might have moved the bytes out, or resized the message
		return message.capacity() > MaxMessageSize && message.capacity() <= 2 * MaxMessageSize;
	}

	alignas(std::max_align_t) byte control[ControlSize]; // of the shared_ptr
	Message message{size_t(0)};
	Block *next = nullptr;
};

// Places the control block of the shared_ptr in the block. It is the last part in use, so its
// deallocation releases the block.
template <typename T> struct MessagePool::ControlAllocator {
	using value_type = T;

	explicit ControlAllocator(Block *block) : block(block) {}
	template <typename U>
	ControlAllocator(const ControlAllocator<U> &other) : block(other.block) {}

	T *allocate(size_t) noexcept {
		static_assert(sizeof(T) <= Block::ControlSize && alignof(T) <= alignof(std::max_align_t));
		return reinterpret_cast<T *>(block->control);
	}

	void deallocate(T *, size_t) noexcept { MessagePool::Instance().release(block); }

	template <typename U> bool operator==(const ControlAllocator<U> &other) const {
		return block == other.block;
	}
	template <typename U> bool operator!=(const ControlAllocator<U> &other) const {
		return block != other.block;
	}

	Block *block;
};

MessagePool &MessagePool::Instance() {
	static auto *instance = new MessagePool; // messages can outlive static objects
	return *instance;
}

void MessagePool::start() { mStarted = !RTC_NO_MESSAGE_REUSE; }

void MessagePool::stop() {
	mStarted = false;
	for (auto &list : mLists) {
		std::lock_guard lock(list.mutex);
		while (auto *block = list.head) {
			list.head = block->next;
			destroy(block);
		}
		list.count = 0;
	}
}

message_ptr MessagePool::make(const byte *data, size_t size, Message::Type type,
                              unsigned int stream) {
	if (size > MaxMessageSize || !mStarted)
		return make_message(data, data + size, type, stream);

	auto *block = take();
	if (!block)
		block = create();
	if (!block)
		return make_message(data, data + size, type, stream);

	auto &message = block->message;
	message.assign(data, data + size); // can't throw, the capacity is sufficient
	message.type = type;
	message.stream = stream;
	message.dscp = 0;

	auto reset = [](Message *message) {
		message->reliability.reset();
		message->frameInfo.reset();
	};
	return message_ptr(&message, reset, ControlAllocator<Message>(block));
}

size_t MessagePool::ThreadIndex() {
	static std::atomic<size_t> threadsCount = 0;
	static thread_local const size_t index = threadsCount++ % ListsCount;
	return index;
}

MessagePool::Block *MessagePool::take() {
	const size_t index = ThreadIndex();
	for (size_t i = 0; i < ListsCount; ++i) {
		auto &list = mLists[(index + i) % ListsCount];
		if (list.count == 0)
			continue;

		std::lock_guard lock(list.mutex);
		if (auto *block = list.head) {
			list.head = block->next;
			--list.count;
			return block;
		}
	}
	return nullptr;
}

MessagePool::Block *MessagePool::create() {
	if (mBlocksCount.fetch_add(1) >= MaxBlocks) {
		--mBlocksCount;
		return nullptr;
	}
	try {
		return new Block;
	} catch (...) {
		--mBlocksCount;
		throw;
	}
}

void MessagePool::destroy(Block *block) noexcept {
	delete block;
	--mBlocksCount;
}

void MessagePool::release(Block *block) noexcept {
	if (block->isReusable()) {
		auto &list = mLists[ThreadIndex()];
		std::lock_guard lock(list.mutex);
		if (mStarted) { // checked with the mutex locked, so stop() doesn't miss the block
			block->next = list.head;
			list.head = block;
			++list.count;
			return;
		}
	}
	destroy(block);
}

message_ptr make_pooled_message(const byte *data, size_t size, Message::Type type,
                                unsigned int stream) {
	return MessagePool::Instance().make(data, size, type, stream);
}

message_variant take_variant(message_ptr message) {
	// The same control message may be forwarded into multiple Tracks. A small message is copied if it
	// has the capacity of a pooled one, so the user doesn't keep the excess and the pool the message.
	if (message->type == Message::Control ||
	    (message->size() <= MessagePool::MaxMessageSize &&
	     message->capacity() > MessagePool::MaxMessageSize))
		return to_variant(*message);

	return to_variant(std::move(*message));
}

} // namespace rtc::impl
