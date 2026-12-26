// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/** @brief Failure-only formatting shared by CLI and native assertions. */
namespace isocmd_tests::comparison {
	/** @brief Keep the first differing byte visible even for long output. */
	inline std::string preview(std::string_view text, std::size_t offset = 0) {
		const auto start = offset > 48 ? offset - 48 : 0;
		const auto part = text.substr(start, 144);
		std::string result = start ? "...\"" : "\"";
		for (unsigned char c : part) {
			switch (c) {
				case '\n': result += "\\n"; break;
				case '\r': result += "\\r"; break;
				case '\t': result += "\\t"; break;
				case '\\': result += "\\\\"; break;
				case '"': result += "\\\""; break;
				default:
					if (c < 32 || c >= 127) {
						result += std::format("\\x{:02x}", c);
					} else {
						result += static_cast<char>(c);
					}
			}
		}
		result += start + part.size() < text.size() ? "\"..." : "\"";
		return result;
	}

	inline std::string difference(std::string_view actual, std::string_view expected) {
		const auto diff = std::ranges::mismatch(expected, actual);
		const auto offset = static_cast<std::size_t>(diff.in1 - expected.begin());
		return std::format("Output mismatch at byte {} (zero-based)\n\n"
			"  Expected ({} bytes):\n    {}\n\n  Actual ({} bytes):\n    {}", offset,
			expected.size(), preview(expected, offset), actual.size(), preview(actual, offset));
	}

	template<class T>
	std::string describe(const T& value) {
		if constexpr (std::is_enum_v<T>) {
			return std::to_string(std::to_underlying(value));
		} else if constexpr (std::is_same_v<T, char>) {
			return preview(std::string_view(&value, 1));
		} else if constexpr (std::is_same_v<T, unsigned char> || std::is_same_v<T, signed char>) {
			return std::to_string(value);
		} else if constexpr (std::is_same_v<T, std::filesystem::path>) {
			return preview(value.native());
		} else if constexpr (std::is_convertible_v<const T&, std::string_view>) {
			if constexpr (std::is_pointer_v<T>) {
				if (!value) { return "nullptr"; }
			}
			return preview(std::string_view(value));
		} else if constexpr (requires { value.has_value(); *value; }) {
			return value.has_value() ? describe(*value) : "<empty>";
		} else if constexpr (requires { value.load(); }) {
			return describe(value.load());
		} else if constexpr (requires(std::ostream& out) { out << value; }) {
			std::ostringstream out;
			out << std::boolalpha << std::setprecision(17) << value;
			return out.str();
		} else {
			return "<unprintable>";
		}
	}

	/** @brief Show the first mismatching element without dumping large fixtures. */
	template<class T>
	std::string details(const std::vector<T>& actual, const std::vector<T>& expected) {
		const auto diff = std::mismatch(actual.begin(), actual.end(), expected.begin(), expected.end());
		const auto index = diff.first - actual.begin();
		auto message = std::format("First differing index {} (expected {} elements, got {})",
			index, expected.size(), actual.size());
		if (diff.first != actual.end() && diff.second != expected.end()) {
			if constexpr (std::is_same_v<T, std::string>) {
				message += "\n  " + difference(*diff.first, *diff.second);
			} else {
				message += "\n  Expected: " + describe(*diff.second) + "\n  Actual: " + describe(*diff.first);
			}
		} else if (diff.first == actual.end()) {
			message += "\n  Missing: " + describe(*diff.second);
		} else {
			message += "\n  Unexpected: " + describe(*diff.first);
		}
		return message;
	}

	template<class A, class B>
	std::string details(const A& actual, const B& expected) {
		if constexpr (std::is_convertible_v<const A&, std::string_view> &&
			std::is_convertible_v<const B&, std::string_view> && !std::is_pointer_v<A> && !std::is_pointer_v<B>) {
			return difference(actual, expected);
		} else {
			return "Expected: " + describe(expected) + "\n  Actual: " + describe(actual);
		}
	}

	/** @brief Evaluate each operand once. Only format values after an unsuccessful comparison. */
	template<class A, class B>
	void equal(const A& actual, const B& expected, std::string_view expression,
		std::source_location where = std::source_location::current()) {
		if constexpr (std::is_integral_v<A> && std::is_integral_v<B>) {
			using Common = std::common_type_t<A, B>;
			if (static_cast<Common>(actual) == static_cast<Common>(expected)) { return; }
		} else if (actual == expected) {
			return;
		}
		throw std::runtime_error(std::format("{}:{}: {}\n\n  {}", where.file_name(), where.line(),
			expression, details(actual, expected)));
	}
} // namespace isocmd_tests::comparison

#define CHECK_EQ(actual, ...) ::isocmd_tests::comparison::equal((actual), (__VA_ARGS__), #actual " == " #__VA_ARGS__)
