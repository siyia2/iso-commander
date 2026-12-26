// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace isocmd_tests {
	/** @brief Separate a file:line prefix from a check without consuming ordinary exception text. */
	inline std::string_view assertionLocation(std::string_view& reason) {
		const auto end = reason.find(": ");
		if (end == std::string_view::npos || end > reason.find('\n')) { return {}; }
		const auto location = reason.substr(0, end);
		const auto colon = location.rfind(':');
		if (colon == std::string_view::npos || colon == 0 || colon + 1 == end ||
			location.find_first_not_of("0123456789", colon + 1) != std::string_view::npos) {
			return {};
		}
		reason.remove_prefix(end + 2);
		return location;
	}

	/** @brief Group source locations above the reason for a failed test. */
	inline std::string failureReport(std::string_view name, std::string_view reason,
		std::string_view implementation = {}, std::source_location invocation = {}) {
		auto report = std::format("FAIL: {}\n\n", name);
		if (const auto where = assertionLocation(reason); !where.empty()) {
			report += std::format("  Assertion:       {}\n", where);
		}
		constexpr std::string_view marker = "Expected format: ";
		if (reason.starts_with(marker) && reason.contains('\n')) {
			const auto end = reason.find('\n');
			report += std::format("  {}\n", reason.substr(0, end));
			reason.remove_prefix(end + 1);
		}
		if (!implementation.empty()) {
			report += std::format("  Implementation:  {}\n  CLI invocation:  {}:{}\n",
				implementation, invocation.file_name(), invocation.line());
		}
		if (!report.ends_with("\n\n")) { report += '\n'; }
		report += "  ";
		report += reason;
		if (!report.ends_with('\n')) { report += '\n'; }
		return report;
	}
} // namespace isocmd_tests
