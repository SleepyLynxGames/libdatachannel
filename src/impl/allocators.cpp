/**
 * Copyright (c) 2026 SleepyLynx Games
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "allocators.hpp"

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <new>

namespace rtc::impl {

namespace {

// Never freed, as memory allocated with replaced functions refers to them
struct Node {
	Allocators allocators;
	const Node *next;
};

constexpr Node DefaultNode = {{nullptr, nullptr}, nullptr};
std::atomic<const Node *> CurrentNode = &DefaultNode;

} // namespace

Allocators getAllocators() { return CurrentNode.load()->allocators; }

void setAllocators(Allocators allocators) {
	// Requires calls to be serialized
	static const Node *nodes = &DefaultNode;
	const Node *node = nodes;
	while (node && (node->allocators.mallocFunc != allocators.mallocFunc ||
	                node->allocators.freeFunc != allocators.freeFunc))
		node = node->next;

	if (!node) {
		auto *memory = std::malloc(sizeof(Node));
		if (!memory)
			throw std::bad_alloc();

		node = nodes = new (memory) Node{allocators, nodes};
	}
	CurrentNode = node;
}

#if RTC_REPLACE_OPERATOR_NEW

namespace {

// Each block starts with its allocator, so it is freed with the matching function even if the
// functions were replaced meanwhile. The offset keeps the alignment.
constexpr size_t HeaderSize = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
static_assert(HeaderSize >= sizeof(const Node *));

void *allocate(size_t size) {
	if (size > std::numeric_limits<size_t>::max() - HeaderSize)
		throw std::bad_alloc();

	while (true) {
		const Node *node = CurrentNode.load();
		auto *mallocFunc = node->allocators.mallocFunc;
		if (void *memory = mallocFunc ? mallocFunc(size + HeaderSize)
		                              : std::malloc(size + HeaderSize)) {
			*static_cast<const Node **>(memory) = node;
			return static_cast<byte *>(memory) + HeaderSize;
		}

		if (auto handler = std::get_new_handler())
			handler();
		else
			throw std::bad_alloc();
	}
}

void deallocate(void *ptr) noexcept {
	if (!ptr)
		return;

	void *memory = static_cast<byte *>(ptr) - HeaderSize;
	const Node *node = *static_cast<const Node **>(memory);
	if (auto *freeFunc = node->allocators.freeFunc)
		freeFunc(memory);
	else
		std::free(memory);
}

} // namespace

#endif

} // namespace rtc::impl

#if RTC_REPLACE_OPERATOR_NEW

// The default array and nothrow versions call these. The versions for over-aligned types are
// separate, and the library doesn't need them.
void *operator new(std::size_t size) { return rtc::impl::allocate(size); }
void operator delete(void *ptr) noexcept { rtc::impl::deallocate(ptr); }
void operator delete(void *ptr, std::size_t) noexcept { rtc::impl::deallocate(ptr); }

#endif
