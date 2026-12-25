// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "NodeGuard/Config.h"
#include "NodeGuard/Stats.h"

#include <cstddef>
#include <string_view>

namespace NodeGuard::Hooks
{
	struct InstallReport
	{
		bool        installed{ false };
		bool        isVR{ false };
		std::size_t vrSlotShift{ 0 };
		std::size_t coreVtablesPatched{ 0 };
		std::size_t extendedVtablesPatched{ 0 };
		std::size_t totalSlotsPatched{ 0 };
		std::size_t getObjectByNameSlotsPatched{ 0 };
		std::size_t mutatorSlotsPatched{ 0 };
		std::size_t destructorSlotsPatched{ 0 };
	};

	InstallReport Install(const Config& a_config);
	void          RegisterEventSinks();
	void          InvalidateAll(std::string_view a_reason);
	StatsSnapshot GetStats();
	void          LogStats(std::string_view a_reason);
	void          MaybeLogPeriodicStats();
}
