// SPDX-License-Identifier: GPL-3.0-or-later

/** @file outputGuard.cppm
 *  @brief Prepare stream buffers and discard incomplete converter output.
 */
export module isocmd.converters.shared.outputGuard;

import std;

/// Declare before the streams so their file buffers stay valid through close.
export class ConversionStreamBuffers {
	static constexpr std::size_t size = 8192;
	std::unique_ptr<char[]> storage;

public:
	/// Supply storage before open to avoid throwing filebuf allocations in libstdc++.
	bool prepare(std::ifstream& input, std::ofstream* output = nullptr) {
		storage.reset(new (std::nothrow) char[output ? 2 * size : size]);
		if (!storage) return false;
		input.rdbuf()->pubsetbuf(storage.get(), size);
		if (output) output->rdbuf()->pubsetbuf(storage.get() + size, size);
		return true;
	}
};

export class ConversionOutputGuard {
	std::ofstream& stream;
	const std::string& path;
	bool complete = false;

public:
	/// Construct only after opening the output successfully.
	ConversionOutputGuard(std::ofstream& output, const std::string& destination)
		: stream(output), path(destination) {}
	ConversionOutputGuard(const ConversionOutputGuard&) = delete;
	ConversionOutputGuard& operator=(const ConversionOutputGuard&) = delete;

	void commit() noexcept { complete = true; }

	~ConversionOutputGuard() {
		if (complete) return;
		if (stream.is_open()) stream.close();
		// Avoid allocating a filesystem::path while recovering from allocation failure.
		std::remove(path.c_str());
	}
};
