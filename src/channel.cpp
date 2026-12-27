/**
 * Copyright (c) 2019-2021 Paul-Louis Ageneau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "channel.hpp"

#include "impl/channel.hpp"
#include "impl/internals.hpp"
#include "impl/messagepool.hpp"

namespace rtc {

Channel::~Channel() { impl()->resetCallbacks(); }

Channel::Channel(impl_ptr<impl::Channel> impl) : CheshireCat<impl::Channel>(std::move(impl)) {}

bool Channel::sendString(const char *data, size_t size) { return send(string(data, size)); }

size_t Channel::maxMessageSize() const { return 0; }

size_t Channel::bufferedAmount() const { return impl()->bufferedAmount; }

void Channel::onOpen(std::function<void()> callback) { impl()->openCallback = callback; }

void Channel::onClosed(std::function<void()> callback) { impl()->closedCallback = callback; }

void Channel::onError(std::function<void(string error)> callback) {
	impl()->errorCallback = callback;
}

void Channel::onMessage(std::function<void(message_variant data)> callback) {
	if (callback)
		impl()->messageCallback = [callback = std::move(callback)](message_ptr message) {
			callback(impl::take_variant(std::move(message)));
		};
	else
		impl()->messageCallback = nullptr;

	impl()->flushPendingMessages();
}

void Channel::onMessage(std::function<void(binary data)> binaryCallback,
                        std::function<void(string data)> stringCallback) {
	onMessage([binaryCallback, stringCallback](variant<binary, string> data) {
		std::visit(overloaded{binaryCallback, stringCallback}, std::move(data));
	});
}

void Channel::onMessageData(std::function<void(const byte *data, size_t size)> binaryCallback,
                            std::function<void(const char *data, size_t size)> stringCallback) {
	impl()->messageCallback = [binaryCallback = std::move(binaryCallback),
	                           stringCallback = std::move(stringCallback)](message_ptr message) {
		if (message->type == Message::String) {
			const size_t size = message->size();
			message->push_back(byte(0)); // terminate the string
			stringCallback(reinterpret_cast<const char *>(message->data()), size);
		} else {
			binaryCallback(message->data(), message->size());
		}
	};
	impl()->flushPendingMessages();
}

void Channel::onBufferedAmountLow(std::function<void()> callback) {
	impl()->bufferedAmountLowCallback = callback;
}

void Channel::setBufferedAmountLowThreshold(size_t amount) {
	impl()->bufferedAmountLowThreshold = amount;
}

void Channel::resetCallbacks() { impl()->resetCallbacks(); }

optional<message_variant> Channel::receive() { return impl()->receive(); }

optional<message_variant> Channel::peek() { return impl()->peek(); }

bool Channel::receiveData(
    const std::function<bool(const byte *data, size_t size)> &binaryCallback,
    const std::function<bool(const char *data, size_t size)> &stringCallback) {
	return impl()->receiveData(binaryCallback, stringCallback);
}

size_t Channel::availableAmount() const { return impl()->availableAmount(); }

void Channel::onAvailable(std::function<void()> callback) { impl()->availableCallback = callback; }

} // namespace rtc
