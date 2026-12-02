// The in-process implementation of JScanner's REST API (com.jscanner.server.handler.impl.ApiHandler and
// RequestHandler). The browser front end sends the same requests it would send to the Java server, and receives
// the same JSON responses, but everything runs locally inside WebAssembly.
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <random>
#include <string>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#include <emscripten/version.h>
#define JSC_EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define JSC_EXPORT
#endif

#include "archive.h"
#include "classfile.h"
#include "json.h"
#include "loader.h"
#include "printer.h"
#include "runtime_index.h"
#include "scanner.h"
#include "util.h"

#if __has_include("build_info.h")
#include "build_info.h"
#endif

#ifndef JSCANNER_VERSION
#define JSCANNER_VERSION "dev"
#endif
#ifndef JSCANNER_ASM_VERSION
#define JSCANNER_ASM_VERSION "9.11.1"
#endif
#ifndef JSCANNER_JAVA_RELEASE
#define JSCANNER_JAVA_RELEASE "25"
#endif

namespace jsc {

namespace {

constexpr uint64_t MEGABYTE = 1024 * 1024;
constexpr uint64_t MAX_UPLOAD_BYTES = 512 * MEGABYTE;
constexpr size_t MAX_STORED_ARCHIVES = 16;
constexpr uint64_t MAX_STORED_BYTES = 1024 * MEGABYTE;
constexpr uint64_t MAX_JSON_BYTES = 4 * MEGABYTE;

struct Response {
	int status = 200;
	std::string body;
};

struct Request {
	std::string method;
	std::string path;                    // decoded path after "/api/"
	std::optional<std::string> rawQuery; // URI.getRawQuery()
	const uint8_t* body = nullptr;
	size_t bodyLength = 0;
	std::optional<std::string> fileName; // the X-File-Name header
};

/** ArchiveStore: an access-ordered LRU of the uploaded archives. */
class ArchiveStore {
public:
	void put(std::shared_ptr<LoadedArchive> archive) {
		archives_.push_back(archive);
		bytes_ += archive->classBytes;
		for (size_t i = 0; i < archives_.size() && archives_.size() > 1
				&& (archives_.size() > MAX_STORED_ARCHIVES || bytes_ > MAX_STORED_BYTES);) {
			if (archives_[i] == archive) {
				i++;
				continue;
			}
			bytes_ -= archives_[i]->classBytes;
			archives_.erase(archives_.begin() + static_cast<std::ptrdiff_t>(i));
		}
	}

	std::shared_ptr<LoadedArchive> get(const std::string& id) {
		for (size_t i = 0; i < archives_.size(); i++) {
			if (archives_[i]->id != id) continue;
			std::shared_ptr<LoadedArchive> archive = archives_[i];
			archives_.erase(archives_.begin() + static_cast<std::ptrdiff_t>(i));
			archives_.push_back(archive);
			return archive;
		}
		return nullptr;
	}

	bool remove(const std::string& id) {
		for (size_t i = 0; i < archives_.size(); i++) {
			if (archives_[i]->id != id) continue;
			bytes_ -= archives_[i]->classBytes;
			archives_.erase(archives_.begin() + static_cast<std::ptrdiff_t>(i));
			return true;
		}
		return false;
	}

	/** The archives, most recently used first. */
	std::vector<std::shared_ptr<LoadedArchive>> list() const { return {archives_.rbegin(), archives_.rend()}; }

	size_t size() const { return archives_.size(); }

private:
	std::vector<std::shared_ptr<LoadedArchive>> archives_; // eldest first
	uint64_t bytes_ = 0;
};

ArchiveStore& store() {
	static ArchiveStore instance;
	return instance;
}

std::string summaryJson(const LoadedArchive& archive) {
	JsonWriter json;
	writeSummary(json, archive);
	return std::move(json.str());
}

// ------------------------------------------------------------------ request helpers

int hexDigit(uint32_t c) {
	if (c >= '0' && c <= '9') return static_cast<int>(c - '0');
	if (c >= 'a' && c <= 'f') return static_cast<int>(c - 'a' + 10);
	if (c >= 'A' && c <= 'F') return static_cast<int>(c - 'A' + 10);
	return -1;
}

/** URLDecoder.decode(text, UTF_8). Throws HttpError(400) like the IllegalArgumentException it mirrors. */
std::string urlDecode(std::string_view text) {
	std::vector<uint32_t> chars;
	for (size_t i = 0; i < text.size();)
		chars.push_back(nextCodePoint(text, i));
	std::string out;
	size_t i = 0;
	while (i < chars.size()) {
		uint32_t c = chars[i];
		if (c == '+') {
			out += ' ';
			i++;
		} else if (c == '%') {
			std::vector<uint8_t> bytes;
			while (i + 2 < chars.size() && c == '%') {
				int value = 0;
				for (size_t k = 1; k <= 2; k++) {
					uint32_t digit = chars[i + k];
					int v = hexDigit(digit);
					if (v < 0) {
						std::string shown;
						appendUtf8(shown, digit);
						throw HttpError(400, "URLDecoder: Illegal hex characters in escape (%) pattern - not a hexadecimal digit: \""
								+ shown + "\" = " + std::to_string(digit));
					}
					value = (value << 4) + v;
				}
				bytes.push_back(static_cast<uint8_t>(value));
				i += 3;
				if (i < chars.size()) c = chars[i];
			}
			if (i < chars.size() && c == '%') throw HttpError(400, "URLDecoder: Incomplete trailing escape (%) pattern");
			out += javaDecodeUtf8(bytes.data(), bytes.size());
		} else {
			appendUtf8(out, c);
			i++;
		}
	}
	return out;
}

/** The percent-decoding of URI.getPath(). */
std::string decodePath(std::string_view path) {
	std::string bytes;
	for (size_t i = 0; i < path.size(); i++) {
		if (path[i] == '%' && i + 2 < path.size()) {
			int high = hexDigit(static_cast<uint8_t>(path[i + 1]));
			int low = hexDigit(static_cast<uint8_t>(path[i + 2]));
			if (high >= 0 && low >= 0) {
				bytes += static_cast<char>((high << 4) | low);
				i += 2;
				continue;
			}
		}
		bytes += path[i];
	}
	return javaDecodeUtf8(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

using Query = std::map<std::string, std::string>;

Query parseQuery(const Request& request) {
	Query parameters;
	if (!request.rawQuery || request.rawQuery->empty()) return parameters;
	std::string_view query = *request.rawQuery;
	size_t start = 0;
	while (start <= query.size()) {
		size_t end = query.find('&', start);
		if (end == std::string_view::npos) end = query.size();
		std::string_view pair = query.substr(start, end - start);
		start = end + 1;
		if (pair.empty()) continue;
		size_t equals = pair.find('=');
		std::string key = urlDecode(equals == std::string_view::npos ? pair : pair.substr(0, equals));
		std::string value = equals == std::string_view::npos ? "" : urlDecode(pair.substr(equals + 1));
		parameters.emplace(std::move(key), std::move(value));
	}
	return parameters;
}

const std::string* parameter(const Query& query, const std::string& name) {
	auto it = query.find(name);
	return it == query.end() ? nullptr : &it->second;
}

const std::string& required(const Query& query, const std::string& name) {
	const std::string* value = parameter(query, name);
	if (!value || value->empty()) throw HttpError(400, "Missing query parameter: " + name);
	return *value;
}

/** Integer.parseInt for ASCII digits. */
bool parseInt(std::string_view text, int& result) {
	if (text.empty()) return false;
	size_t i = 0;
	bool negative = false;
	if (text[0] == '-' || text[0] == '+') {
		negative = text[0] == '-';
		i = 1;
		if (text.size() == 1) return false;
	}
	int64_t value = 0;
	for (; i < text.size(); i++) {
		if (text[i] < '0' || text[i] > '9') return false;
		value = value * 10 + (text[i] - '0');
		if (value > 2147483648LL) return false;
	}
	if (negative) value = -value;
	if (value > 2147483647LL || value < -2147483648LL) return false;
	result = static_cast<int>(value);
	return true;
}

int integer(const Query& query, const std::string& name, int fallback, int min, int max) {
	const std::string* value = parameter(query, name);
	if (!value || value->empty()) return fallback;
	int parsed = 0;
	if (!parseInt(javaTrim(*value), parsed)) throw HttpError(400, "Query parameter " + name + " must be a number");
	return std::max(min, std::min(max, parsed));
}

void allow(const Request& request, std::initializer_list<const char*> allowed) {
	for (const char* candidate : allowed)
		if (request.method == candidate) return;
	throw HttpError(405, "Method " + request.method + " not allowed");
}

HttpError tooLarge(uint64_t maxBytes) {
	return HttpError(413, "The upload is larger than the " + std::to_string(maxBytes / MEGABYTE) + " MB limit");
}

/** String.split("/"): trailing empty strings are removed, an input without a separator is returned as is. */
std::vector<std::string> splitPath(const std::string& path) {
	std::vector<std::string> parts;
	if (path.find('/') == std::string::npos) return {path};
	size_t start = 0;
	while (true) {
		size_t end = path.find('/', start);
		if (end == std::string::npos) {
			parts.push_back(path.substr(start));
			break;
		}
		parts.push_back(path.substr(start, end - start));
		start = end + 1;
	}
	while (!parts.empty() && parts.back().empty())
		parts.pop_back();
	return parts;
}

// ------------------------------------------------------------------ scan requests (Gson)

const char* tokenName(const JsonValue& value) {
	switch (value.type) {
		case JsonValue::Type::Null: return "NULL";
		case JsonValue::Type::Bool: return "BOOLEAN";
		case JsonValue::Type::Number: return "NUMBER";
		case JsonValue::Type::String: return "STRING";
		case JsonValue::Type::Array: return "BEGIN_ARRAY";
		default: return "BEGIN_OBJECT";
	}
}

/** The last value of a member, like Gson's reflective adapter with duplicate names. */
const JsonValue* member(const JsonValue& object, std::string_view name) {
	const JsonValue* found = nullptr;
	for (size_t i = 0; i < object.keys.size(); i++)
		if (object.keys[i] == name) found = &object.items[i];
	return found;
}

std::optional<std::string> gsonString(const JsonValue& value, const std::string& path) {
	switch (value.type) {
		case JsonValue::Type::Null: return std::nullopt;
		case JsonValue::Type::String:
		case JsonValue::Type::Number: return value.string;
		case JsonValue::Type::Bool: return std::string(value.boolean ? "true" : "false");
		default:
			throw HttpError(400, std::string("java.lang.IllegalStateException: Expected a string but was ") + tokenName(value)
					+ " at path " + path);
	}
}

std::optional<std::vector<std::optional<std::string>>> gsonStringList(const JsonValue* value, const std::string& path) {
	if (!value || value->isNull()) return std::nullopt;
	if (!value->isArray())
		throw HttpError(400, std::string("java.lang.IllegalStateException: Expected BEGIN_ARRAY but was ") + tokenName(*value)
				+ " at path " + path);
	std::vector<std::optional<std::string>> list;
	for (size_t i = 0; i < value->items.size(); i++)
		list.push_back(gsonString(value->items[i], path + "[" + std::to_string(i) + "]"));
	return list;
}

struct RuleRequest {
	std::optional<std::string> owner;
	std::optional<std::vector<std::optional<std::string>>> methods;
};

struct ScanRequest {
	std::optional<std::vector<std::optional<std::string>>> profiles;
	std::optional<std::vector<std::optional<RuleRequest>>> rules;
	std::optional<std::vector<std::optional<std::string>>> strings;
};

void expectObject(const JsonValue& value, const std::string& path) {
	if (!value.isObject())
		throw HttpError(400, std::string("java.lang.IllegalStateException: Expected BEGIN_OBJECT but was ") + tokenName(value)
				+ " at path " + path);
}

std::optional<ScanRequest> readScanRequest(const Request& request) {
	if (request.bodyLength > MAX_JSON_BYTES) throw tooLarge(MAX_JSON_BYTES);
	std::string body = javaDecodeUtf8(request.body, request.bodyLength);
	if (isBlank(body)) return std::nullopt;
	JsonValue root;
	try {
		root = parseJson(body);
	} catch (const ParseError& e) {
		throw HttpError(400, "com.google.gson.stream.MalformedJsonException: " + e.message);
	}
	if (root.isNull()) return std::nullopt;
	expectObject(root, "$");
	ScanRequest scan;
	scan.profiles = gsonStringList(member(root, "profiles"), "$.profiles");
	scan.strings = gsonStringList(member(root, "strings"), "$.strings");
	if (const JsonValue* rules = member(root, "rules"); rules && !rules->isNull()) {
		if (!rules->isArray())
			throw HttpError(400, std::string("java.lang.IllegalStateException: Expected BEGIN_ARRAY but was ") + tokenName(*rules)
					+ " at path $.rules");
		scan.rules.emplace();
		for (size_t i = 0; i < rules->items.size(); i++) {
			const JsonValue& item = rules->items[i];
			std::string path = "$.rules[" + std::to_string(i) + "]";
			if (item.isNull()) {
				scan.rules->emplace_back();
				continue;
			}
			expectObject(item, path);
			RuleRequest rule;
			if (const JsonValue* owner = member(item, "owner")) rule.owner = gsonString(*owner, path + ".owner");
			rule.methods = gsonStringList(member(item, "methods"), path + ".methods");
			scan.rules->push_back(std::move(rule));
		}
	}
	return scan;
}

std::string scan(const LoadedArchive& archive, const std::optional<ScanRequest>& request) {
	std::vector<ThreatProfile> profiles;
	bool anyRequested = false;
	if (request && request->profiles) {
		anyRequested = true;
		for (ThreatProfile& profile : resolveProfiles(*request->profiles))
			profiles.push_back(std::move(profile));
	}
	if (request && (request->rules || request->strings)) {
		anyRequested = true;
		std::vector<ThreatRule> rules;
		if (request->rules)
			for (const auto& rule : *request->rules)
				if (rule && rule->owner && !isBlank(*rule->owner))
					rules.push_back(ThreatRule::of(&*rule->owner, rule->methods ? *rule->methods : std::vector<std::optional<std::string>>{}));
		ThreatProfile custom = customProfile(std::move(rules), request->strings ? *request->strings : std::vector<std::optional<std::string>>{});
		if (!custom.rules.empty() || !custom.strings.empty()) profiles.push_back(std::move(custom));
	}
	if (!anyRequested) profiles = builtInProfiles();
	if (profiles.empty()) throw HttpError(400, "Select at least one threat profile or custom rule");
	return scanArchive(archive, profiles, runtimeIndex());
}

// ------------------------------------------------------------------ endpoints

std::string newId() {
	static std::mt19937_64 random = [] {
		std::random_device device;
		std::seed_seq seed{device(), device(), device(), device(), device(), device(), device(), device()};
		return std::mt19937_64(seed);
	}();
	uint8_t bytes[16];
	for (int i = 0; i < 16; i += 8) {
		uint64_t value = random();
		std::memcpy(bytes + i, &value, 8);
	}
	bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0F) | 0x40);
	bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3F) | 0x80);
	static const char* digits = "0123456789abcdef";
	std::string id;
	for (int i = 0; i < 16; i++) {
		if (i == 4 || i == 6 || i == 8 || i == 10) id += '-';
		id += digits[bytes[i] >> 4];
		id += digits[bytes[i] & 15];
	}
	return id;
}

/** Instant.now().toString() with millisecond precision. */
std::string nowIso() {
	int64_t millis = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	std::time_t seconds = static_cast<std::time_t>(millis / 1000);
	std::tm utc{};
	gmtime_r(&seconds, &utc);
	char buffer[40];
	std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%S", &utc);
	std::string text(buffer);
	if (millis % 1000 != 0) {
		char fraction[8];
		std::snprintf(fraction, sizeof fraction, ".%03d", static_cast<int>(millis % 1000));
		text += fraction;
	}
	return text + "Z";
}

std::string info() {
	JsonWriter json;
	json.beginObject();
	json.field("name", "JScanner");
	json.field("version", JSCANNER_VERSION);
	int release = std::atoi(JSCANNER_JAVA_RELEASE);
	json.key("java").beginObject();
	json.field("version", JSCANNER_JAVA_RELEASE);
	json.field("feature", release);
	json.field("vendor", "Emscripten");
	json.field("vm", "WebAssembly");
	json.field("release", JSCANNER_JAVA_RELEASE);
	json.endObject();
	json.key("engine").beginObject();
	json.field("name", "WebAssembly");
#ifdef __EMSCRIPTEN__
	json.field("compiler", "Emscripten " + std::to_string(__EMSCRIPTEN_MAJOR__) + "." + std::to_string(__EMSCRIPTEN_MINOR__) + "."
			+ std::to_string(__EMSCRIPTEN_TINY__));
#else
	json.field("compiler", "native");
#endif
	json.endObject();
	json.key("asm").beginObject();
	json.field("version", JSCANNER_ASM_VERSION " (C++ port)");
	json.field("newestClassFile", javaVersion(MAX_SUPPORTED_MAJOR));
	json.endObject();
	const RuntimeIndex& index = runtimeIndex();
	json.key("runtimeIndex").beginObject();
	json.field("ready", index.ready());
	if (index.ready()) {
		json.field("classes", static_cast<int64_t>(index.size()));
		json.field("buildMillis", index.buildMillis());
	}
	json.endObject();
	json.field("profiles", static_cast<int64_t>(builtInProfiles().size()));
	json.field("maxUploadBytes", static_cast<int64_t>(MAX_UPLOAD_BYTES));
	json.field("archives", static_cast<int64_t>(store().size()));
	json.endObject();
	return std::move(json.str());
}

Response runtime(const Request& request, const std::vector<std::string>& parts) {
	allow(request, {"GET"});
	Query query = parseQuery(request);
	std::string action = parts.size() > 1 ? parts[1] : "";
	const RuntimeIndex& index = runtimeIndex();
	JsonWriter json;
	if (action == "classes") {
		const std::string* q = parameter(query, "q");
		int limit = integer(query, "limit", 25, 1, 200);
		json.beginArray();
		for (const RuntimeClass* runtimeClass : index.search(q ? *q : "", limit)) {
			json.beginObject();
			json.field("name", runtimeClass->name);
			json.field("module", runtimeClass->module);
			json.field("public", runtimeClass->isPublic());
			json.field("methods", static_cast<int64_t>(runtimeClass->methods.size()));
			json.endObject();
		}
		json.endArray();
	} else if (action == "class") {
		const std::string& name = required(query, "name");
		const RuntimeClass* runtimeClass = index.find(name);
		if (!runtimeClass) throw HttpError(404, "No such class in the Java runtime: " + name);
		json.beginObject();
		json.field("name", runtimeClass->name);
		json.field("module", runtimeClass->module);
		json.field("public", runtimeClass->isPublic());
		if (runtimeClass->superName) json.field("superName", *runtimeClass->superName);
		json.stringArray("interfaces", runtimeClass->interfaces);
		json.stringArray("methods", runtimeClass->methods);
		json.endObject();
	} else {
		throw HttpError(404, "Unknown runtime endpoint");
	}
	return {200, std::move(json.str())};
}

Response upload(const Request& request) {
	if (request.bodyLength > MAX_UPLOAD_BYTES) throw tooLarge(MAX_UPLOAD_BYTES);
	Query query = parseQuery(request);
	const std::string* queryName = parameter(query, "name");
	std::optional<std::string> name;
	if (queryName && !isBlank(*queryName)) name = *queryName;
	else name = request.fileName;
	if (request.bodyLength == 0) throw HttpError(400, "The upload is empty");
	auto archive = std::make_shared<LoadedArchive>();
	try {
		*archive = loadArchive(request.body, request.bodyLength, name ? *name : std::string());
	} catch (const ParseError& e) {
		throw HttpError(422, e.message == "EOFException" ? "Unreadable archive" : e.message);
	}
	archive->id = newId();
	archive->loadedAt = nowIso();
	store().put(archive);
	return {201, summaryJson(*archive)};
}

std::shared_ptr<LoadedArchive> require(std::shared_ptr<LoadedArchive> archive) {
	if (!archive) throw HttpError(404, "Unknown archive. It may have been removed from memory; please upload it again.");
	return archive;
}

const ClassEntry& classEntry(const LoadedArchive& archive, const Query& query) {
	const ClassEntry* entry = archive.classAt(required(query, "path"));
	if (!entry) throw HttpError(404, "No class at " + *parameter(query, "path"));
	return *entry;
}

template <typename Function>
auto parsed(Function function) -> decltype(function()) {
	try {
		return function();
	} catch (const HttpError&) {
		throw;
	} catch (const ParseError& e) {
		throw HttpError(422, "The class file could not be parsed: " + e.message);
	}
}

std::string classes(const LoadedArchive& archive, const Query& query) {
	const std::string* q = parameter(query, "q");
	std::string filter = javaLower(javaTrim(q ? *q : ""));
	int limit = integer(query, "limit", 2000, 1, 50000);
	JsonWriter json;
	json.beginObject();
	json.field("total", static_cast<int64_t>(archive.classes.size()));
	JsonWriter list;
	list.beginArray();
	int matched = 0;
	for (const ClassEntry& entry : archive.classes) {
		if (!filter.empty() && javaLower(entry.path).find(filter) == std::string::npos
				&& javaLower(dottedName(entry.name)).find(filter) == std::string::npos)
			continue;
		if (++matched > limit) continue;
		list.beginObject();
		list.field("path", entry.path);
		list.field("name", entry.name);
		list.field("javaVersion", javaVersion(entry.major));
		list.field("methods", static_cast<int64_t>(entry.methods.size()));
		list.field("size", static_cast<int64_t>(entry.bytes.size()));
		list.endObject();
	}
	list.endArray();
	json.field("matched", matched);
	json.field("truncated", matched > limit);
	json.key("classes").raw(list.str());
	json.endObject();
	return std::move(json.str());
}

Response archives(const Request& request, const std::vector<std::string>& parts) {
	if (parts.size() == 1) {
		allow(request, {"GET", "POST"});
		if (request.method == "POST") return upload(request);
		JsonWriter json;
		json.beginArray();
		for (const auto& archive : store().list())
			writeSummary(json, *archive);
		json.endArray();
		return {200, std::move(json.str())};
	}
	std::shared_ptr<LoadedArchive> archive = store().get(parts[1]);
	if (parts.size() == 2) {
		allow(request, {"GET", "DELETE"});
		if (request.method == "DELETE") {
			if (!store().remove(parts[1])) throw HttpError(404, "Unknown archive");
			return {204, ""};
		}
		return {200, summaryJson(*require(archive))};
	}
	require(archive);
	Query query = parseQuery(request);
	const std::string& action = parts[2];
	if (action == "scan") {
		allow(request, {"POST"});
		return {200, scan(*archive, readScanRequest(request))};
	}
	if (action == "classes") {
		allow(request, {"GET"});
		return {200, classes(*archive, query)};
	}
	if (action == "class") {
		allow(request, {"GET"});
		const ClassEntry& entry = classEntry(*archive, query);
		return {200, parsed([&] { return describeClass(entry); })};
	}
	if (action == "bytecode") {
		allow(request, {"GET"});
		const ClassEntry& entry = classEntry(*archive, query);
		if (parameter(query, "full")) {
			std::string text = parsed([&] { return classText(entry); });
			JsonWriter json;
			json.beginObject().field("path", entry.path).field("text", text).endObject();
			return {200, std::move(json.str())};
		}
		const std::string& method = required(query, "method");
		int insn = integer(query, "insn", -1, -1, 2147483647);
		std::string listing;
		bool found = parsed([&] { return methodListing(entry, method, parameter(query, "desc"), insn, listing); });
		if (!found) throw HttpError(404, "No such method: " + method);
		return {200, std::move(listing)};
	}
	throw HttpError(404, "Unknown archive endpoint: " + action);
}

Response execute(const Request& request) {
	std::string path = request.path;
	if (endsWith(path, "/")) path.pop_back();
	std::vector<std::string> parts = splitPath(path);
	if (parts.empty()) throw std::runtime_error("java.lang.ArrayIndexOutOfBoundsException: Index 0 out of bounds for length 0");
	const std::string& endpoint = parts[0];
	if (endpoint == "info") {
		allow(request, {"GET"});
		return {200, info()};
	}
	if (endpoint == "profiles") {
		allow(request, {"GET"});
		JsonWriter json;
		writeProfiles(json, builtInProfiles());
		return {200, std::move(json.str())};
	}
	if (endpoint == "runtime") return runtime(request, parts);
	if (endpoint == "archives") return archives(request, parts);
	throw HttpError(404, "Unknown API endpoint: /api/" + path);
}

Response error(int status, const std::string& message) {
	JsonWriter json;
	json.beginObject().field("error", message).field("status", status).endObject();
	return {status, std::move(json.str())};
}

Response handle(const Request& request) {
	try {
		return execute(request);
	} catch (const HttpError& e) {
		return error(e.status, e.message);
	} catch (const std::bad_alloc&) {
		return error(500, "Internal error: java.lang.OutOfMemoryError: the browser ran out of WebAssembly memory");
	} catch (const ParseError& e) {
		return error(500, "Internal error: " + e.message);
	} catch (const std::exception& e) {
		return error(500, std::string("Internal error: ") + e.what());
	}
}

char* toCString(const Response& response) {
	std::string status = std::to_string(response.status);
	char* out = static_cast<char*>(std::malloc(status.size() + response.body.size() + 1));
	if (!out) return nullptr;
	std::memcpy(out, status.data(), status.size());
	std::memcpy(out + status.size(), response.body.data(), response.body.size());
	out[status.size() + response.body.size()] = '\0';
	return out;
}

} // namespace

} // namespace jsc

extern "C" {

/**
 * Handles an API request. url is the request target ("/api/..." or "api/...", with an optional raw query). The
 * body is malloc'd by the caller and owned (freed) by the engine. Returns a malloc'd string: the three-digit HTTP
 * status followed by the JSON body. The caller frees it.
 */
JSC_EXPORT char* jsc_request(const char* method, const char* url, uint8_t* body, size_t bodyLength, const char* fileName) {
	std::unique_ptr<uint8_t, decltype(&std::free)> owned(body, &std::free);
	jsc::Request request;
	jsc::Response response;
	try {
		request.method = method ? method : "GET";
		std::string_view target = url ? url : "";
		size_t hash = target.find('#');
		if (hash != std::string_view::npos) target = target.substr(0, hash);
		size_t question = target.find('?');
		std::string_view rawPath = target.substr(0, question);
		if (question != std::string_view::npos) request.rawQuery = std::string(target.substr(question + 1));
		while (jsc::startsWith(rawPath, "./")) rawPath.remove_prefix(2);
		if (jsc::startsWith(rawPath, "/")) rawPath.remove_prefix(1);
		if (!jsc::startsWith(rawPath, "api/")) {
			response = jsc::error(404, "Not found");
		} else {
			request.path = jsc::decodePath(rawPath.substr(4));
			request.body = body;
			request.bodyLength = body ? bodyLength : 0;
			if (fileName && *fileName) request.fileName = std::string(fileName);
			response = jsc::handle(request);
		}
	} catch (const std::bad_alloc&) {
		response = {500, "{\"error\":\"Internal error: out of memory\",\"status\":500}"};
	}
	return jsc::toCString(response);
}

/** Loads the gzip-compressed JDK class index. The data is owned (freed) by the engine. Returns null or a malloc'd error message. */
JSC_EXPORT char* jsc_load_runtime(uint8_t* data, size_t length) {
	std::unique_ptr<uint8_t, decltype(&std::free)> owned(data, &std::free);
	try {
		jsc::runtimeIndex().load(data, length);
		return nullptr;
	} catch (const std::exception& e) {
		return strdup(e.what());
	}
}

}
