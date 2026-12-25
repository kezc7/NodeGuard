// SPDX-License-Identifier: GPL-3.0-or-later
#include "NodeGuard/Config.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>

TEST_CASE("ConfigParser defaults", "[Config]")
{
	const NodeGuard::Config cfg = NodeGuard::ParseConfigText("");
	CHECK(cfg.enabled == true);
	CHECK(cfg.cacheNegativeLookups == true);
	CHECK(cfg.hookDestructors == true);
	CHECK(cfg.hookExtendedSubclasses == true);
	CHECK(cfg.verifyParentChain == true);
	CHECK(cfg.positiveMaxFrameAge == 120);
	CHECK(cfg.negativeMaxFrameAge == 15);
	CHECK(cfg.verifyEveryN == 2048);
	CHECK(cfg.maxMismatchesBeforeDisable == 32);
	CHECK(cfg.statsLogIntervalSeconds == 60);
	CHECK(cfg.logLevel == 2);
}

TEST_CASE("ConfigParser parses valid INI with comments, whitespace, and case variants", "[Config]")
{
	constexpr const char* kIni = R"(
; leading comment
# hash comment
  [ GENERAL ]
  bEnabled = YES
  bCacheNegativeLookups = off # inline comment
  bHookDestructors = 0
  bHookExtendedSubclasses = True

[Safety]
  bVerifyParentChain = false ; inline comment
  uPositiveMaxFrameAge = 300
  uNegativeMaxFrameAge = 0
  uVerifyEveryN = 512
  uMaxMismatchesBeforeDisable = 10

[diagnostics]
  uStatsLogIntervalSeconds = 120
  uLogLevel = 1
)";

	const NodeGuard::Config cfg = NodeGuard::ParseConfigText(kIni);
	CHECK(cfg.enabled == true);
	CHECK(cfg.cacheNegativeLookups == false);
	CHECK(cfg.hookDestructors == false);
	CHECK(cfg.hookExtendedSubclasses == true);
	CHECK(cfg.verifyParentChain == false);
	CHECK(cfg.positiveMaxFrameAge == 300);
	CHECK(cfg.negativeMaxFrameAge == 0);
	CHECK(cfg.verifyEveryN == 512);
	CHECK(cfg.maxMismatchesBeforeDisable == 10);
	CHECK(cfg.statsLogIntervalSeconds == 120);
	CHECK(cfg.logLevel == 1);
}

TEST_CASE("ConfigParser clamps out-of-range values and ignores malformed lines", "[Config]")
{
	constexpr const char* kIni = R"(
[Safety]
malformed line without equals
uPositiveMaxFrameAge = 999999
uNegativeMaxFrameAge = 99999999999999999999999
uVerifyEveryN = not_a_number
uMaxMismatchesBeforeDisable = 50000

[Diagnostics]
uStatsLogIntervalSeconds = 7200
uLogLevel = 9
)";

	const NodeGuard::Config cfg = NodeGuard::ParseConfigText(kIni);
	CHECK(cfg.positiveMaxFrameAge == 3600);
	CHECK(cfg.negativeMaxFrameAge == 600);
	CHECK(cfg.verifyEveryN == 2048);  // fallback on parse error
	CHECK(cfg.maxMismatchesBeforeDisable == 10000);
	CHECK(cfg.statsLogIntervalSeconds == 3600);
	CHECK(cfg.logLevel == 4);
}

TEST_CASE("ConfigParser returns defaults for missing file", "[Config]")
{
	const auto              missing = std::filesystem::temp_directory_path() / "nodeguard_nonexistent_config_12345.ini";
	const NodeGuard::Config cfg = NodeGuard::LoadConfigFile(missing);
	CHECK(cfg.enabled == true);
	CHECK(cfg.positiveMaxFrameAge == 120);
	CHECK(cfg.logLevel == 2);
}
