/**
 * Copyright (c) 2026 SleepyLynx Games
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "rtc/rtc.hpp"
#include "test.hpp"

#include <chrono>
#include <string>
#include <thread>

using namespace rtc;
using namespace std;
using namespace chrono_literals;

// Channel::receiveData() removes the message it passed only if the callback returns true
TestResult test_receive_data() {
	InitLogger(LogLevel::Warning);

	Configuration config;
	config.disableAutoNegotiation = true;
	PeerConnection pc1(config);
	PeerConnection pc2(config);

	pc1.onLocalDescription([&pc2](Description sdp) {
		pc2.setRemoteDescription(string(sdp));
		pc2.setLocalDescription(); // Make the answer
	});
	pc1.onLocalCandidate(
	    [&pc2](Candidate candidate) { pc2.addRemoteCandidate(string(candidate)); });
	pc2.onLocalDescription([&pc1](Description sdp) { pc1.setRemoteDescription(string(sdp)); });
	pc2.onLocalCandidate(
	    [&pc1](Candidate candidate) { pc1.addRemoteCandidate(string(candidate)); });

	DataChannelInit init;
	init.negotiated = true;
	init.id = 1;
	auto dc1 = pc1.createDataChannel("test", init);
	auto dc2 = pc2.createDataChannel("test", init);
	pc1.setLocalDescription();

	const auto waitFor = [](auto condition) {
		const auto deadline = chrono::steady_clock::now() + 10s;
		while (!condition()) {
			if (chrono::steady_clock::now() > deadline)
				return false;
			this_thread::sleep_for(10ms);
		}
		return true;
	};
	if (!waitFor([&]() { return dc1->isOpen() && dc2->isOpen(); }))
		return TestResult(false, "DataChannel is not open");

	string received;
	bool remove = true;
	const auto receive = [&]() {
		return dc2->receiveData(
		    [&](const byte *data, size_t size) {
			    received = "binary " + string(reinterpret_cast<const char *>(data), size);
			    return remove;
		    },
		    [&](const char *data, size_t size) {
			    received = "string " + string(data, size);
			    return remove;
		    });
	};
	if (receive())
		return TestResult(false, "Received without a message");

	const string first = "first";
	dc1->send(reinterpret_cast<const byte *>(first.data()), first.size());
	dc1->send("second");
	dc1->send("third");
	if (!waitFor([&]() { return dc2->availableAmount() == 16; }))
		return TestResult(false, "Messages did not arrive");

	remove = false;
	if (!receive() || received != "binary first" || dc2->availableAmount() != 16)
		return TestResult(false, "The message was not kept");

	remove = true;
	if (!receive() || received != "binary first" || dc2->availableAmount() != 11)
		return TestResult(false, "The message was not removed");

	// If the callback receives the message itself, the next one must not be removed instead
	dc2->receiveData([](const byte *, size_t) { return true; },
	                 [&](const char *, size_t) {
		                 dc2->receive();
		                 return true;
	                 });
	if (!receive() || received != "string third")
		return TestResult(false, "A message was removed without being received");

	if (receive())
		return TestResult(false, "Received more messages than were sent");

	return TestResult(true);
}
