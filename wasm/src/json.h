// Minimal JSON reader and writer. The writer produces the same shape as the Java server's Gson output
// (HTML escaping disabled, null fields omitted by the callers).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace jsc {

struct JsonValue {
	enum class Type { Null, Bool, Number, String, Array, Object };

	Type type = Type::Null;
	bool boolean = false;
	double number = 0;
	std::string string;
	std::vector<JsonValue> items;
	std::vector<std::string> keys;

	const JsonValue* get(std::string_view key) const;
	bool isNull() const { return type == Type::Null; }
	bool isString() const { return type == Type::String; }
	bool isArray() const { return type == Type::Array; }
	bool isObject() const { return type == Type::Object; }
};

/** Parses JSON text. Throws ParseError on malformed input. */
JsonValue parseJson(std::string_view text);

class JsonWriter {
public:
	JsonWriter& beginObject();
	JsonWriter& endObject();
	JsonWriter& beginArray();
	JsonWriter& endArray();
	JsonWriter& key(std::string_view name);
	JsonWriter& value(std::string_view text);
	JsonWriter& value(const char* text) { return value(std::string_view(text)); }
	JsonWriter& value(const std::string& text) { return value(std::string_view(text)); }
	template <typename T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>, int> = 0>
	JsonWriter& value(T number) {
		return integer(static_cast<int64_t>(number));
	}
	JsonWriter& integer(int64_t number);
	JsonWriter& value(bool flag);
	JsonWriter& nullValue();
	JsonWriter& raw(std::string_view json);

	template <typename T>
	JsonWriter& field(std::string_view name, const T& v) {
		key(name);
		return value(v);
	}

	JsonWriter& stringArray(std::string_view name, const std::vector<std::string>& values);

	std::string& str() { return out_; }

	static void escape(std::string& out, std::string_view text);

private:
	void separator();

	std::string out_;
	std::vector<bool> first_;
	bool afterKey_ = false;
};

} // namespace jsc
