// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2007,2008 Luigi Auriemma (UIF2ISO).
// ISO-only C++ port of the unencrypted data-image path in UIF2ISO 0.1.7a.
// Reference: https://sources.debian.org/src/uif2iso/0.1.7a-1/src/uif2iso.c
// Uses ISO Commander's existing DAA/GBI compression decoders.
// No support for encryption, password prompts, non-ISO containers.
// Distributed without warranty; see LICENSE.

import std;
import isocmd.ops.convert;
import isocmd.converters.daa2iso;
import isocmd.core.cancellation;

namespace {

using UifBytes = std::vector<std::uint8_t>;
constexpr std::uint64_t uifSector = 2048;
// Upstream represents decoded block and index lengths as unsigned 32-bit values.
constexpr std::uint64_t uifLimit = std::numeric_limits<std::uint32_t>::max();
constexpr std::uint64_t uifFooterSize = 64;

std::uint64_t uifLe(std::span<const std::uint8_t> bytes) {
	std::uint64_t result = 0;
	for (auto it = bytes.rbegin(); it != bytes.rend(); ++it) result = (result << 8) | *it;
	return result;
}

bool uifRead(std::ifstream& input, std::uint64_t offset, std::span<std::uint8_t> bytes) {
	return input.seekg(static_cast<std::streamoff>(offset)) &&
	       input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

struct UifHeader {
	std::uint64_t footer, index, sectors, tail;
	unsigned version;
	std::uint64_t outputSize() const { return (sectors - 1) * uifSector + tail; }
};

std::optional<UifHeader> readUifHeader(std::ifstream& input) {
	input.seekg(0, std::ios::end);
	const auto end = input.tellg();
	if (end < static_cast<std::streamoff>(uifFooterSize)) return {};
	const auto footer = static_cast<std::uint64_t>(end) - uifFooterSize;
	std::array<std::uint8_t, uifFooterSize> bytes{};
	if (!uifRead(input, footer, bytes)) return {};
	const auto field = [&](std::size_t offset, std::size_t size) {
		return uifLe(std::span(bytes).subspan(offset, size));
	};
	if (field(0, 4) != 0x73696262 || field(10, 2) != 8 || field(20, 4) != uifSector) return {};
	const auto version = field(8, 2), sectors = field(16, 4), tail = field(24, 4), index = field(28, 8);
	if (!sectors || tail > uifSector || index > footer || footer - index < 16) return {};
	// Match upstream key selection: key2 == 2 always enables encryption;
	// otherwise only key1 values 1–16 in version 2+ select a fixed key.
	if (bytes[57] == 2 || (version >= 2 && bytes[56] && bytes[56] <= 0x10)) return {};
	return UifHeader{footer, index, sectors, tail ? tail : uifSector, static_cast<unsigned>(version)};
}

bool uifDecode(const UifHeader& header, const UifBytes& input, UifBytes& output) {
	return header.version < 3 ? decodeUifDeflate(input, output) : decodeUifLzma(input, output);
}

struct UifBlock {
	std::uint64_t offset, stored, sector, count, type;
};

bool validUifBlock(const UifBlock& block, const UifHeader& h) {
	if (!block.count || block.sector >= h.sectors || block.count > h.sectors - block.sector ||
	    block.count * uifSector > uifLimit || block.stored > uifLimit ||
	    (block.stored && (block.offset > h.index || block.stored > h.index - block.offset))) return false;
	if (block.type == 1) return block.stored <= block.count * uifSector;
	if (block.type == 3) return true; // upstream ignores the stored payload
	return block.type == 5 && block.stored != 0;
}

std::optional<UifBytes> readUifTable(std::ifstream& input, const UifHeader& h) {
	std::array<std::uint8_t, 16> bytes{};
	if (!uifRead(input, h.index, bytes)) return {};
	const auto field = [&](std::size_t off) { return uifLe(std::span(bytes).subspan(off, 4)); };
	const auto stored = field(4), compressed = field(8), count = field(12);
	if (field(0) != 0x72686c62 || stored < 8 || !count || count > uifLimit / 24) return {};
	const auto size = count * 24;
	const auto payload = compressed ? stored - 8 : size;
	if (!payload || payload > uifLimit || payload > h.footer - h.index - 16) return {};
	UifBytes table(static_cast<std::size_t>(size));
	if (compressed) {
		UifBytes encoded(static_cast<std::size_t>(payload));
		if (!uifRead(input, h.index + 16, encoded) || !uifDecode(h, encoded, table)) return {};
	} else if (!uifRead(input, h.index + 16, table)) return {};
	return table;
}

std::optional<std::vector<UifBlock>> parseUifBlocks(const UifBytes& table, const UifHeader& h) {
	std::vector<UifBlock> blocks;
	blocks.reserve(table.size() / 24);
	for (std::size_t pos = 0; pos < table.size(); pos += 24) {
		const auto entry = std::span(table).subspan(pos, 24);
		const UifBlock block{uifLe(entry.first(8)), uifLe(entry.subspan(8, 4)),
		                     uifLe(entry.subspan(12, 4)), uifLe(entry.subspan(16, 4)), uifLe(entry.last(4))};
		if (!validUifBlock(block, h)) return {};
		blocks.push_back(block);
	}
	return blocks;
}

std::optional<std::vector<UifBlock>> readUifIndex(std::ifstream& input, const UifHeader& h) {
	const auto table = readUifTable(input, h);
	if (!table) return {};
	return parseUifBlocks(*table, h);
}

std::uint64_t uifBlockSize(const UifHeader& h, const UifBlock& block) {
	return std::min(block.count * uifSector, h.outputSize() - block.sector * uifSector);
}

// Stored and zero-filled blocks need no full-block allocation. Write zeros even
// over previously written sectors, preserving upstream's last-write-wins order.
bool writeUifStored(std::ifstream& input, std::ofstream& output, const UifBlock& block,
                    std::uint64_t size, std::atomic<bool>* cancelled) {
	UifBytes buffer(static_cast<std::size_t>(std::min<std::uint64_t>(size, 1024 * 1024)));
	const auto stored = block.type == 1 ? block.stored : 0;
	for (std::uint64_t pos = 0; pos < size;) {
		if (GlobalState::observeCancellation(cancelled)) return false;
		const auto length = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), size - pos));
		const auto raw = static_cast<std::size_t>(pos < stored ? std::min<std::uint64_t>(length, stored - pos) : 0);
		if (raw && !uifRead(input, block.offset + pos, std::span(buffer).first(raw))) return false;
		std::ranges::fill(std::span(buffer).subspan(raw, length - raw), 0);
		if (!output.write(reinterpret_cast<const char*>(buffer.data()), length)) return false;
		pos += length;
	}
	return true;
}

bool unpackUif(std::ifstream& input, std::ofstream& output, const UifHeader& h,
               const std::vector<UifBlock>& blocks, std::atomic<std::size_t>* completed,
               std::atomic<bool>* cancelled) {
	UifBytes encoded, decoded;
	std::uint64_t extent = 0;
	for (const auto& block : blocks) {
		if (GlobalState::observeCancellation(cancelled)) return false;
		const auto offset = block.sector * uifSector;
		const auto size = uifBlockSize(h, block);
		if (!output.seekp(static_cast<std::streamoff>(offset))) return false;
		if (block.type == 5) {
			encoded.resize(static_cast<std::size_t>(block.stored));
			decoded.resize(static_cast<std::size_t>(block.count * uifSector));
			if (!uifRead(input, block.offset, encoded) || !uifDecode(h, encoded, decoded) ||
			    GlobalState::observeCancellation(cancelled) ||
			    !output.write(reinterpret_cast<const char*>(decoded.data()), static_cast<std::streamsize>(size))) return false;
		} else if (!writeUifStored(input, output, block, size, cancelled)) return false;
		// Report logical file growth, including sparse holes, without counting overlaps twice.
		const auto next = std::max(extent, offset + size);
		if (completed) completed->fetch_add(static_cast<std::size_t>(next - extent), std::memory_order_relaxed);
		extent = next;
	}
	return true;
}

} // namespace

std::size_t estimateUifIsoBytes(const std::string& path) {
	try {
		std::ifstream input(path, std::ios::binary);
		if (!input) return 0;
		const auto h = readUifHeader(input);
		if (!h || h->outputSize() > std::numeric_limits<std::size_t>::max()) return 0;
		const auto blocks = readUifIndex(input, *h);
		if (!blocks) return 0;
		std::uint64_t extent = 0;
		for (const auto& block : *blocks)
			extent = std::max(extent, block.sector * uifSector + uifBlockSize(*h, block));
		return static_cast<std::size_t>(extent);
	} catch (const std::exception&) {
		return 0;
	}
}

bool convertUifToIso(const std::string& path, const std::string& destination,
                     std::atomic<std::size_t>* completedBytes, std::atomic<bool>* cancelled) {
	if (GlobalState::observeCancellation(cancelled)) return false;
	std::error_code ec;
	if (std::filesystem::equivalent(path, destination, ec)) return false;
	bool created = false;
	try {
		std::ifstream input(path, std::ios::binary);
		if (!input) return false;
		const auto h = readUifHeader(input);
		if (!h || h->outputSize() > std::numeric_limits<std::size_t>::max()) return false;
		const auto blocks = readUifIndex(input, *h);
		if (!blocks || GlobalState::observeCancellation(cancelled)) return false;
		std::ofstream output(destination, std::ios::binary | std::ios::trunc);
		if (!output) return false;
		created = true;
		const bool ok = unpackUif(input, output, *h, *blocks, completedBytes, cancelled);
		output.close();
		if (ok && output && !GlobalState::observeCancellation(cancelled)) return true;
	} catch (const std::exception&) {
		// Report failures through the existing conversion progress/status path.
	}
	if (created) std::filesystem::remove(destination, ec);
	return false;
}
