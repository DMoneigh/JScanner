#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "util.h"

namespace jsc {

const JsonValue* JsonValue::get(std::string_view key) const {
	if (type != Type::Object) return nullptr;
	// Gson keeps the last duplicate key; search from the end.
	for (size_t i = keys.size(); i-- > 0;)
		if (keys[i] == key) return &items[i];
	return nullptr;
}

namespace {

class Parser {
public:
	explicit Parser(std::string_view text) : text_(text) {}

	JsonValue parseDocument() {
		JsonValue value = parseValue(0);
		skipSpace();
		if (pos_ != text_.size()) fail("Unexpected trailing characters");
		return value;
	}

private:
	[[noreturn]] void fail(const std::string& message) {
		throw ParseError(message + " at position " + std::to_string(pos_));
	}

	void skipSpace() {
		while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' || text_[pos_] == '\n' || text_[pos_] == '\r'))
			pos_++;
	}

	bool consume(char c) {
		skipSpace();
		if (pos_ < text_.size() && text_[pos_] == c) {
			pos_++;
			return true;
		}
		return false;
	}

	JsonValue parseValue(int depth) {
		if (depth > 64) fail("JSON nested too deeply");
		skipSpace();
		if (pos_ >= text_.size()) fail("Unexpected end of JSON");
		char c = text_[pos_];
		JsonValue value;
		if (c == '{') {
			pos_++;
			value.type = JsonValue::Type::Object;
			if (consume('}')) return value;
			do {
				skipSpace();
				if (pos_ >= text_.size() || text_[pos_] != '"') fail("Expected a property name");
				value.keys.push_back(parseString());
				if (!consume(':')) fail("Expected ':'");
				value.items.push_back(parseValue(depth + 1));
			} while (consume(','));
			if (!consume('}')) fail("Expected '}'");
		} else if (c == '[') {
			pos_++;
			value.type = JsonValue::Type::Array;
			if (consume(']')) return value;
			do {
				value.items.push_back(parseValue(depth + 1));
			} while (consume(','));
			if (!consume(']')) fail("Expected ']'");
		} else if (c == '"') {
			value.type = JsonValue::Type::String;
			value.string = parseString();
		} else if (text_.substr(pos_, 4) == "true") {
			pos_ += 4;
			value.type = JsonValue::Type::Bool;
			value.boolean = true;
		} else if (text_.substr(pos_, 5) == "false") {
			pos_ += 5;
			value.type = JsonValue::Type::Bool;
		} else if (text_.substr(pos_, 4) == "null") {
			pos_ += 4;
		} else if (c == '-' || (c >= '0' && c <= '9')) {
			size_t start = pos_;
			while (pos_ < text_.size() && std::string_view("+-.eE0123456789").find(text_[pos_]) != std::string_view::npos) pos_++;
			std::string number(text_.substr(start, pos_ - start));
			char* end = nullptr;
			value.number = std::strtod(number.c_str(), &end);
			if (end != number.c_str() + number.size()) fail("Invalid number");
			value.type = JsonValue::Type::Number;
			value.string = std::move(number);
		} else {
			fail("Unexpected character");
		}
		return value;
	}

	uint32_t hex4() {
		if (pos_ + 4 > text_.size()) fail("Invalid unicode escape");
		uint32_t value = 0;
		for (int i = 0; i < 4; i++) {
			char c = text_[pos_++];
			value <<= 4;
			if (c >= '0' && c <= '9') value |= c - '0';
			else if (c >= 'a' && c <= 'f') value |= c - 'a' + 10;
			else if (c >= 'A' && c <= 'F') value |= c - 'A' + 10;
			else fail("Invalid unicode escape");
		}
		return value;
	}

	std::string parseString() {
		pos_++; // opening quote
		std::string out;
		while (true) {
			if (pos_ >= text_.size()) fail("Unterminated string");
			char c = text_[pos_++];
			if (c == '"') break;
			if (c != '\\') {
				out += c;
				continue;
			}
			if (pos_ >= text_.size()) fail("Unterminated string");
			char e = text_[pos_++];
			switch (e) {
				case '"': out += '"'; break;
				case '\\': out += '\\'; break;
				case '/': out += '/'; break;
				case 'b': out += '\b'; break;
				case 'f': out += '\f'; break;
				case 'n': out += '\n'; break;
				case 'r': out += '\r'; break;
				case 't': out += '\t'; break;
				case 'u': {
					uint32_t unit = hex4();
					if (unit >= 0xD800 && unit <= 0xDBFF && text_.substr(pos_, 2) == "\\u") {
						size_t save = pos_;
						pos_ += 2;
						uint32_t low = hex4();
						if (low >= 0xDC00 && low <= 0xDFFF) {
							appendUtf8(out, 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00));
							break;
						}
						pos_ = save;
					}
					appendUtf8(out, unit);
					break;
				}
				default: fail("Invalid escape");
			}
		}
		return sanitizeUtf8(out);
	}

	std::string_view text_;
	size_t pos_ = 0;
};

} // namespace

JsonValue parseJson(std::string_view text) {
	return Parser(text).parseDocument();
}

void JsonWriter::escape(std::string& out, std::string_view text) {
	out += '"';
	for (size_t i = 0; i < text.size(); i++) {
		auto c = static_cast<unsigned char>(text[i]);
		switch (c) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			default:
				if (c < 0x20) {
					char buffer[8];
					std::snprintf(buffer, sizeof buffer, "\\u%04x", c);
					out += buffer;
				} else if (c == 0xE2 && i + 2 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0x80
						&& (static_cast<unsigned char>(text[i + 2]) == 0xA8 || static_cast<unsigned char>(text[i + 2]) == 0xA9)) {
					out += static_cast<unsigned char>(text[i + 2]) == 0xA8 ? "\\u2028" : "\\u2029";
					i += 2;
				} else if (isLoneSurrogate(text, i)) {
					// Java's UTF-8 encoder writes '?' for an unpaired surrogate.
					out += '?';
					i += 2;
				} else {
					out += static_cast<char>(c);
				}
		}
	}
	out += '"';
}

void JsonWriter::separator() {
	if (afterKey_) {
		afterKey_ = false;
		return;
	}
	if (!first_.empty()) {
		if (!first_.back()) out_ += ',';
		first_.back() = false;
	}
}

JsonWriter& JsonWriter::beginObject() {
	separator();
	out_ += '{';
	first_.push_back(true);
	return *this;
}

JsonWriter& JsonWriter::endObject() {
	out_ += '}';
	first_.pop_back();
	return *this;
}

JsonWriter& JsonWriter::beginArray() {
	separator();
	out_ += '[';
	first_.push_back(true);
	return *this;
}

JsonWriter& JsonWriter::endArray() {
	out_ += ']';
	first_.pop_back();
	return *this;
}

JsonWriter& JsonWriter::key(std::string_view name) {
	separator();
	escape(out_, name);
	out_ += ':';
	afterKey_ = true;
	return *this;
}

JsonWriter& JsonWriter::value(std::string_view text) {
	separator();
	escape(out_, text);
	return *this;
}

JsonWriter& JsonWriter::integer(int64_t number) {
	separator();
	out_ += std::to_string(number);
	return *this;
}

JsonWriter& JsonWriter::value(bool flag) {
	separator();
	out_ += flag ? "true" : "false";
	return *this;
}

JsonWriter& JsonWriter::nullValue() {
	separator();
	out_ += "null";
	return *this;
}

JsonWriter& JsonWriter::raw(std::string_view json) {
	separator();
	out_ += json;
	return *this;
}

JsonWriter& JsonWriter::stringArray(std::string_view name, const std::vector<std::string>& values) {
	key(name);
	beginArray();
	for (const std::string& v : values)
		value(v);
	return endArray();
}

} // namespace jsc
