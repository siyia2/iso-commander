// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file main.cpp
 * @brief Runs the dedicated image converter regression tests.
 */

#include "../common/testHarness.h"

namespace isocmd_tests {
	/**
	 * @brief Run the conversion fixtures and compare the extracted ISO contents.
	 */
	void conversion();

	/**
	 * @brief Compare converter output sizes with the corresponding estimates.
	 */
	void conversionSizeEstimation();

	/** @brief Exercise shared decoder boundaries and error paths. */
	void decoderBranches();

	/** @brief Cancel each converter while it is writing. */
	void conversionCancellation();
} // namespace isocmd_tests

/**
 * @brief Run the converter tests and return their exit status.
 */
int main() {
	using namespace isocmd_tests;
	return runTests("converter", {
		{"image converter regression tests", conversion},
		{"conversion size estimation", conversionSizeEstimation},
		{"shared decoder boundaries", decoderBranches},
		{"output failure, repeated cancellation and retry across formats", conversionCancellation},
	});
}
