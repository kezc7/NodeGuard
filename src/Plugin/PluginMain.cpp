// SPDX-License-Identifier: GPL-3.0-or-later
#include "NodeGuard/Config.h"
#include "Plugin/NodeHooks.h"

#include <Windows.h>

namespace
{
	NodeGuard::Config g_config{};

	void ConfigAnchor() noexcept {}

	[[nodiscard]] spdlog::level::level_enum MapLogLevel(std::uint32_t a_level) noexcept
	{
		switch (a_level) {
		case 0:
			return spdlog::level::trace;
		case 1:
			return spdlog::level::debug;
		case 2:
			return spdlog::level::info;
		case 3:
			return spdlog::level::warn;
		case 4:
			return spdlog::level::err;
		default:
			return spdlog::level::info;
		}
	}

	void InitializeLog()
	{
		auto path = SKSE::log::log_directory();
		if (!path) {
			SKSE::stl::report_and_fail("NodeGuard: Failed to resolve SKSE log directory."sv);
		}
		*path /= "NodeGuard.log"sv;

		auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true);
		auto log = std::make_shared<spdlog::logger>("global log"s, std::move(sink));
		log->set_level(spdlog::level::info);
		log->flush_on(spdlog::level::info);

		spdlog::set_default_logger(std::move(log));
		spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v"s);
		logger::info("NodeGuard v1.0.0 (GPL-3.0-or-later)");
	}

	std::filesystem::path ResolveConfigPath()
	{
		HMODULE mod = nullptr;
		if (::GetModuleHandleExW(
				GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(&ConfigAnchor),
				&mod) &&
		    mod != nullptr) {
			std::array<wchar_t, MAX_PATH> dllPath{};
			const DWORD                   len = ::GetModuleFileNameW(mod, dllPath.data(), static_cast<DWORD>(dllPath.size()));
			if (len > 0 && len < dllPath.size()) {
				return std::filesystem::path{ dllPath.data(), dllPath.data() + len }.parent_path() / L"NodeGuard.ini";
			}
		}
		return std::filesystem::path{ L"Data\\SKSE\\Plugins\\NodeGuard.ini" };
	}

	void MessageHandler(SKSE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg) {
			return;
		}

		switch (a_msg->type) {
		case SKSE::MessagingInterface::kPostLoad: {
			const auto report = NodeGuard::Hooks::Install(g_config);
			if (report.installed) {
				logger::info(
					"Installed zero-trampoline vtable hooks: runtime={} vrShift=+{} coreVtables={} extVtables={} totalSlots={} (GetObjectByName={}, mutators={}, dtors={}).",
					report.isVR ? "VR" : (REL::Module::IsAE() ? "AE" : "SE"),
					report.vrSlotShift,
					report.coreVtablesPatched,
					report.extendedVtablesPatched,
					report.totalSlotsPatched,
					report.getObjectByNameSlotsPatched,
					report.mutatorSlotsPatched,
					report.destructorSlotsPatched);
			} else if (g_config.enabled) {
				logger::error("NodeGuard failed to patch any NiNode vtable slots.");
			}
			break;
		}
		case SKSE::MessagingInterface::kDataLoaded:
			NodeGuard::Hooks::RegisterEventSinks();
			break;
		case SKSE::MessagingInterface::kPreLoadGame:
			NodeGuard::Hooks::LogStats("kPreLoadGame");
			NodeGuard::Hooks::InvalidateAll("kPreLoadGame"sv);
			break;
		case SKSE::MessagingInterface::kPostLoadGame:
			NodeGuard::Hooks::InvalidateAll("kPostLoadGame"sv);
			break;
		case SKSE::MessagingInterface::kNewGame:
			NodeGuard::Hooks::InvalidateAll("kNewGame"sv);
			break;
		case SKSE::MessagingInterface::kSaveGame:
			NodeGuard::Hooks::LogStats("kSaveGame");
			break;
		default:
			break;
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	if (!a_skse || a_skse->IsEditor()) {
		return false;
	}

	SKSE::Init(a_skse);
	InitializeLog();

	const auto runtime = a_skse->RuntimeVersion();
	logger::info(
		"Loaded on Skyrim runtime {}.{}.{}.{} ({}).",
		runtime.major(),
		runtime.minor(),
		runtime.patch(),
		runtime.build(),
		REL::Module::IsVR() ? "VR" : (REL::Module::IsAE() ? "AE" : "SE"));

	const auto configPath = ResolveConfigPath();
	if (std::filesystem::exists(configPath)) {
		g_config = NodeGuard::LoadConfigFile(configPath);
		logger::info("Loaded configuration from {}", configPath.string());
	} else {
		g_config = NodeGuard::Config{};
		logger::info("Configuration file not found at {}; using defaults.", configPath.string());
	}

	spdlog::set_level(MapLogLevel(g_config.logLevel));
	spdlog::flush_on(spdlog::level::warn);

	logger::info(
		"Config: enabled={} negCache={} verifyParent={} hookDtor={} hookExt={} posMaxAge={} negMaxAge={} verifyEveryN={} maxMismatch={} statsInterval={}s logLevel={}",
		g_config.enabled,
		g_config.cacheNegativeLookups,
		g_config.verifyParentChain,
		g_config.hookDestructors,
		g_config.hookExtendedSubclasses,
		g_config.positiveMaxFrameAge,
		g_config.negativeMaxFrameAge,
		g_config.verifyEveryN,
		g_config.maxMismatchesBeforeDisable,
		g_config.statsLogIntervalSeconds,
		g_config.logLevel);

	if (const auto* messaging = SKSE::GetMessagingInterface()) {
		if (!messaging->RegisterListener(MessageHandler)) {
			logger::error("Failed to register SKSE messaging listener.");
			return false;
		}
	} else {
		logger::error("SKSE messaging interface unavailable.");
		return false;
	}

	return true;
}
