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
#include <exception>

using namespace rtc;
using namespace std;

// The library can be initialized after an attempt that failed halfway
TestResult test_init_after_failure() {
	InitLogger(LogLevel::None); // failures are expected
	Cleanup().get();

	bool failed = false;
	SctpSettings settings;
	settings.heartbeatInterval = chrono::hours(24 * 365); // too long
	SetSctpSettings(settings);
	try {
		Preload();
	} catch (const exception &) {
		failed = true;
	}
	SetSctpSettings({});
	if (!failed) {
		Cleanup().get();
		return TestResult(false, "Initialized with invalid settings");
	}

	try {
		Preload();
		Cleanup().get();
	} catch (const exception &e) {
		return TestResult(false, string("Failed to initialize again: ") + e.what());
	}
	return TestResult(true);
}
