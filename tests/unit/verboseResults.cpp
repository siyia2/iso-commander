// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file verboseResults.cpp
 * @brief Checks compact mount, unmount and transfer results without filesystem operations.
 */

#include "../common/testHarness.h"

import isocmd.backend.ops.mounts.paths;
import isocmd.backend.write2usb.device.pairValidation;
import isocmd.frontend.util.display.themes;
import isocmd.backend.units.size;
import isocmd.backend.config.display;
import isocmd.backend.ops.shared.results;
import isocmd.frontend.util.output.verbose;
import isocmd.backend.ops.shared.diagnostics;
import isocmd.frontend.util.display.diagnostics;

namespace isocmd_tests {
	namespace {
		/**
		 * @brief Removes theme SGR sequences while retaining UTF-8 status symbols and paths.
		 */
		std::string plainResult(std::string_view line) {
			std::string text;
			for (std::size_t i = 0; i < line.size(); ++i) {
				if (line[i] == '\033' && i + 1 < line.size() && line[i+1] == '[') {
					const auto end = line.find('m', i+2);
					CHECK(end != std::string_view::npos);
					i = end;
				} else if (line[i] != '\001' && line[i] != '\002') {
					text += line[i];
				}
			}
			return text;
		}

		/**
		 * @brief Isolates result records and restores display preferences on every exit path.
		 */
		struct VerboseResultGuard {
			bool namesOnly = displayConfig::toggleNamesOnly;
			bool fullMount = displayConfig::toggleFullListMount;
			bool fullUmount = displayConfig::toggleFullListUmount;
			bool fullTransfer = displayConfig::toggleFullListCpMvRm;

			/**
			 * @brief Isolate the global verbose results used by this test.
			 */
			VerboseResultGuard() { clearGlobalVerboseSets(); }

			/**
			 * @brief Restore verbose result state when the test ends.
			 */
			~VerboseResultGuard() {
				displayConfig::toggleNamesOnly = namesOnly;
				displayConfig::toggleFullListMount = fullMount;
				displayConfig::toggleFullListUmount = fullUmount;
				displayConfig::toggleFullListCpMvRm = fullTransfer;
				clearGlobalVerboseSets();
			}
		};

		/**
		 * @brief Collects the distinct rendered lines for a mount outcome category.
		 */
		std::vector<std::string> mountLines(MountRecKind kind) {
			std::vector<std::string> lines;
			forEachMountLine(kind, [&](std::string_view line) {
				lines.push_back(plainResult(formatVerboseLine("mount", line)));
			});
			return lines;
		}

		/**
		 * @brief Collects the distinct rendered lines for successful or failed unmounts.
		 */
		std::vector<std::string> umountLines(bool completed) {
			std::vector<std::string> lines;
			forEachUmountLine(completed, [&](std::string_view line) {
				lines.push_back(plainResult(formatVerboseLine("umount", line)));
			});
			return lines;
		}

		/**
		 * @brief Verifies all reported filesystem types, case-insensitive ordering and deduplication.
		 */
		void checkMountSuccessLines() {
			std::vector<MountRecord> records = {
				{"/images/zeta.iso", "udf", MountRecKind::Completed},
				{"/images/Beta.iso", "hfsplus", MountRecKind::Completed},
				{"/images/alpha disk.iso", "iso9660", MountRecKind::Completed},
				{"/images/classic.iso", "hfs", MountRecKind::Completed},
				{"/images/unknown.iso", "unknown", MountRecKind::Completed},
				{"/images/zeta.iso", "udf", MountRecKind::Completed},
				{"/images/existing.iso", nullptr, MountRecKind::Skipped}
			};
			verboseResults.publish(records);
			const auto lines = mountLines(MountRecKind::Completed);
			CHECK_EQ(lines.size(), 5);
			CHECK_EQ(buildMountPoint("/images/alpha disk.iso"), "/mnt/ISOs/alpha disk~7fwqb");
			CHECK_EQ(buildMountPoint("/other/alpha disk.iso"), "/mnt/ISOs/alpha disk~37aff");
			CHECK_EQ(lines[0], "✓ mount: /images/alpha disk.iso → /mnt/ISOs/alpha disk~7fwqb {iso9660}");
			CHECK(lines[0].starts_with("✓ mount: /images/alpha disk.iso → /mnt/ISOs/alpha disk~") && lines[0].ends_with(" {iso9660}"));
			CHECK(lines[1].starts_with("✓ mount: /images/Beta.iso → ") && lines[1].ends_with(" {hfsplus}"));
			CHECK(lines[2].ends_with(" {hfs}"));
			CHECK(lines[3].ends_with(" {unknown}"));
			CHECK(lines[4].ends_with(" {udf}"));
			const auto skipped = mountLines(MountRecKind::Skipped);
			CHECK(skipped.size() == 1 && skipped[0].starts_with("– mount: /images/existing.iso → /mnt/ISOs/existing~") &&
				skipped[0].ends_with(" {alrMounted}"));
			displayConfig::toggleNamesOnly = true;
			CHECK(mountLines(MountRecKind::Completed).front().starts_with("✓ mount: alpha disk.iso → "));
			displayConfig::toggleNamesOnly = false;
		}

		/**
		 * @brief Checks that every mount error code is emitted verbatim inside braces.
		 */
		void checkMountErrorLines() {
			std::vector<MountRecord> records;
			for (const char* code : {"badFS", "cxl", "missingISO", "mkdirFailed", "needsRoot", "needsHFS", "needsHFSPlus"}) {
				records.push_back({"/images/broken.iso", code, MountRecKind::Failed});
			}
			verboseResults.publish(records);
			const auto lines = mountLines(MountRecKind::Failed);
			CHECK_EQ(lines.size(), 7);
			for (std::string_view code : {"badFS", "cxl", "missingISO", "mkdirFailed", "needsRoot", "needsHFS", "needsHFSPlus"}) {
				const auto expected = "✗ mount: /images/broken.iso {" + std::string(code) + "}";
				CHECK(std::find(lines.begin(), lines.end(), expected) != lines.end());
			}
		}

		/** @brief Check batch-level mount failures retain their wording, order and deduplication. */
		void checkMountContextFailure() {
			std::vector<MountRecord> records{
				{{}, nullptr, MountRecKind::ContextFailed},
				{{}, nullptr, MountRecKind::ContextFailed}
			};
			verboseResults.publish(records);
			const auto lines = mountLines(MountRecKind::Failed);
			CHECK_EQ(lines.size(), 8);
			CHECK_EQ(lines.front(), "✗ mount: Failed to create mount context");
			CHECK(verboseResults.view().operationFailed.empty());
			CHECK(mountLines(MountRecKind::ContextFailed).empty());
		}

		/**
		 * @brief Checks compact unmount results with full paths and the names-only display.
		 */
		void checkUmountLines() {
			std::vector<UmountRecord> records = {
				{"/mnt/ISOs/alpha~abcde", "success", true},
				{"/mnt/ISOs/beta~abcde", "error", false},
				{"/mnt/ISOs/cancel~abcde", "cancel", false},
				{"/mnt/ISOs/root~abcde", "root_error", false}
			};
			verboseResults.publish(records);
			CHECK_EQ(umountLines(true), std::vector<std::string>{"✓ umount: /mnt/ISOs/alpha~abcde"});
			CHECK_EQ(umountLines(false), (std::vector<std::string>{
				"✗ umount: /mnt/ISOs/beta~abcde {notAnISO}",
				"✗ umount: /mnt/ISOs/cancel~abcde {cxl}",
				"✗ umount: /mnt/ISOs/root~abcde {needsRoot}"
			}));
			displayConfig::toggleFullListUmount = false;
			CHECK_EQ(umountLines(true), std::vector<std::string>{"✓ umount: alpha"});
		}
		/** @brief Preserve theme colors while escaping control bytes from mount names. */
		void checkUmountEscaping() {
			VerboseResultGuard guard;
			std::vector<UmountRecord> records{
				{"/mnt/ISOs/a\033[31mb~abcde", "success", true},
				{"/mnt/ISOs/a\nb~abcde", "error", false}
			};
			verboseResults.publish(records);
			displayConfig::toggleFullListUmount = true;
			CHECK_EQ(umountLines(true), std::vector<std::string>{"✓ umount: /mnt/ISOs/a\\x1B[31mb~abcde"});
			CHECK_EQ(umountLines(false), std::vector<std::string>{"✗ umount: /mnt/ISOs/a\\x0Ab~abcde {notAnISO}"});
			displayConfig::toggleFullListUmount = false;
			CHECK_EQ(umountLines(true), std::vector<std::string>{"✓ umount: a\\x1B[31mb"});
		}

		/** @brief Check deferred transfer rendering and path preferences. */
		void checkTransferDiagnostics() {
			using namespace diagnostics;
			displayConfig::toggleFullListCpMvRm = true;
			TransferRecord record{Kind::Transfer, Outcome::Completed, Error::None,
				"/images", "alpha.iso", "/target/", "alpha.iso"};
			displayConfig::toggleNamesOnly = false;
			CHECK_EQ(plainResult(formatTransferDiagnostic(record)), "✓ /images/alpha.iso → /target/alpha.iso");
			record.outcome = Outcome::Failed;
			record.error = Error::NoSpace;
			CHECK_EQ(plainResult(formatTransferDiagnostic(record)), "✗ /images/alpha.iso → /target/alpha.iso: NoSpace");
			displayConfig::toggleNamesOnly = true;
			record.kind = Kind::Validation;
			record.error = Error::SameFile;
			CHECK_EQ(plainResult(formatTransferDiagnostic(record)), "✗ /images/alpha.iso: SameFile");
			record.error = Error::Exists;
			CHECK_EQ(plainResult(formatTransferDiagnostic(record)), "✗ alpha.iso → /target/alpha.iso: ISOalrExists (use -o)");
			record.kind = Kind::RetainedSource;
			record.error = Error::RemoveSource;
			CHECK_EQ(plainResult(formatTransferDiagnostic(record)), "✗ alpha.iso: RemoveSrcFailed");
			record.kind = Kind::Removal;
			record.error = Error::MissingFile;
			CHECK_EQ(plainResult(formatTransferDiagnostic(record)), "✗ alpha.iso: MissingFile");
			record.outcome = Outcome::Completed;
			record.error = Error::None;
			CHECK_EQ(plainResult(formatTransferDiagnostic(record)), "✓ alpha.iso: Deleted");
		}

		/** @brief Verify deferred path presentation without changing owned diagnostic paths. */
		void checkTransferPathModes() {
			using namespace diagnostics;
			const TransferRecord record{Kind::Transfer, Outcome::Completed, Error::None,
				"/long-directory/abcdefghijklmnopqrst", "alpha.iso", "/target folder/", "alpha.iso"};
			displayConfig::toggleNamesOnly = false;
			displayConfig::toggleFullListCpMvRm = true;
			CHECK_EQ(plainResult(formatVerboseLine("cp", formatTransferDiagnostic(record))),
				"✓ cp: /long-directory/abcdefghijklmnopqrst/alpha.iso → /target folder/alpha.iso");
			displayConfig::toggleFullListCpMvRm = false;
			CHECK_EQ(plainResult(formatTransferDiagnostic(record)),
				"✓ /long/abcdefghijklmnop/alpha.iso → /target folder/alpha.iso");
			displayConfig::toggleNamesOnly = true;
			CHECK_EQ(plainResult(formatTransferDiagnostic(record)), "✓ alpha.iso → /target folder/alpha.iso");
			CHECK(record.sourceDir == "/long-directory/abcdefghijklmnopqrst");
			displayConfig::toggleNamesOnly = false;
			displayConfig::toggleFullListCpMvRm = true;
			CHECK_EQ(plainResult(formatTransferDiagnostic(record)),
				"✓ /long-directory/abcdefghijklmnopqrst/alpha.iso → /target folder/alpha.iso");
		}

		/** @brief Verify remaining transfer error tokens and operation labels. */
		void checkTransferErrorTokens() {
			using namespace diagnostics;
			displayConfig::toggleNamesOnly = true;
			TransferRecord record{Kind::Transfer, Outcome::Failed, Error::Failed,
				"/images", "alpha.iso", "/target/", "alpha.iso"};
			for (const auto& [error, token] : std::initializer_list<std::pair<Error, std::string_view>>{
				{Error::Cancelled, "Cancelled"}, {Error::NoAccess, "NoAccess"}, {Error::Failed, "Failed"},
				{Error::MissingFile, "MissingFile"}}) {
				record.error = error;
				CHECK_EQ(plainResult(formatVerboseLine("mv", formatTransferDiagnostic(record))),
					"✗ mv: alpha.iso → /target/alpha.iso: " + std::string(token));
			}
			record.kind = Kind::Validation;
			record.error = Error::SourceCollision;
			CHECK_EQ(plainResult(formatTransferDiagnostic(record)), "✗ alpha.iso → /target/alpha.iso: SelectedSource");
		}

		/** @brief Verify concurrent structured publication, owned paths and batch cleanup. */
		void checkTransferPublication() {
			using namespace diagnostics;
			VerboseResultStore store;
			store.addFailure("legacy failure");
			auto publish = [&](Outcome outcome, Error error, std::string file) {
				std::vector<TransferRecord> records{{Kind::Transfer, outcome, error,
					"/images", std::move(file), "/target/", "output.iso"}};
				store.publish(records);
			};
			{
				std::jthread first(publish, Outcome::Completed, Error::None, "first.iso");
				std::jthread second(publish, Outcome::Failed, Error::NoSpace, "second.iso");
			}
			const auto& results = store.view();
			CHECK(results.transferRecords.size() == 2);
			CHECK(results.operationFailed.contains("legacy failure"));
			for (const auto& record : results.transferRecords) {
				CHECK(record.sourceDir == "/images");
				CHECK(record.destinationDir == "/target/");
				CHECK(record.destinationFile == "output.iso");
				if (record.outcome == Outcome::Completed) {
					CHECK(record.sourceFile == "first.iso" && record.error == Error::None);
				} else {
					CHECK(record.sourceFile == "second.iso" && record.error == Error::NoSpace);
				}
			}
			CHECK(results.transferRecords[0].outcome != results.transferRecords[1].outcome);
			store.clear();
			CHECK(results.transferRecords.empty());
			CHECK(results.operationFailed.empty());
		}

		/** @brief Preserve natural order, ties and visible deduplication across worker arrival and repaint. */
		void checkResultOrder() {
			using namespace diagnostics;
			displayConfig::toggleNamesOnly = true;
			const std::vector<ConversionRecord> inputs{
				{ConversionOutcome::Failed, Error::NoAccess, "/b/disc10.img", {}},
				{ConversionOutcome::Failed, Error::Failed, "/b/disc10.img", {}},
				{ConversionOutcome::Failed, Error::Failed, "/a/disc10.img", {}},
				{ConversionOutcome::Failed, Error::NoAccess, "/b/disc2.img", {}},
				{ConversionOutcome::Failed, Error::Failed, "/b/disc2.img", {}},
				{ConversionOutcome::Failed, Error::Failed, "/a/disc2.img", {}},
				{ConversionOutcome::Skipped, Error::Exists, "/a/disc1.img", {}}
			};
			const std::vector<std::string> expected{
				"✗ disc2.img: Failed", "✗ disc2.img: NoAccess", "✗ disc10.img: Failed", "✗ disc10.img: NoAccess"
			};
			auto render = [](std::optional<MountRecKind> kind) {
				std::vector<std::string> lines;
				forEachResultLine(kind, [&](std::string_view line) { lines.push_back(plainResult(line)); });
				return lines;
			};
			for (bool reverse : {false, true}) {
				clearGlobalVerboseSets();
				auto records = inputs;
				if (reverse) {
					std::ranges::reverse(records);
				}
				verboseResults.publish(records);
				CHECK_EQ(render(MountRecKind::Failed), expected);
				CHECK_EQ(render(MountRecKind::Failed), expected);
				CHECK_EQ(render(MountRecKind::Skipped).size(), 1);
				CHECK(verboseResults.view().conversionRecords.size() == inputs.size());
			}

			clearGlobalVerboseSets();
			std::vector<TransferRecord> transfers;
			for (const auto* name : {"disc10.iso", "disc2.iso", "Disc2.iso", "disc2.iso"}) {
				transfers.push_back({Kind::Removal, Outcome::Completed, Error::None, "/a", name, {}, {}});
			}
			verboseResults.publish(transfers);
			const std::vector<std::string> removed{
				"✓ Disc2.iso: Deleted", "✓ disc2.iso: Deleted", "✓ disc10.iso: Deleted"
			};
			CHECK_EQ(render(MountRecKind::Completed), removed);
			verboseResults.addInputError("alpha");
			verboseResults.addInputError("Alpha");
			const std::vector<std::string> errors{"Alpha", "alpha"};
			CHECK_EQ(render(std::nullopt), errors);
			clearGlobalVerboseSets();
		}

		/** @brief Verify ordering and deduplication across complete and partial runs. */
		void checkLargeResultTies() {
			displayConfig::toggleNamesOnly = true;
			using namespace diagnostics;
			const std::vector<std::string> expected{"✗ disc.img: Failed", "✗ disc.img: NoAccess"};
			for (int count : {256, 257, 512, 1025}) {
				clearGlobalVerboseSets();
				std::vector<ConversionRecord> records;
				for (int i = 0; i < count; ++i) {
					const auto error = i % 2 ? Error::Failed : Error::NoAccess;
					records.push_back({ConversionOutcome::Failed, error, "/a/disc.img", {}});
				}
				verboseResults.publish(records);
				for (int pass = 0; pass < 2; ++pass) {
					std::vector<std::string> lines;
					forEachResultLine(MountRecKind::Failed, [&](std::string_view line) {
						lines.push_back(plainResult(line));
					});
					CHECK_EQ(lines, expected);
				}
			}
			clearGlobalVerboseSets();
		}

		/** @brief Keep results through repaint and release their capacity on scope exit. */
		void checkResultLifetime() {
			const auto& results = verboseResults.view();
			{
				ScopedVerboseResults batchResults;
				std::vector<MountRecord> mounts(2);
				std::vector<UmountRecord> unmounts(2);
				std::vector<diagnostics::TransferRecord> transfers(2);
				std::vector<diagnostics::ConversionRecord> conversions(2);
				verboseResults.publish(mounts);
				verboseResults.publish(unmounts);
				verboseResults.publish(transfers);
				verboseResults.publish(conversions);
				CHECK(results.mountRecords.size() == 2 && results.umountRecords.size() == 2);
				CHECK(results.transferRecords.size() == 2 && results.conversionRecords.size() == 2);
			}
			CHECK(results.mountRecords.capacity() == 0 && results.umountRecords.capacity() == 0);
			CHECK(results.transferRecords.capacity() == 0 && results.conversionRecords.capacity() == 0);
		}

		/** @brief Verify all USB validation messages and the legacy palette contract. */
		void checkUsbDiagnostics() {
			using E = UsbValidationError;
			const std::pair<E, std::string_view> cases[] = {
				{E::RootRequired, "Root privileges are required"},
				{E::IdentityChanged, "Device validation failed"},
				{E::MappingsChanged, "Device mappings changed; select the devices again"},
				{E::NotRemovable, "'x' is not a removable USB block device"},
				{E::Draining, "'x' is still draining a cancelled write"},
				{E::Mounted, "'x' or its partitions are mounted"},
				{E::Busy, "'x' has pending kernel-level tasks"},
				{E::SizeUnavailable, "Failed to get size for 'x'"},
				{E::InvalidPair, "Invalid pair format: 'x'"},
				{E::InvalidIndex, "Invalid index: 'x'"},
				{E::IndexOutOfRange, "Invalid index 'x'"},
				{E::InvalidDevicePath, "Invalid device path: 'x'"},
				{E::DeviceNotFound, "Device not found: 'x'"},
				{E::DuplicateDevice, "Device 'x' used multiple times"},
				{E::MissingMapping, "Missing mapping for ISO 'x'"}
			};
			for (const auto& [error, expected] : cases) {
				CHECK_EQ(plainResult(formatUsbValidationDiagnostic({error, "x", {}, {}, 0, 0})), expected);
			}
			const auto wt = getWriteTheme();
			CHECK_EQ(formatUsbValidationDiagnostic({E::RootRequired, {}, {}, {}, 0, 0}),
				UsbDiagnosticPresentation::plainErr(wt, "Root privileges are required"));
			CHECK_EQ(formatUsbValidationDiagnostic({E::Mounted, "x", {}, {}, 0, 0}),
				UsbDiagnosticPresentation::pathErr(wt, "x", " or its partitions are mounted"));
			CHECK_EQ(formatUsbValidationDiagnostic({E::InvalidPair, "x", {}, {}, 0, 0}),
				wt.warnLabel + "Invalid pair format: '" + wt.errLabel + "x" + wt.warnLabel + "'");
			const UsbValidationRecord capacity{E::CapacityExceeded, "/dev/test", "image.iso", "Test drive", 2048, 1024};
			CHECK_EQ(plainResult(formatUsbValidationDiagnostic(capacity)),
				"ISO exceeds target device capacity:\n    ISO    = " + formatFileSize(2048) +
				" (image.iso)\n    Device = " + formatFileSize(1024) + " (/dev/test <Test drive>)");
		}

	} // namespace

	/**
	 * @brief Runs the pure rendering checks without performing any mount operations.
	 */
	void compactVerboseResults() {
		VerboseResultGuard guard;
		displayConfig::toggleNamesOnly = false;
		displayConfig::toggleFullListMount = true;
		displayConfig::toggleFullListUmount = true;
		checkMountSuccessLines();
		checkMountErrorLines();
		checkMountContextFailure();
		checkUmountLines();
		checkTransferDiagnostics();
		checkTransferPathModes();
		checkTransferErrorTokens();
		checkTransferPublication();
		checkResultOrder();
		checkLargeResultTies();
		checkResultLifetime();
		checkUsbDiagnostics();
		checkUmountEscaping();
	}
} // namespace isocmd_tests
