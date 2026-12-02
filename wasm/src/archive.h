// The in-memory model of a loaded class file or archive (LoadedArchive, ClassEntry, Indicator).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "util.h"

namespace jsc {

class JsonWriter;

enum class Severity { Info, Low, Medium, High, Critical };

inline const char* severityName(Severity severity) {
	switch (severity) {
		case Severity::Info: return "info";
		case Severity::Low: return "low";
		case Severity::Medium: return "medium";
		case Severity::High: return "high";
		default: return "critical";
	}
}

inline int severityWeight(Severity severity) {
	switch (severity) {
		case Severity::Info: return 0;
		case Severity::Low: return 4;
		case Severity::Medium: return 10;
		case Severity::High: return 25;
		default: return 45;
	}
}

/** Gson's enum lookup by @SerializedName (case-sensitive). */
inline bool parseSeverity(std::string_view text, Severity& severity) {
	static const std::pair<const char*, Severity> names[] = {{"info", Severity::Info}, {"low", Severity::Low},
			{"medium", Severity::Medium}, {"high", Severity::High}, {"critical", Severity::Critical}};
	for (const auto& [name, value] : names) {
		if (text == name) {
			severity = value;
			return true;
		}
	}
	return false;
}

struct ClassEntry {
	std::string path;
	std::string name;
	int major = 0;
	int access = 0;
	std::optional<std::string> superName;
	std::vector<std::string> interfaces;
	std::unordered_set<std::string> methods; // name + descriptor
	Bytes bytes;

	bool declares(const std::string& method, const std::string& descriptor) const { return methods.count(method + descriptor) > 0; }

	bool declaresName(const std::string& method) const {
		std::string prefix = method + "(";
		for (const auto& declared : methods)
			if (startsWith(declared, prefix)) return true;
		return false;
	}
};

struct Indicator {
	Severity severity = Severity::Info;
	std::string title;
	std::string detail;
	int count = 0;
	std::vector<std::string> examples;
};

struct ManifestInfo {
	std::optional<std::string> mainClass;
	std::vector<std::pair<std::string, std::string>> attributes;
	bool isSigned = false;
};

struct LoadedArchive {
	std::string id;
	std::string name;
	std::string type;
	uint64_t size = 0;
	std::string sha256;
	std::vector<ClassEntry> classes;
	int resourceCount = 0;
	int entryCount = 0;
	std::vector<std::string> nestedArchives;
	std::vector<std::pair<std::string, int>> javaVersions;
	std::optional<ManifestInfo> manifest;
	std::vector<Indicator> indicators;
	std::vector<std::string> errors;
	int errorCount = 0;
	int64_t loadMillis = 0;
	std::string loadedAt;
	uint64_t classBytes = 0;

	/** Builds the lookup tables; call once after the classes are final. */
	void index() {
		byPath_.clear();
		byName_.clear();
		classBytes = 0;
		for (size_t i = 0; i < classes.size(); i++) {
			byPath_.emplace(classes[i].path, i);
			byName_.emplace(classes[i].name, i);
			classBytes += classes[i].bytes.size();
		}
	}

	const ClassEntry* classAt(const std::string& path) const {
		auto it = byPath_.find(path);
		return it == byPath_.end() ? nullptr : &classes[it->second];
	}

	const ClassEntry* classNamed(const std::string& name) const {
		auto it = byName_.find(name);
		return it == byName_.end() ? nullptr : &classes[it->second];
	}

private:
	std::unordered_map<std::string, size_t> byPath_;
	std::unordered_map<std::string, size_t> byName_;
};

void writeIndicator(JsonWriter& json, const Indicator& indicator);

/** LoadedArchive.Summary as JSON. */
void writeSummary(JsonWriter& json, const LoadedArchive& archive);

} // namespace jsc
