/**
 * Copyright (c) 2026 SleepyLynx Games
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef RTC_IMPL_TASK_H
#define RTC_IMPL_TASK_H

#include "common.hpp"

#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>

namespace rtc::impl {

// Move-only alternative to std::function<void()>, which stores small callables without allocating
class Task final {
public:
	Task() = default;

	template <typename F,
	          typename = std::enable_if_t<!std::is_same_v<std::decay_t<F>, Task>>>
	Task(F &&func) {
		using T = std::decay_t<F>;
		if constexpr (sizeof(T) <= InlineSize && alignof(T) <= alignof(std::max_align_t) &&
		              std::is_nothrow_move_constructible_v<T>) {
			new (mStorage) T(std::forward<F>(func));
			mOperations = &InlineOperations<T>;
		} else {
			new (mStorage) T *(new T(std::forward<F>(func)));
			mOperations = &HeapOperations<T>;
		}
	}

	Task(Task &&other) noexcept { moveFrom(other); }
	Task &operator=(Task &&other) noexcept {
		if (this != &other) {
			reset();
			moveFrom(other);
		}
		return *this;
	}
	Task(const Task &) = delete;
	Task &operator=(const Task &) = delete;
	~Task() { reset(); }

	explicit operator bool() const { return mOperations != nullptr; }
	void operator()() { mOperations->invoke(mStorage); }

private:
	// Fits a member function pointer with its arguments: an object and a few values
	static constexpr size_t InlineSize = 80;

	struct Operations {
		void (*invoke)(void *storage);
		void (*move)(void *from, void *to); // also destroys from
		void (*destroy)(void *storage);
	};

	template <typename T>
	static constexpr Operations InlineOperations = {
	    [](void *storage) { (*static_cast<T *>(storage))(); },
	    [](void *from, void *to) {
		    new (to) T(std::move(*static_cast<T *>(from)));
		    static_cast<T *>(from)->~T();
	    },
	    [](void *storage) { static_cast<T *>(storage)->~T(); }};

	template <typename T>
	static constexpr Operations HeapOperations = {
	    [](void *storage) { (**static_cast<T **>(storage))(); },
	    [](void *from, void *to) { new (to) T *(*static_cast<T **>(from)); },
	    [](void *storage) { delete *static_cast<T **>(storage); }};

	void moveFrom(Task &other) noexcept {
		if (other.mOperations)
			other.mOperations->move(other.mStorage, mStorage);

		mOperations = std::exchange(other.mOperations, nullptr);
	}

	void reset() noexcept {
		if (auto *operations = std::exchange(mOperations, nullptr))
			operations->destroy(mStorage);
	}

	alignas(std::max_align_t) byte mStorage[InlineSize];
	const Operations *mOperations = nullptr;
};

} // namespace rtc::impl

#endif
