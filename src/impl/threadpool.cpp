/**
 * Copyright (c) 2020 Paul-Louis Ageneau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "threadpool.hpp"
#include "utils.hpp"

#include <algorithm>

namespace rtc::impl {

ThreadPool &ThreadPool::Instance() {
	static auto *instance = new ThreadPool;
	return *instance;
}

ThreadPool::ThreadPool() {}

ThreadPool::~ThreadPool() {}

int ThreadPool::count() const {
	std::unique_lock lock(mWorkersMutex);
	return int(mWorkers.size());
}

void ThreadPool::spawn(int count) {
	std::unique_lock lock(mWorkersMutex);
	while (count-- > 0)
		mWorkers.emplace_back(std::bind(&ThreadPool::run, this));
}

void ThreadPool::join() {
	{
		std::unique_lock lock(mMutex);
		mWaitingCondition.wait(lock, [&]() { return mBusyWorkers == 0; });
		mJoining = true;
		mTasksCondition.notify_all();
	}

	std::unique_lock lock(mWorkersMutex);
	for (auto &w : mWorkers)
		w.join();

	mWorkers.clear();

	mJoining = false;
}

void ThreadPool::clear() {
	std::unique_lock lock(mMutex);
	mTasks = std::vector<ScheduledTask>();
}

void ThreadPool::run() {
	utils::this_thread::set_name("RTC worker");
	++mBusyWorkers;
	scope_guard guard([&]() { --mBusyWorkers; });
	while (runOne()) {
	}
}

bool ThreadPool::runOne() {
	if (auto task = dequeue()) {
		try {
			task();
		} catch (const std::exception &e) {
			PLOG_WARNING << e.what();
		} catch (...) {
			PLOG_WARNING << "Unknown exception in a task";
		}
		return true;
	}
	return false;
}

void ThreadPool::post(Task task) noexcept { push(clock::now(), std::move(task)); }

void ThreadPool::push(clock::time_point time, Task task) {
	std::unique_lock lock(mMutex);
	mTasks.push_back({time, std::move(task)});
	std::push_heap(mTasks.begin(), mTasks.end(), std::greater<>());
	mTasksCondition.notify_one();
}

Task ThreadPool::dequeue() {
	std::unique_lock lock(mMutex);
	while (!mJoining) {
		std::optional<clock::time_point> time;
		if (!mTasks.empty()) {
			time = mTasks.front().time;
			if (*time <= clock::now()) {
				std::pop_heap(mTasks.begin(), mTasks.end(), std::greater<>());
				auto task = std::move(mTasks.back().task);
				mTasks.pop_back();
				return task;
			}
		}

		--mBusyWorkers;
		scope_guard guard([&]() { ++mBusyWorkers; });
		mWaitingCondition.notify_all();
		if (time)
			mTasksCondition.wait_until(lock, *time);
		else
			mTasksCondition.wait(lock);
	}
	return Task();
}

} // namespace rtc::impl
