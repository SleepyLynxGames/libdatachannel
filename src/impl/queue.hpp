/**
 * Copyright (c) 2019 Paul-Louis Ageneau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef RTC_IMPL_QUEUE_H
#define RTC_IMPL_QUEUE_H

#include "common.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <utility>
#include <vector>

namespace rtc::impl {

template <typename T> class Queue {
public:
	using amount_function = std::function<size_t(const T &element)>;

	Queue(size_t limit = 0, // elements (0 means no limit)
	      amount_function func = nullptr);
	~Queue();

	void stop();
	bool running() const;
	bool empty() const;
	bool full() const;
	size_t size() const;   // elements
	size_t amount() const; // amount
	void push(T element);
	bool tryPush(T element);
	optional<T> pop();
	optional<T> peek();
	optional<T> exchange(T element);

private:
	void append(T element);

	// A larger ring is freed when the queue gets empty
	static constexpr size_t MaxKeptCapacity = 1024;

	const size_t mLimit;
	size_t mAmount;
	std::vector<T> mRing; // keeps its capacity, so passing elements doesn't allocate
	size_t mFront = 0;    // index of the first element
	size_t mSize = 0;
	std::condition_variable mPushCondition;
	amount_function mAmountFunction;
	bool mStopping = false;

	mutable std::mutex mMutex;
};

template <typename T>
Queue<T>::Queue(size_t limit, amount_function func) : mLimit(limit), mAmount(0) {
	mAmountFunction = func ? func : []([[maybe_unused]] const T &element) -> size_t { return 1; };
}

template <typename T> Queue<T>::~Queue() { stop(); }

template <typename T> void Queue<T>::stop() {
	std::lock_guard lock(mMutex);
	mStopping = true;
	mPushCondition.notify_all();
}

template <typename T> bool Queue<T>::running() const {
	std::lock_guard lock(mMutex);
	return mSize > 0 || !mStopping;
}

template <typename T> bool Queue<T>::empty() const {
	std::lock_guard lock(mMutex);
	return mSize == 0;
}

template <typename T> bool Queue<T>::full() const {
	std::lock_guard lock(mMutex);
	return mLimit > 0 && mSize >= mLimit;
}

template <typename T> size_t Queue<T>::size() const {
	std::lock_guard lock(mMutex);
	return mSize;
}

template <typename T> size_t Queue<T>::amount() const {
	std::lock_guard lock(mMutex);
	return mAmount;
}

template <typename T> void Queue<T>::push(T element) {
	std::unique_lock lock(mMutex);
	mPushCondition.wait(lock, [this]() { return mLimit == 0 || mSize < mLimit || mStopping; });
	if (mStopping)
		return;

	append(std::move(element));
}

template <typename T> bool Queue<T>::tryPush(T element) {
	std::unique_lock lock(mMutex);
	if ((mLimit > 0 && mSize >= mLimit) || mStopping)
		return false;

	append(std::move(element));
	return true;
}

template <typename T> optional<T> Queue<T>::pop() {
	std::unique_lock lock(mMutex);
	if (mSize == 0)
		return nullopt;

	auto &front = mRing[mFront];
	mAmount -= mAmountFunction(front);
	optional<T> element{std::exchange(front, T())};
	mFront = (mFront + 1) % mRing.size();
	if (--mSize == 0 && mRing.size() > MaxKeptCapacity) {
		mRing = std::vector<T>();
		mFront = 0;
	}
	mPushCondition.notify_one();
	return element;
}

template <typename T> optional<T> Queue<T>::peek() {
	std::unique_lock lock(mMutex);
	return mSize > 0 ? std::make_optional(mRing[mFront]) : nullopt;
}

template <typename T> optional<T> Queue<T>::exchange(T element) {
	std::unique_lock lock(mMutex);
	if (mSize == 0)
		return nullopt;

	std::swap(mRing[mFront], element);
	return std::make_optional(std::move(element));
}

template <typename T> void Queue<T>::append(T element) {
	// Requires mMutex to be locked
	if (mSize == mRing.size()) {
		std::vector<T> ring(mSize > 0 ? mSize * 2 : 4);
		for (size_t i = 0; i < mSize; ++i)
			ring[i] = std::move(mRing[(mFront + i) % mSize]);

		mRing = std::move(ring);
		mFront = 0;
	}

	mAmount += mAmountFunction(element);
	mRing[(mFront + mSize) % mRing.size()] = std::move(element);
	++mSize;
}

} // namespace rtc::impl

#endif
