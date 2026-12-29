// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file results.cpp
 * @brief Order and emit operation results, including mount and unmount details.
 */

module isocmd.frontend.util.display.diagnostics;

import std;
import isocmd.backend.ops.mounts.paths;
import isocmd.backend.ops.shared.results;
import isocmd.backend.config.display;
import isocmd.backend.ops.shared.diagnostics;
import isocmd.frontend.util.display.themes;
import isocmd.frontend.util.display.sourcePath;
import isocmd.backend.text.strings;
import isocmd.backend.text.sort;

namespace {
	/**
	 * @brief Case-insensitive three-way compare, with equal case variants resolved by the caller.
	 */
	inline int compareIgnoreCase(std::string_view a, std::string_view b) {
		const std::size_t n = std::min(a.size(), b.size());
		for (std::size_t i = 0; i < n; ++i) {
			if (a[i] == b[i]) {
				continue;
			}
			const int x = std::tolower(static_cast<unsigned char>(a[i]));
			const int y = std::tolower(static_cast<unsigned char>(b[i]));
			if (x != y) {
				return x < y ? -1 : 1;
			}
		}
		if (a.size() == b.size()) {
			return 0;
		}
		return a.size() < b.size() ? -1 : 1;
	}

	/** @brief Order rendered lines by folded text, then by the original bytes. */
	bool lessResultText(std::string_view a, std::string_view b) {
		const int order = compareIgnoreCase(a, b);
		return order ? order < 0 : a < b;
	}

	constexpr std::ptrdiff_t verboseRunSize = 256;

	/** @brief Sort large ties in runs, then keep just one formatted line per run. */
	template <class Iterator, class Format, class Emit>
	void emitLargeTie(Iterator first, Iterator last, Format& format, Emit& emit) {
		struct Head {
			std::string line;
			Iterator next;
			Iterator end;
		};
		const auto later = [](const Head& a, const Head& b) {
			return lessResultText(b.line, a.line);
		};
		std::vector<Head> heap;
		heap.reserve(1 + (last - first - 1) / verboseRunSize);
		{
			// Only the record pointers are needed after the primary key sort.
			using Entry = std::pair<std::string, decltype(first->record)>;
			std::vector<Entry> run;
			run.reserve(verboseRunSize);
			while (first != last) {
				const auto end = first + std::min(verboseRunSize, last - first);
				for (auto it = first; it != end; ++it) {
					run.emplace_back(format(*it->record), it->record);
				}
				std::ranges::sort(run, lessResultText, &Entry::first);
				heap.push_back({std::move(run.front().first), first + 1, end});
				for (const auto& entry : run) {
					first->record = entry.second;
					++first;
				}
				run.clear();
			}
		}

		std::make_heap(heap.begin(), heap.end(), later);
		while (!heap.empty()) {
			std::pop_heap(heap.begin(), heap.end(), later);
			auto& head = heap.back();
			emit(std::move(head.line));
			if (head.next == head.end) {
				heap.pop_back();
			} else {
				head.line = format(*head.next->record);
				++head.next;
				std::push_heap(heap.begin(), heap.end(), later);
			}
		}
	}

	/** @brief Sort compact references and stream distinct results in display order. */
	template <class Record, class Select, class Key, class Format, class Compare = decltype(&compareIgnoreCase)>
	void emitSorted(const std::vector<Record>& records, Select select, Key key, Format format,
		const std::function<void(std::string_view)>& emit, Compare compare = compareIgnoreCase) {
		// Sort by a derived key while borrowing the original record.
		struct Ref {
			std::invoke_result_t<Key, const Record&> key;
			const Record* record;
		};

		std::vector<Ref> refs;
		refs.reserve(std::count_if(records.begin(), records.end(), select));
		for (const auto& r : records) {
			if (select(r)) {
				refs.push_back({key(r), &r});
			}
		}

		std::sort(refs.begin(), refs.end(), [&](const Ref& a, const Ref& b) {
			return compare(a.key, b.key) < 0;
		});

		std::optional<std::string> previous;
		auto emitUnique = [&](std::string line) {
			if (!previous || line != *previous) {
				emit(line);
				previous = std::move(line);
			}
		};

		std::vector<std::string> tied;
		for (auto first = refs.begin(); first != refs.end();) {
			auto last = first + 1;
			while (last != refs.end() && compare(first->key, last->key) == 0) {
				++last;
			}
			if (last == first + 1) {
				emitUnique(format(*first->record));
			} else if (last - first > verboseRunSize) {
				emitLargeTie(first, last, format, emitUnique);
			} else {
				tied.reserve(last - first);
				for (auto it = first; it != last; ++it) {
					tied.push_back(format(*it->record));
				}
				std::sort(tied.begin(), tied.end(), lessResultText);
				for (auto& line : tied) {
					emitUnique(std::move(line));
				}
				tied.clear();
			}
			first = last;
		}
	}
} // namespace

/**
 * Mount results: records are turned into lines only when printed.
 */
namespace {
	/**
	 * @brief Displayed image path used for case-insensitive result ordering.
	 */
	std::string displayedPathKey(const std::string& isoPath) {
		auto [dir, file] = extractDirectoryAndFilename(isoPath, "mount");
		return buildDisplaySrc(dir, file);
	}

	/**
	 * @brief Builds the printed line for one record (formatted only when displayed).
	 */
	std::string formatMountLine(const SemanticUIColors& tc, const MountRecord& r) {
		std::string line;
		line.reserve(512);
		const auto path = displayedPathKey(r.isoPath);
		std::string_view code = r.code ? r.code : "";

		if (r.kind == MountRecKind::Failed) {
			appendText(line, {tc.error, "✗ ", tc.warning, path});
		} else {
			const auto mountPoint = buildMountPoint(r.isoPath);
			const auto [dir, name] = extractDirectoryAndFilename(mountPoint, "mount");
			if (r.kind == MountRecKind::Skipped) {
				appendText(line, {tc.warning, "– ", tc.path});
				code = "alrMounted";
			} else {
				appendText(line, {tc.path, "✓ "});
			}
			appendText(line, {path, tc.label, " → ", tc.highlight, terminalText(dir), "/", terminalText(name)});
		}

		if (!code.empty() || r.kind == MountRecKind::Failed) {
			appendText(line, {tc.label, " {", code, "}"});
		}
		line.append(tc.reset);
		return line;
	}
} // namespace

/**
 * @brief Emit sorted, deduplicated mount messages for the requested result category.
 */
void forEachMountLine(MountRecKind kind, const std::function<void(std::string_view)>& fn) {
	const auto tc = resolveVerboseTheme();
	const auto& records = verboseResults.view().mountRecords;
	if (kind == MountRecKind::ContextFailed) {
		return;
	}
	if (kind == MountRecKind::Failed && std::any_of(records.begin(), records.end(), [](const MountRecord& r) {
		return r.kind == MountRecKind::ContextFailed;
	})) {
		std::string line;
		appendText(line, {tc.error, "✗ Failed to create mount context", tc.reset});
		fn(line);
	}
	emitSorted(
		records, [kind](const MountRecord& r) { return r.kind == kind; },
		[](const MountRecord& r) { return displayedPathKey(r.isoPath); },
		[&](const MountRecord& r) { return formatMountLine(tc, r); }, fn);
}

namespace {
	/**
	 * @brief Formatter for unmount-specific verbose terminal messages.
	 * @details Generates ANSI color-coded strings for unmounting operations,
	 * utilizing std::string_view and buffer reservation to ensure high performance
	 * and minimal heap allocations during batch processing.
	 */
	struct VerboseMessageFormatter {
		const SemanticUIColors tc;

		/**
		 * @brief Resolve the colors used to format unmount results.
		 */
		VerboseMessageFormatter() : tc(resolveVerboseTheme()) {}

		/**
		 * Change parameters to std::string_view to avoid caller-side allocations
		 */
		/**
		 * @brief Build the unmount result line for the supplied path and status.
		 */
		std::string format(std::string_view messageType, std::string_view path) const {
			std::string buf;
			// Pre-calculating a safe minimum size prevents multiple reallocations during append
			buf.reserve(128 + path.size());

			auto appendError = [&](std::string_view tag) {
				appendText(buf, {tc.error, "✗ ", tc.warning, path, tc.label, " {", tag, "}", tc.reset});
			};

			// Compare mount paths without allocating strings.
			if (messageType == "success") {
				appendText(buf, {tc.path, "✓ ", path, tc.reset});
			} else if (messageType == "root_error") {
				appendError("needsRoot");
			} else if (messageType == "error") {
				appendError("notAnISO");
			} else if (messageType == "cancel") {
				appendError("cxl");
			}

			return buf;
		}
	};
} // namespace

/**
 * @brief Formats a mount point path for console output.
 *
 * @par Security: 06 — Escape each raw component before styling
 * The returned label already contains trusted theme sequences. Pass it
 * directly to the result formatter to avoid printing color codes as text.
 * @details Breaks the path into segments using parseMountPointComponents.
 * Converts non-owning string_views into a styled, owning std::string based
 * on ANSI palette settings and user display configuration.
 *
 * @param isoDir The directory path to format.
 * @return A fully constructed, styled string ready for display.
 */
static std::string formatDirText(const std::string& isoDir) {
	const auto [dir, name, suffix] = parseMountPointComponents(isoDir);
	if (!displayConfig::toggleFullListUmount) {
		return terminalText(name);
	}

	// Escape path data before adding the theme's control sequences.
	std::string formattedDir;
	appendText(formattedDir, {terminalText(dir), terminalText(name), UI::Palette::DimGray,
		terminalText(suffix), UI::Palette::BoldReset});
	return formattedDir;
}

/**
 * @brief Formats a mount-point path with the selected verbose message template.
 *
 * @param isoDir Directory path to display.
 * @param fmt Verbose message formatter.
 * @param messageKey Key of the message template.
 * @return Styled verbose message.
 */
static std::string formatDirForDisplay(const std::string& isoDir, VerboseMessageFormatter& fmt, const char* messageKey) {
	return fmt.format(messageKey, formatDirText(isoDir));
}

/**
 * @brief Emit sorted unmount messages for the selected outcome.
 */
void forEachUmountLine(bool completed, const std::function<void(std::string_view)>& fn) {
	VerboseMessageFormatter formatter;
	emitSorted(
		verboseResults.view().umountRecords, [completed](const UmountRecord& r) { return r.completed == completed; },
		[](const UmountRecord& r) { return formatDirText(r.mountPoint); },
		[&](const UmountRecord& r) { return formatDirForDisplay(r.mountPoint, formatter, r.messageKey); },
		fn);
}

namespace {
	/** @brief Select the existing messages for one group, including standalone input errors. */
	const std::unordered_set<std::string>& messagesFor(std::optional<MountRecKind> kind) {
		const auto& results = verboseResults.view();
		if (!kind) {
			return results.uniqueErrorTokenMessages;
		}
		if (*kind == MountRecKind::Completed) {
			return results.operationCompleted;
		}
		return *kind == MountRecKind::Skipped ? results.operationSkipped : results.operationFailed;
	}

	/** @brief Emit legacy messages deterministically, including paths differing only in case. */
	void emitMessages(const std::unordered_set<std::string>& messages,
		const std::function<void(std::string_view)>& emit) {
		std::vector<std::string_view> views(messages.begin(), messages.end());
		std::sort(views.begin(), views.end(), lessResultText);
		for (auto message : views) {
			emit(message);
		}
	}
} // namespace

/** @brief Borrow filenames for natural ordering. Only ties and emitted rows need full formatting. */
void forEachResultLine(std::optional<MountRecKind> kind, const std::function<void(std::string_view)>& emit) {
	using namespace diagnostics;
	if (kind == MountRecKind::ContextFailed) {
		return;
	}
	const auto& messages = messagesFor(kind);
	emitMessages(messages, emit);
	if (!kind) {
		return;
	}
	const auto& results = verboseResults.view();
	auto distinct = [&](std::string_view line) {
		if (messages.empty() || !messages.contains(std::string(line))) {
			emit(line);
		}
	};
	if (*kind != MountRecKind::Skipped) {
		const auto outcome = *kind == MountRecKind::Completed ? Outcome::Completed : Outcome::Failed;
		emitSorted(results.transferRecords, [outcome](const TransferRecord& r) { return r.outcome == outcome; },
			[](const TransferRecord& r) { return std::string_view(r.sourceFile); },
			formatTransferDiagnostic, distinct, naturalCompare);
	}
	const auto outcome = *kind == MountRecKind::Completed ? ConversionOutcome::Completed :
		*kind == MountRecKind::Skipped ? ConversionOutcome::Skipped : ConversionOutcome::Failed;
	emitSorted(results.conversionRecords, [outcome](const ConversionRecord& r) { return r.outcome == outcome; },
		[](const ConversionRecord& r) { return std::string_view(r.path).substr(r.path.rfind('/') + 1); },
		formatConversionDiagnostic, distinct, naturalCompare);
}
