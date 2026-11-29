// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file
 * @brief Runs the dedicated image converter regression tests.
 */

#include "../common/testHarness.h"

namespace isocmd_tests {

	void conversion();
	void conversionSizeEstimation();
	void largeChdConversion();
}

int main() {

	using namespace isocmd_tests;
	return runTests("converter", {
		{"image converter regression tests", conversion},
		{"conversion size estimation", conversionSizeEstimation},
		{"large CHD byte-exact parallel and sequential conversion", largeChdConversion},
	});

}
