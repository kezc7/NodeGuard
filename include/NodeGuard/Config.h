// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace NodeGuard
{
	struct Config
	{
		// [General]
		bool enabled{ true };
		bool cacheNegativeLookups{ true };
		bool hookDestructors{ true };
		bool hookExtendedSubclasses{ true };

		// [Safety]
		bool          verifyParentChain{ true };
		std::uint32_t positiveMaxFrameAge{ 120 };         // 0 = same-frame only, max 3600
		std::uint32_t negativeMaxFrameAge{ 15 };          // 0 = same-frame only, max 600
		std::uint32_t verifyEveryN{ 2048 };               // 0 = disabled, max 1000000
		std::uint32_t maxMismatchesBeforeDisable{ 32 };   // 0 = never auto-disable, max 10000

		// [Diagnostics]
		std::uint32_t statsLogIntervalSeconds{ 60 };      // 0 = load/save/shutdown only, max 3600
		std::uint32_t logLevel{ 2 };                      // 0=trace, 1=debug, 2=info, 3=warn, 4=error
	};

	[[nodiscard]] Config ParseConfigText(std::string_view a_text);
	[[nodiscard]] Config LoadConfigFile(const std::filesystem::path& a_path);
}
