// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file writeTelemetry.cpp
 * @brief Checks write telemetry, USB mapping validation and completion.
 */

#include "../common/testHarness.h"

import isocmd.frontend.util.editor.lineEditor;
import isocmd.frontend.util.editor.bindings.completion;
import isocmd.backend.write2usb.state.telemetry;
import isocmd.backend.units.speed;
import isocmd.backend.write2usb.device.pairValidation;
import isocmd.backend.write2usb.state.task;
import isocmd.frontend.util.display.diagnostics;

namespace isocmd_tests {
	/**
	 * @brief Exercise USB speed, stall and progress telemetry.
	 */
	void writeTelemetry() {
		using namespace write_telemetry;
		using namespace std::chrono_literals;
		static_assert(Clock::is_steady, "Transfer timing requires a monotonic clock");
		constexpr std::uint64_t MiB = 1024*1024;
		const Clock::time_point start{};
		const auto near = [](std::optional<double> value, double expected) {
			CHECK(value && std::abs(*value-expected)<1e-9);
		};
		CHECK(rawStallTimeoutSeconds == 60 && windowsStallTimeoutSeconds == 300);
		for (int timeout : {rawStallTimeoutSeconds, windowsStallTimeoutSeconds}) {
			SpeedEstimator speed(start, timeout);
			CHECK(!speed.sample(10*MiB, start+500ms));
			near(speed.sample(20*MiB, start+1s), 20);
			near(speed.sample(40*MiB, start+2s), 20);
			near(speed.sample(45*MiB, start+3s), 17); // slow EMA: 0.2
			near(speed.sample(55*MiB, start+4s), 14.9); // 10 MiB/s: 0.3
			CHECK(!speed.sample(55*MiB, start+4500ms));
			CHECK(!speed.sample(55*MiB, start+5s)); // first no-progress sample
			CHECK(!speed.sample(55*MiB, start+5s+std::chrono::seconds(timeout-1)));
			near(speed.sample(55*MiB, start+5s+std::chrono::seconds(timeout)), 0);
			near(speed.sample(55*MiB, start+6s+std::chrono::seconds(timeout)), 0);
			// Baseline remains at the last real write; the previous EMA is retained.
			const auto resume = start+7s+std::chrono::seconds(timeout);
			const double elapsed = std::chrono::duration<double>(resume-(start+4s)).count();
			near(speed.sample(56*MiB, resume), 0.8*14.9+0.2/elapsed);
			CHECK(!speed.sample(56*MiB, resume+1s)); // starts a new stall
			CHECK(!speed.sample(55*MiB, resume+2s)); // regressing counter must not underflow
			near(speed.sample(86*MiB, resume+3s), 0.7*(0.8*14.9+0.2/elapsed)+3.0);
			SpeedEstimator burst(start, timeout);
			CHECK(!burst.sample(0, start+1s));
			CHECK(!burst.sample(0, start+2s));
			near(burst.sample(12*MiB, start+3s), 4);
		}
		for (int i = 0;i <= 128;++i) {
			CHECK(transferPercent(i, 128) == std::min(i*100/128, 99));
		}
		CHECK(transferPercent(1, 3) == 33 && transferPercent(4, 3) == 99);
		constexpr double decimalToMiB = 1000000.0 / 1048576.0;
		CHECK(formatSpeed(0) == "0.0 kB/s");
		CHECK(formatSpeed(0.05) == "52.4 kB/s");
		CHECK(formatSpeed(0.099 * decimalToMiB) == "99.0 kB/s");
		CHECK(formatSpeed(0.1 * decimalToMiB) == "0.1 MB/s");
		CHECK(formatSpeed(12.34 * decimalToMiB) == "12.3 MB/s");
		CHECK(formatSpeed(999.0 * decimalToMiB) == "999.0 MB/s");
		CHECK(formatSpeed(999.1 * decimalToMiB) == "1.0 GB/s");
		CHECK(formatSpeed(1000.0 * decimalToMiB) == "1.0 GB/s");
		CHECK(formatSpeed(1024.0) == "1.1 GB/s");
		CHECK(formatSpeed(1536.0) == "1.6 GB/s");
		CHECK(formatSpeed(5120.0) == "5.4 GB/s");
		CHECK(formatSpeed(9999.0 * decimalToMiB) == "10.0 GB/s");
		CHECK(formatSpeed(10000.0 * decimalToMiB) == "10.0 GB/s");
		CHECK(formatSpeed(99999.1 * decimalToMiB) == "100.0 GB/s");
	}

	/**
	 * @brief Exercise USB mapping assignment-aware completion.
	 */
	void usbMappingCompletion() {
		std::vector<IsoInfo> isos(2);
		std::vector<std::string> devices{"/dev/sde", "/dev/sdc"};
		struct Restore {
			CompleterData data = g_completerData;
			const char* buffer = editorLineBuffer;
			int append = editorCompletionAppendCharacter, handled = editorCompletionHandled;

			// Restore the state saved before the fixture ran.
			~Restore() {
				g_completerData = data;
				editorLineBuffer = buffer;
				editorCompletionAppendCharacter = append;
				editorCompletionHandled = handled;
			}
		} restore;
		g_completerData = {&isos, &devices};
		auto complete = [](const std::string& line, int start, int end) {
			editorLineBuffer = line.c_str();
			auto result = completeUsbMapping(std::string_view(line).substr(start, end - start), start, end);
			editorLineBuffer = nullptr;
			CHECK(editorCompletionHandled == 1);
			return result;
		};
		auto tail = [&](const std::string& line) {
			const auto start = line.rfind(';') + 1;
			return complete(line, static_cast<int>(start), static_cast<int>(line.size()));
		};
		CHECK(tail("1") == std::vector<std::string>({"1>/dev/sd", "1>/dev/sdc", "1>/dev/sde"}));
		CHECK(tail("1>/dev/sde") == std::vector<std::string>{"1>/dev/sde;2>/dev/sdc"});
		CHECK(editorCompletionAppendCharacter == '\0');
		CHECK(tail("2>/dev/sdc") == std::vector<std::string>{"2>/dev/sdc;1>/dev/sde"});
		CHECK(tail(" 1 > /dev/sde ") == std::vector<std::string>{" 1 > /dev/sde ;2>/dev/sdc"});
		CHECK(tail("1>/dev/sde;2>/dev/sdc").empty());
		CHECK(tail("1>/dev/sde;1>/dev/sde").empty());
		CHECK(tail("invalid;1>/dev/sde").empty());
		CHECK(complete("1>/dev/sde;", 0, 10).empty());
		CHECK(tail("1>/dev/sde;") == std::vector<std::string>{"2>/dev/sdc"});
		CHECK(tail("2>/dev/sdc;") == std::vector<std::string>{"1>/dev/sde"});
		CHECK(tail("1>/dev/sde;2>/dev/sd") == std::vector<std::string>{"2>/dev/sdc"});
		CHECK(tail("1>/dev/sde;1") == std::vector<std::string>{"1>/dev/sdc"});
		CHECK(tail("1>/dev/sde;2>/dev/sdc;").empty());
		CHECK(tail(" 1 > /dev/sde ;") == std::vector<std::string>{"2>/dev/sdc"});
		CHECK(complete(";1>/dev/sde", 0, 0) == std::vector<std::string>{"2>/dev/sdc"});
		devices.push_back("/dev/sdf");
		CHECK(tail("1>/dev/sde").empty());
		CHECK(tail("1>/dev/sde;2>/dev/sdc").empty());
		CHECK(tail("1>/dev/sde;1>/dev/sdc") == std::vector<std::string>{"1>/dev/sdc;2>/dev/sdf"});
		isos.resize(3);
		CHECK(tail("1>/dev/sde").empty());
		CHECK(tail("1>/dev/sde;1>/dev/sdc").empty());
		CHECK(tail("1>/dev/sde;2>/dev/sdc") == std::vector<std::string>{"2>/dev/sdc;3>/dev/sdf"});
		isos.resize(2);
		CHECK(tail("1>/dev/sde;") == std::vector<std::string>({"2>/dev/sd", "2>/dev/sdc", "2>/dev/sdf"}));
		CHECK(tail("1>/dev/sde;2>/dev/sdc;1") == std::vector<std::string>{"1>/dev/sdf"});
		devices = {"/dev/null", "/dev/zero"};
		CHECK(tail("1>/dev/../dev/null") == std::vector<std::string>{"1>/dev/../dev/null;2>/dev/zero"});
		CHECK(tail("1>/dev/../dev/null;") == std::vector<std::string>{"2>/dev/zero"});
	}

	/**
	 * @brief Exercise USB mapping grammar and validation.
	 */
	void usbMappingValidation() {
		const std::vector<std::string> files{"one.iso", "two.iso"};
		std::vector<UsbValidationRecord> errors;
		const auto null = fs::canonical("/dev/null").string();
		const auto zero = fs::canonical("/dev/zero").string();
		const auto full = fs::canonical("/dev/full").string();
		const auto map = parseDeviceMappings(" 2 > /dev/zero ; 1 > /dev/null ; 1 > /dev/full ;", files.size(), errors);
		CHECK(errors.empty());
		CHECK(map == std::vector<std::pair<std::size_t, std::string>>({{2, zero}, {1, null}, {1, full}}));
		auto rejected = [&](std::string_view input, UsbValidationError kind, std::string_view expected) {
			parseDeviceMappings(std::string(input), files.size(), errors);
			CHECK(std::any_of(errors.begin(), errors.end(), [&](const auto& e) {return e.error == kind && formatUsbValidationDiagnostic(e).find(expected) != std::string::npos;}));
		};
		rejected("1>/dev/null;2>/dev/null", UsbValidationError::DuplicateDevice, "used multiple times");
		rejected("1>/dev/null;2>/dev/../dev/null", UsbValidationError::DuplicateDevice, "used multiple times");
		rejected("0>/dev/null", UsbValidationError::IndexOutOfRange, "Invalid index");
		rejected("3>/dev/null", UsbValidationError::IndexOutOfRange, "Invalid index");
		rejected("x>/dev/null", UsbValidationError::InvalidIndex, "Invalid index");
		rejected("1abc>/dev/null", UsbValidationError::InvalidIndex, "Invalid index");
		rejected("1.5>/dev/null", UsbValidationError::InvalidIndex, "Invalid index");
		rejected("1 2>/dev/null", UsbValidationError::InvalidIndex, "Invalid index");
		rejected("+1>/dev/null", UsbValidationError::InvalidIndex, "Invalid index");
		rejected("-1>/dev/null", UsbValidationError::InvalidIndex, "Invalid index");
		rejected("  >/dev/null", UsbValidationError::InvalidIndex, "Invalid index");
		rejected("18446744073709551616>/dev/null", UsbValidationError::InvalidIndex, "Invalid index");
		rejected("1 /dev/null", UsbValidationError::InvalidPair, "Invalid pair format");
		rejected("1>relative", UsbValidationError::InvalidDevicePath, "Invalid device path");
		rejected("1>/dev/isocmd-test-nonexistent-device", UsbValidationError::DeviceNotFound, "Device not found");
		rejected("1>/dev/null", UsbValidationError::MissingMapping, "Missing mapping");
		rejected("", UsbValidationError::MissingMapping, "Missing mapping");
		
		const std::vector<IsoInfo> isos{{"one.iso", "one.iso", 100, "100 B"}, {"two.iso", "two.iso", 200, "200 B"}};
		std::vector<UsbValidationRecord> records;
		CHECK(validateDevices(map, isos, true, records).empty());
		CHECK(records.size() == 1 && records[0].error == UsbValidationError::RootRequired && formatUsbValidationDiagnostic(records[0]).find("Root privileges") != std::string::npos);
		records.clear();
		CHECK(validateDevices(map, isos, false, records).empty() && records.size() == map.size());
		CHECK(!WriteValidation::checkCapacity(isos[0], null, 100));
		const auto capacity = WriteValidation::checkCapacity(isos[0], null, 99);
		CHECK(capacity.has_value());
		CHECK(capacity->error == UsbValidationError::CapacityExceeded);
		CHECK(capacity->isoSize == 100 && capacity->deviceSize == 99);
		CHECK(capacity->value == null && capacity->isoFilename == "one.iso");
		CHECK(std::ranges::all_of(records, [](const auto& record) {
			return record.error == UsbValidationError::NotRemovable;
		}));
	}
} // namespace isocmd_tests
