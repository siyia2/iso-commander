// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file diagnostics.cppm
 * @brief Presentation-independent operation diagnostic records.
 */

export module isocmd.backend.ops.shared.diagnostics;

import std;

export namespace diagnostics {
	/** @brief Semantic outcome of a copy, move or removal diagnostic. */
	enum class Outcome { Completed, Failed };

	/** @brief Error classification independent of diagnostic wording. */
	enum class Error { None, SameFile, SourceCollision, MissingFile, Exists, RemoveSource,
		Cancelled, NoAccess, NoSpace, Failed };

	/** @brief Distinguish existing diagnostic layouts without embedding presentation text. */
	enum class Kind { Transfer, Removal, Validation, RetainedSource };

	/** @brief Owned path components retain the original path spelling for deferred rendering. */
	struct TransferRecord {
		Kind kind;
		Outcome outcome;
		Error error;
		std::string sourceDir;
		std::string sourceFile;
		std::string destinationDir;
		std::string destinationFile;
	};
	/** @brief Semantic conversion result, including destination conflicts. */
	enum class ConversionOutcome { Completed, Failed, Skipped };

	/** @brief Own the original source or successful output path for deferred rendering. */
	struct ConversionRecord {
		ConversionOutcome outcome;
		Error error;
		std::string path;
		std::string sourceType;
	};
} // namespace diagnostics
