// Shared helpers for the JScanner WebAssembly engine: bounds-checked big/little-endian reads and
// string utilities that reproduce the Java String semantics the original scanner relies on.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace jsc {

using Bytes = std::vector<uint8_t>;

/** Thrown for malformed input (class files, archives, JSON). message keeps NUL characters, unlike what(). */
struct ParseError : std::runtime_error {
	std::string message;
	explicit ParseError(const std::string& message) : std::runtime_error(message), message(message) {}
};

/** A Java Error (e.g. AssertionError) rather than a RuntimeException: catch (RuntimeException) blocks let it through. */
struct JavaError : ParseError {
	using ParseError::ParseError;
};

/** Thrown to produce an API error response. */
struct HttpError : std::runtime_error {
	int status;
	std::string message;
	HttpError(int status, const std::string& message) : std::runtime_error(message), status(status), message(message) {}
};

/** Class file errors carry Java's Throwable.toString() text, e.g. "java.lang.ArrayIndexOutOfBoundsException: ...". */
[[noreturn]] inline void outOfBounds(int64_t index, size_t length) {
	throw ParseError("java.lang.ArrayIndexOutOfBoundsException: Index " + std::to_string(index) + " out of bounds for length "
			+ std::to_string(length));
}

inline void need(size_t size, size_t offset, size_t length) {
	if (offset > size || length > size - offset) outOfBounds(static_cast<int64_t>(std::max(offset, size)), size);
}

inline uint8_t be8(const uint8_t* d, size_t size, size_t off) {
	need(size, off, 1);
	return d[off];
}

inline uint16_t be16(const uint8_t* d, size_t size, size_t off) {
	need(size, off, 2);
	return static_cast<uint16_t>(d[off] << 8 | d[off + 1]);
}

inline uint32_t be32(const uint8_t* d, size_t size, size_t off) {
	need(size, off, 4);
	return static_cast<uint32_t>(d[off]) << 24 | static_cast<uint32_t>(d[off + 1]) << 16
			| static_cast<uint32_t>(d[off + 2]) << 8 | d[off + 3];
}

inline uint16_t le16(const uint8_t* d, size_t off) {
	return static_cast<uint16_t>(d[off] | d[off + 1] << 8);
}

inline uint32_t le32(const uint8_t* d, size_t off) {
	return static_cast<uint32_t>(le16(d, off)) | static_cast<uint32_t>(le16(d, off + 2)) << 16;
}

inline uint64_t le64(const uint8_t* d, size_t off) {
	return static_cast<uint64_t>(le32(d, off)) | static_cast<uint64_t>(le32(d, off + 4)) << 32;
}

/** Appends a code point as UTF-8 (lone surrogates become U+FFFD). */
inline void appendUtf8(std::string& out, uint32_t cp) {
	if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
	if (cp < 0x80) {
		out += static_cast<char>(cp);
	} else if (cp < 0x800) {
		out += static_cast<char>(0xC0 | cp >> 6);
		out += static_cast<char>(0x80 | (cp & 0x3F));
	} else if (cp < 0x10000) {
		out += static_cast<char>(0xE0 | cp >> 12);
		out += static_cast<char>(0x80 | (cp >> 6 & 0x3F));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	} else {
		out += static_cast<char>(0xF0 | cp >> 18);
		out += static_cast<char>(0x80 | (cp >> 12 & 0x3F));
		out += static_cast<char>(0x80 | (cp >> 6 & 0x3F));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	}
}

/** Decodes one code point from valid or invalid UTF-8 (invalid bytes become U+FFFD). */
inline uint32_t nextCodePoint(std::string_view s, size_t& i) {
	auto b0 = static_cast<uint8_t>(s[i]);
	if (b0 < 0x80) {
		i++;
		return b0;
	}
	int length = b0 >= 0xF0 && b0 <= 0xF4 ? 4 : b0 >= 0xE0 && b0 < 0xF0 ? 3 : b0 >= 0xC2 && b0 < 0xE0 ? 2 : 0;
	if (length == 0 || i + length > s.size()) {
		i++;
		return 0xFFFD;
	}
	uint32_t cp = length == 2 ? b0 & 0x1F : length == 3 ? b0 & 0x0F : b0 & 0x07;
	for (int k = 1; k < length; k++) {
		auto b = static_cast<uint8_t>(s[i + k]);
		if ((b & 0xC0) != 0x80) {
			i++;
			return 0xFFFD;
		}
		cp = cp << 6 | (b & 0x3F);
	}
	if ((length == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (length == 4 && (cp < 0x10000 || cp > 0x10FFFF))) {
		i++;
		return 0xFFFD;
	}
	i += length;
	return cp;
}

/** Converts arbitrary bytes to valid UTF-8, replacing malformed sequences like Java's new String(bytes, UTF_8). */
inline std::string sanitizeUtf8(std::string_view s) {
	std::string out;
	out.reserve(s.size());
	for (size_t i = 0; i < s.size();) {
		auto b = static_cast<uint8_t>(s[i]);
		if (b < 0x80) {
			out += static_cast<char>(b);
			i++;
		} else {
			appendUtf8(out, nextCodePoint(s, i));
		}
	}
	return out;
}

/** Java's new String(bytes, UTF_8): malformed input is replaced like String.decodeUTF8_UTF16 (defined in loader.cpp). */
std::string javaDecodeUtf8(const uint8_t* src, size_t length);

/**
 * Java strings may hold unpaired surrogates (e.g. class file string constants). They are kept as their 3-byte
 * WTF-8 form (ED A0..BF xx) so printers can escape them like Java; this tells whether one starts at i.
 */
inline bool isLoneSurrogate(std::string_view s, size_t i) {
	return i + 2 < s.size() && static_cast<uint8_t>(s[i]) == 0xED && (static_cast<uint8_t>(s[i + 1]) & 0xE0) == 0xA0
			&& (static_cast<uint8_t>(s[i + 2]) & 0xC0) == 0x80;
}

/** The UTF-16 unit of the lone surrogate at i (see isLoneSurrogate). */
inline uint32_t loneSurrogate(std::string_view s, size_t i) {
	return 0xD000 | (static_cast<uint8_t>(s[i + 1]) & 0x3F) << 6 | (static_cast<uint8_t>(s[i + 2]) & 0x3F);
}

/** Appends a UTF-16 unit as UTF-8, keeping a lone surrogate as WTF-8. */
inline void appendUnit(std::string& out, uint32_t unit) {
	if (unit >= 0xD800 && unit <= 0xDFFF) {
		out += static_cast<char>(0xE0 | unit >> 12);
		out += static_cast<char>(0x80 | (unit >> 6 & 0x3F));
		out += static_cast<char>(0x80 | (unit & 0x3F));
	} else {
		appendUtf8(out, unit);
	}
}

/**
 * Decodes the modified UTF-8 used by class files the way ASM does (leniently, into UTF-16 units),
 * then re-encodes it as UTF-8. Surrogate pairs are combined; unpaired surrogates are kept (see isLoneSurrogate).
 * Like ASM, a multi-byte sequence at the end may read past n; vailable bytes are readable from p, and nullopt
 * means a read past them (ASM's ArrayIndexOutOfBoundsException).
 */
inline std::optional<std::string> decodeModifiedUtf8(const uint8_t* p, size_t n, size_t available) {
	std::string out;
	out.reserve(n);
	uint32_t pendingHigh = 0;
	auto emit = [&](uint32_t unit) {
		if (pendingHigh) {
			if (unit >= 0xDC00 && unit <= 0xDFFF) {
				appendUtf8(out, 0x10000 + ((pendingHigh - 0xD800) << 10) + (unit - 0xDC00));
				pendingHigh = 0;
				return;
			}
			appendUnit(out, pendingHigh);
			pendingHigh = 0;
		}
		if (unit >= 0xD800 && unit <= 0xDBFF) pendingHigh = unit;
		else appendUnit(out, unit);
	};
	for (size_t i = 0; i < n;) {
		uint8_t b = p[i++];
		uint32_t c;
		if ((b & 0x80) == 0) {
			c = b & 0x7F;
		} else if ((b & 0xE0) == 0xC0) {
			if (i >= available) return std::nullopt;
			uint8_t b1 = p[i++];
			c = ((b & 0x1F) << 6) + (b1 & 0x3F);
		} else {
			if (i + 1 >= available) return std::nullopt;
			uint8_t b1 = p[i++];
			uint8_t b2 = p[i++];
			c = ((b & 0x0F) << 12) + ((b1 & 0x3F) << 6) + (b2 & 0x3F);
		}
		emit(c);
	}
	if (pendingHigh) appendUnit(out, pendingHigh);
	return out;
}

/** The length of a UTF-8 string in UTF-16 code units (Java's String.length()). */
inline size_t javaLength(std::string_view s) {
	size_t length = 0;
	for (size_t i = 0; i < s.size();) {
		auto b = static_cast<uint8_t>(s[i]);
		if (b < 0x80) {
			i++;
			length++;
		} else {
			length += nextCodePoint(s, i) >= 0x10000 ? 2 : 1;
		}
	}
	return length;
}

/** Java's String.length() of a (WTF-8) string from decodeModifiedUtf8, where a lone surrogate is one unit. */
inline size_t utf16Length(std::string_view s) {
	size_t length = 0;
	for (char c : s) {
		auto b = static_cast<uint8_t>(c);
		if ((b & 0xC0) != 0x80) length += b >= 0xF0 ? 2 : 1;
	}
	return length;
}

/** The prefix of a UTF-8 string holding at most the given number of UTF-16 code units. */
inline std::string javaPrefix(std::string_view s, size_t units) {
	size_t count = 0;
	size_t i = 0;
	while (i < s.size()) {
		size_t start = i;
		uint32_t cp = nextCodePoint(s, i);
		size_t width = cp >= 0x10000 ? 2 : 1;
		if (count + width > units) return std::string(s.substr(0, start));
		count += width;
	}
	return std::string(s);
}

/** Java's Character.toLowerCase(int) (full Unicode table from tools/CaseTable.java; defined in textify.cpp). */
uint32_t lowerCodePoint(uint32_t c);

/** Java's String.toLowerCase(Locale.ROOT), including its special cases for U+0130 and final sigma (defined in textify.cpp). */
std::string javaLower(std::string_view s);

inline std::string asciiLower(std::string_view s) {
	std::string out(s);
	for (char& c : out)
		if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
	return out;
}

inline std::string asciiUpper(std::string_view s) {
	std::string out(s);
	for (char& c : out)
		if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
	return out;
}

inline bool equalsIgnoreCase(std::string_view a, std::string_view b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); i++) {
		char x = a[i], y = b[i];
		if (x >= 'A' && x <= 'Z') x = static_cast<char>(x + 32);
		if (y >= 'A' && y <= 'Z') y = static_cast<char>(y + 32);
		if (x != y) return false;
	}
	return true;
}

inline bool startsWith(std::string_view s, std::string_view prefix) {
	return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

inline bool endsWith(std::string_view s, std::string_view suffix) {
	return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

/** Java's String.trim(): strips characters <= U+0020 from both ends. */
inline std::string_view javaTrim(std::string_view s) {
	size_t start = 0, end = s.size();
	while (start < end && static_cast<uint8_t>(s[start]) <= ' ') start++;
	while (end > start && static_cast<uint8_t>(s[end - 1]) <= ' ') end--;
	return s.substr(start, end - start);
}

/** Java's String.isBlank(). */
inline bool isBlank(std::string_view s) {
	for (size_t i = 0; i < s.size();) {
		uint32_t c = nextCodePoint(s, i);
		bool space = c == ' ' || (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x1F) || c == 0x1680
				|| (c >= 0x2000 && c <= 0x2006) || (c >= 0x2008 && c <= 0x200A) || c == 0x2028 || c == 0x2029
				|| c == 0x205F || c == 0x3000;
		if (!space) return false;
	}
	return true;
}

/** Converts a class name to its internal form (java/lang/Object), like ClassFiles.internalName. */
inline std::string internalName(std::string_view name) {
	std::string trimmed(javaTrim(name));
	if (endsWith(trimmed, ".class")) trimmed.resize(trimmed.size() - 6);
	for (char& c : trimmed)
		if (c == '.') c = '/';
	return trimmed;
}

inline std::string dottedName(std::string_view name) {
	std::string out(name);
	for (char& c : out)
		if (c == '/') c = '.';
	return out;
}

inline std::string javaVersion(int major) {
	if (major <= 45) return "Java 1.1";
	if (major <= 48) return "Java 1." + std::to_string(major - 44);
	return "Java " + std::to_string(major - 44);
}

inline std::string toHex(uint32_t value, bool upper = false) {
	const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
	if (value == 0) return "0";
	std::string out;
	while (value) {
		out.insert(out.begin(), digits[value & 15]);
		value >>= 4;
	}
	return out;
}

} // namespace jsc
