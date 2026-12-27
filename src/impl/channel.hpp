/**
 * Copyright (c) 2019-2021 Paul-Louis Ageneau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef RTC_IMPL_CHANNEL_H
#define RTC_IMPL_CHANNEL_H

#include "common.hpp"
#include "message.hpp"

#include <atomic>
#include <functional>
#include <mutex>

namespace rtc::impl {

struct Channel {
	virtual optional<message_ptr> pop() = 0;
	virtual optional<message_ptr> front() = 0; // the message pop() would return
	optional<message_variant> receive();
	optional<message_variant> peek();
	bool receiveData(const std::function<bool(const byte *data, size_t size)> &binaryCallback,
	                 const std::function<bool(const char *data, size_t size)> &stringCallback);
	virtual size_t availableAmount() const = 0;

	virtual void triggerOpen();
	virtual void triggerClosed();
	virtual void triggerError(string error);
	virtual void triggerAvailable(size_t count);
	virtual void triggerBufferedAmount(size_t amount);

	virtual void flushPendingMessages();
	void resetOpenCallback();
	void resetCallbacks();

	synchronized_stored_callback<> openCallback;
	synchronized_stored_callback<> closedCallback;
	synchronized_stored_callback<string> errorCallback;
	synchronized_stored_callback<> availableCallback;
	synchronized_stored_callback<> bufferedAmountLowCallback;

	synchronized_callback<message_ptr> messageCallback;

	std::atomic<size_t> bufferedAmount = 0;
	std::atomic<size_t> bufferedAmountLowThreshold = 0;

protected:
	std::atomic<bool> mOpenTriggered = false;

	// Held across receive + callback so delivery order equals queue order, and so that receiveData()
	// removes the message it passed
	std::recursive_mutex mFlushMutex;
};

} // namespace rtc::impl

#endif
