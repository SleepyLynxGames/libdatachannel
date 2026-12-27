/**
 * Copyright (c) 2026 SleepyLynx Games
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef RTC_IMPL_ALLOCATORS_H
#define RTC_IMPL_ALLOCATORS_H

#include "common.hpp"

namespace rtc::impl {

struct Allocators {
	rtcMallocFunc mallocFunc;
	rtcFreeFunc freeFunc;
};

// Both functions are null by default, for malloc() and free()
Allocators getAllocators();
void setAllocators(Allocators allocators);

} // namespace rtc::impl

#endif
