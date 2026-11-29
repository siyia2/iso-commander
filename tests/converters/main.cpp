// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file
 * @brief Runs the shared image converter regression tests independently.
 */

#include "../common/testHarness.h"

namespace isocmd_tests {

	void conversion();
}

int main() {

	using namespace isocmd_tests;
	return runTests("converter", {{"image converter regression tests", conversion}});

}
