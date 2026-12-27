/**
 * Copyright (c) 2019-2021 Paul-Louis Ageneau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "channel.hpp"
#include "internals.hpp"
#include "messagepool.hpp"

namespace rtc::impl {

optional<message_variant> Channel::receive() {
	std::lock_guard lock(mFlushMutex);
	auto next = pop();
	return next ? std::make_optional(take_variant(std::move(*next))) : nullopt;
}

optional<message_variant> Channel::peek() {
	std::lock_guard lock(mFlushMutex);
	auto next = front();
	return next ? std::make_optional(to_variant(**next)) : nullopt;
}

bool Channel::receiveData(
    const std::function<bool(const byte *data, size_t size)> &binaryCallback,
    const std::function<bool(const char *data, size_t size)> &stringCallback) {
	std::lock_guard lock(mFlushMutex);
	auto next = front();
	if (!next)
		return false;

	const Message &message = **next;
	const bool remove =
	    message.type == Message::String
	        ? stringCallback(reinterpret_cast<const char *>(message.data()), message.size())
	        : binaryCallback(message.data(), message.size());
	if (remove && front() == next) // the callback might have received the message itself
		pop();

	return true;
}

void Channel::triggerOpen() {
	mOpenTriggered = true;
	try {
		openCallback();
	} catch (const std::exception &e) {
		PLOG_WARNING << "Uncaught exception in callback: " << e.what();
	}
	flushPendingMessages();
}

void Channel::triggerClosed() {
	try {
		closedCallback();
	} catch (const std::exception &e) {
		PLOG_WARNING << "Uncaught exception in callback: " << e.what();
	}
}

void Channel::triggerError(string error) {
	try {
		errorCallback(std::move(error));
	} catch (const std::exception &e) {
		PLOG_WARNING << "Uncaught exception in callback: " << e.what();
	}
}

void Channel::triggerAvailable(size_t count) {
	if (count == 1) {
		try {
			availableCallback();
		} catch (const std::exception &e) {
			PLOG_WARNING << "Uncaught exception in callback: " << e.what();
		}
	}

	flushPendingMessages();
}

void Channel::triggerBufferedAmount(size_t amount) {
	size_t previous = bufferedAmount.exchange(amount);
	size_t threshold = bufferedAmountLowThreshold.load();
	if (previous > threshold && amount <= threshold) {
		try {
			bufferedAmountLowCallback();
		} catch (const std::exception &e) {
			PLOG_WARNING << "Uncaught exception in callback: " << e.what();
		}
	}
}

void Channel::flushPendingMessages() {
	if (!mOpenTriggered)
		return;

	std::lock_guard lock(mFlushMutex);
	while (messageCallback) {
		auto next = pop();
		if (!next)
			break;

		try {
			messageCallback(std::move(*next));
		} catch (const std::exception &e) {
			PLOG_WARNING << "Uncaught exception in callback: " << e.what();
		}
	}
}

void Channel::resetOpenCallback() {
	mOpenTriggered = false;
	openCallback = nullptr;
}

void Channel::resetCallbacks() {
	mOpenTriggered = false;
	openCallback = nullptr;
	closedCallback = nullptr;
	errorCallback = nullptr;
	availableCallback = nullptr;
	bufferedAmountLowCallback = nullptr;
	messageCallback = nullptr;
}

} // namespace rtc::impl
