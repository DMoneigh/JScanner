// Threat profiles and the bytecode threat scanner, mirroring com.jscanner.scan.ThreatScanner, TypeHierarchy,
// ThreatProfile(s), ThreatRule and ScanReport.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "archive.h"
#include "runtime_index.h"

namespace jsc {

class JsonWriter;

struct ThreatRule {
	std::string owner;
	std::vector<std::string> methods; // insertion-ordered set

	/** The record constructor: owner via ClassFiles.internalName, methods without blanks and "*". Throws HttpError(400). */
	static ThreatRule of(const std::string* owner, const std::vector<std::optional<std::string>>& methods);

	bool anyMethod() const { return methods.empty(); }
	bool matches(const std::string& method) const;
};

struct ThreatProfile {
	std::string id;
	std::string name;
	Severity severity = Severity::Medium;
	std::string description;
	std::vector<ThreatRule> rules;
	std::vector<std::string> strings;
};

/** The built-in profiles from threat-profiles.json. */
const std::vector<ThreatProfile>& builtInProfiles();

/** ThreatProfiles.resolve. Throws HttpError(400, "Unknown threat profile: ..."). */
std::vector<ThreatProfile> resolveProfiles(const std::vector<std::optional<std::string>>& ids);

/** ThreatProfile.custom(rules, strings). */
ThreatProfile customProfile(std::vector<ThreatRule> rules, const std::vector<std::optional<std::string>>& strings);

void writeProfiles(JsonWriter& json, const std::vector<ThreatProfile>& profiles);

/** ThreatScanner.scan as ScanReport JSON. */
std::string scanArchive(const LoadedArchive& archive, const std::vector<ThreatProfile>& profiles, const RuntimeIndex& runtime);

} // namespace jsc
