// SPDX-License-Identifier: GPL-3.0-or-later
#include "NodeGuard/Config.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string>

namespace NodeGuard
{
	namespace
	{
		std::string_view Trim(std::string_view a_sv) noexcept
		{
			while (!a_sv.empty() && std::isspace(static_cast<unsigned char>(a_sv.front()))) {
				a_sv.remove_prefix(1);
			}
			while (!a_sv.empty() && std::isspace(static_cast<unsigned char>(a_sv.back()))) {
				a_sv.remove_suffix(1);
			}
			return a_sv;
		}

		std::string ToLower(std::string_view a_sv)
		{
			std::string out;
			out.reserve(a_sv.size());
			for (const char ch : a_sv) {
				out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
			}
			return out;
		}

		std::string_view StripComment(std::string_view a_line) noexcept
		{
			const auto semi = a_line.find(';');
			const auto hash = a_line.find('#');
			const auto pos = std::min(semi, hash);
			return (pos == std::string_view::npos) ? a_line : a_line.substr(0, pos);
		}

		bool ParseBool(std::string_view a_val, bool a_fallback)
		{
			const std::string lower = ToLower(Trim(a_val));
			if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") {
				return true;
			}
			if (lower == "false" || lower == "0" || lower == "no" || lower == "off") {
				return false;
			}
			return a_fallback;
		}

		std::uint32_t ParseUintClamped(
			std::string_view a_val,
			std::uint32_t    a_fallback,
			std::uint32_t    a_min,
			std::uint32_t    a_max) noexcept
		{
			const auto trimmed = Trim(a_val);
			if (trimmed.empty()) {
				return a_fallback;
			}
			std::uint64_t parsed = 0;
			const auto [ptr, ec] = std::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), parsed);
			if (ec != std::errc{} || ptr != trimmed.data() + trimmed.size()) {
				if (ec == std::errc::result_out_of_range) {
					return a_max;
				}
				return a_fallback;
			}
			if (parsed < a_min) {
				return a_min;
			}
			if (parsed > a_max) {
				return a_max;
			}
			return static_cast<std::uint32_t>(parsed);
		}
	}

	Config ParseConfigText(std::string_view a_text)
	{
		Config      cfg{};
		std::string section;

		std::size_t pos = 0;
		while (pos <= a_text.size()) {
			const auto       nl = a_text.find('\n', pos);
			std::string_view line = (nl == std::string_view::npos)
			                            ? a_text.substr(pos)
			                            : a_text.substr(pos, nl - pos);
			if (!line.empty() && line.back() == '\r') {
				line.remove_suffix(1);
			}
			pos = (nl == std::string_view::npos) ? a_text.size() + 1 : nl + 1;

			line = Trim(StripComment(line));
			if (line.empty()) {
				continue;
			}

			if (line.front() == '[' && line.back() == ']') {
				section = ToLower(Trim(line.substr(1, line.size() - 2)));
				continue;
			}

			const auto eq = line.find('=');
			if (eq == std::string_view::npos) {
				continue;
			}

			const std::string      key = ToLower(Trim(line.substr(0, eq)));
			const std::string_view val = Trim(line.substr(eq + 1));

			if (section == "general" || section.empty()) {
				if (key == "benabled") {
					cfg.enabled = ParseBool(val, cfg.enabled);
				} else if (key == "bcachenegativelookups") {
					cfg.cacheNegativeLookups = ParseBool(val, cfg.cacheNegativeLookups);
				} else if (key == "bhookdestructors") {
					cfg.hookDestructors = ParseBool(val, cfg.hookDestructors);
				} else if (key == "bhookextendedsubclasses") {
					cfg.hookExtendedSubclasses = ParseBool(val, cfg.hookExtendedSubclasses);
				}
			}

			if (section == "safety" || section.empty()) {
				if (key == "bverifyparentchain") {
					cfg.verifyParentChain = ParseBool(val, cfg.verifyParentChain);
				} else if (key == "upositivemaxframeage") {
					cfg.positiveMaxFrameAge = ParseUintClamped(val, cfg.positiveMaxFrameAge, 0, 3600);
				} else if (key == "unegativemaxframeage") {
					cfg.negativeMaxFrameAge = ParseUintClamped(val, cfg.negativeMaxFrameAge, 0, 600);
				} else if (key == "uverifyeveryn") {
					cfg.verifyEveryN = ParseUintClamped(val, cfg.verifyEveryN, 0, 1000000);
				} else if (key == "umaxmismatchesbeforedisable") {
					cfg.maxMismatchesBeforeDisable = ParseUintClamped(val, cfg.maxMismatchesBeforeDisable, 0, 10000);
				}
			}

			if (section == "diagnostics" || section.empty()) {
				if (key == "ustatslogintervalseconds") {
					cfg.statsLogIntervalSeconds = ParseUintClamped(val, cfg.statsLogIntervalSeconds, 0, 3600);
				} else if (key == "uloglevel") {
					cfg.logLevel = ParseUintClamped(val, cfg.logLevel, 0, 4);
				}
			}
		}

		return cfg;
	}

	Config LoadConfigFile(const std::filesystem::path& a_path)
	{
		std::ifstream file(a_path, std::ios::binary);
		if (!file) {
			return Config{};
		}
		std::ostringstream ss;
		ss << file.rdbuf();
		return ParseConfigText(ss.str());
	}
}
