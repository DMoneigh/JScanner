#include "scanner.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <unordered_map>
#include <unordered_set>

#include "classfile.h"
#include "json.h"

namespace jsc {

namespace {

const unsigned char PROFILES_JSON[] = {
#include "profiles_json.inc"
};

constexpr size_t MAX_LOCATIONS_PER_API = 250;
constexpr size_t MAX_SUPERTYPES = 128;
constexpr const char* STRING_CATEGORY_ID = "class-name-strings";
constexpr const char* KIND_CALL = "call";
constexpr const char* KIND_METHOD_REFERENCE = "method-reference";
constexpr const char* KIND_BOOTSTRAP = "bootstrap";
constexpr const char* KIND_METHOD_HANDLE = "method-handle";
constexpr const char* KIND_STRING = "string";

std::vector<std::optional<std::string>> optionalStrings(const JsonValue* array) {
	std::vector<std::optional<std::string>> values;
	if (!array || !array->isArray()) return values;
	for (const JsonValue& item : array->items) {
		if (item.isNull()) values.emplace_back();
		else values.emplace_back(item.string);
	}
	return values;
}

std::vector<ThreatProfile> parseBuiltInProfiles() {
	JsonValue root = parseJson(std::string_view(reinterpret_cast<const char*>(PROFILES_JSON), sizeof(PROFILES_JSON) - 1));
	std::vector<ThreatProfile> profiles;
	for (const JsonValue& item : root.items) {
		ThreatProfile profile;
		if (const JsonValue* id = item.get("id")) profile.id = id->string;
		if (const JsonValue* name = item.get("name")) profile.name = name->string;
		const JsonValue* severity = item.get("severity");
		if (!severity || !severity->isString() || !parseSeverity(severity->string, profile.severity)) profile.severity = Severity::Medium;
		if (const JsonValue* description = item.get("description"); description && description->isString())
			profile.description = description->string;
		if (const JsonValue* rules = item.get("rules"); rules && rules->isArray()) {
			for (const JsonValue& rule : rules->items) {
				const JsonValue* owner = rule.get("owner");
				const std::string* ownerName = owner && owner->isString() ? &owner->string : nullptr;
				profile.rules.push_back(ThreatRule::of(ownerName, optionalStrings(rule.get("methods"))));
			}
		}
		for (const auto& value : optionalStrings(item.get("strings")))
			if (value && !isBlank(*value)) profile.strings.push_back(*value);
		profiles.push_back(std::move(profile));
	}
	return profiles;
}

struct Location {
	const std::string* path;
	const std::string* className;
	const std::string* method;
	const std::string* methodDesc;
	int line;
	int insn;
	const char* kind;
	std::optional<std::string> calledAs;
	std::optional<std::string> targetDesc;
};

struct ApiAccumulator {
	std::string owner;
	std::string name;
	int count = 0;
	std::vector<const char*> kinds;
	std::vector<std::string> via;
	std::unordered_set<std::string> viaSeen;
	std::vector<Location> locations;
};

/** An insertion-ordered map of API accumulators (LinkedHashMap<String, ApiAccumulator>). */
struct ApiResults {
	std::vector<ApiAccumulator> items;
	std::unordered_map<std::string, size_t> index;

	ApiAccumulator& get(const std::string& owner, const std::string& name) {
		auto [it, added] = index.emplace(owner + '#' + name, items.size());
		if (added) {
			items.emplace_back();
			items.back().owner = owner;
			items.back().name = name;
		}
		return items[it->second];
	}
};

struct Site {
	const ClassEntry* entry;
	const std::string* className;
	const std::string* method;
	const std::string* methodDesc;
	int line;
	int insn;
};

struct RuleRef {
	int profile;
	const ThreatRule* rule;
};

struct StringRule {
	int profile;
	std::string pattern;
	std::string lowerPattern;
};

struct Candidate {
	int profile;
	const ThreatRule* rule;
	bool inherited;
};

class TypeHierarchy {
public:
	TypeHierarchy(const LoadedArchive& archive, const RuntimeIndex& runtime) : archive_(archive), runtime_(runtime) {}

	const std::vector<std::string>& supertypes(const std::string& type) {
		auto cached = cache_.find(type);
		if (cached != cache_.end()) return cached->second;
		std::vector<std::string> seen;
		std::unordered_set<std::string> seenSet;
		std::vector<std::string> initial = directSupertypes(type);
		std::deque<std::string> queue(initial.begin(), initial.end());
		while (!queue.empty() && seen.size() < MAX_SUPERTYPES) {
			std::string next = std::move(queue.front());
			queue.pop_front();
			if (next != type && seenSet.insert(next).second) {
				seen.push_back(next);
				for (std::string& supertype : directSupertypes(next))
					queue.push_back(std::move(supertype));
			}
		}
		return cache_.emplace(type, std::move(seen)).first->second;
	}

	bool declares(const std::string& type, const std::string& method) const {
		if (const ClassEntry* entry = archive_.classNamed(type)) return entry->declaresName(method);
		const RuntimeClass* runtimeClass = runtime_.find(type);
		return runtimeClass && runtimeClass->declares(method);
	}

private:
	std::vector<std::string> directSupertypes(const std::string& type) const {
		std::vector<std::string> supertypes;
		if (const ClassEntry* entry = archive_.classNamed(type)) {
			if (entry->superName) supertypes.push_back(*entry->superName);
			supertypes.insert(supertypes.end(), entry->interfaces.begin(), entry->interfaces.end());
			return supertypes;
		}
		if (startsWith(type, "[")) return supertypes;
		if (const RuntimeClass* runtimeClass = runtime_.find(type)) {
			if (runtimeClass->superName) supertypes.push_back(*runtimeClass->superName);
			supertypes.insert(supertypes.end(), runtimeClass->interfaces.begin(), runtimeClass->interfaces.end());
		}
		return supertypes;
	}

	const LoadedArchive& archive_;
	const RuntimeIndex& runtime_;
	std::unordered_map<std::string, std::vector<std::string>> cache_;
};

struct Category {
	std::string id;
	std::string name;
	Severity severity;
	std::string description;
	int findings = 0;
	std::vector<const ApiAccumulator*> apis;
};

class Scanner {
public:
	Scanner(const LoadedArchive& archive, const std::vector<ThreatProfile>& profiles, const RuntimeIndex& runtime)
		: archive_(archive), profiles_(profiles), hierarchy_(archive, runtime), results_(profiles.size()), matched_(profiles.size()) {
		for (size_t i = 0; i < profiles_.size(); i++) {
			for (const ThreatRule& rule : profiles_[i].rules)
				rulesByOwner_[rule.owner].push_back({static_cast<int>(i), &rule});
			for (const std::string& pattern : profiles_[i].strings)
				stringRules_.push_back({static_cast<int>(i), pattern, javaLower(pattern)});
		}
	}

	std::string run() {
		auto start = std::chrono::steady_clock::now();
		ParseOptions options;
		options.code = true;
		for (const ClassEntry& entry : archive_.classes) {
			ClassModel node;
			try {
				node = parseClass(entry.bytes.data(), entry.bytes.size(), options);
			} catch (const std::bad_alloc&) {
				throw;
			} catch (const std::exception&) {
				failedClasses_++;
				continue;
			}
			for (const Method& method : node.methods)
				scanMethod(entry, node, method);
		}
		int64_t duration = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
		return buildReport(duration);
	}

private:
	void scanMethod(const ClassEntry& entry, const ClassModel& node, const Method& method) {
		methods_++;
		int line = -1;
		int index = 0;
		for (const Node& insn : method.nodes) {
			if (insn.opcode >= 0) instructions_++;
			Site site{&entry, &node.name, &method.name, &method.desc, line, index};
			switch (insn.kind) {
				case NodeKind::Line:
					line = insn.value;
					break;
				case NodeKind::Method:
					check(insn.owner, insn.name, insn.desc, KIND_CALL, site);
					break;
				case NodeKind::Indy:
					check(insn.bsm.owner, insn.bsm.name, insn.bsm.desc, KIND_BOOTSTRAP, site);
					for (const Constant& argument : insn.args)
						constant(argument, KIND_METHOD_REFERENCE, site);
					break;
				case NodeKind::Ldc:
					if (insn.cst.kind == Constant::String || insn.cst.kind == Constant::MethodHandle || insn.cst.kind == Constant::Dynamic)
						constant(insn.cst, KIND_METHOD_HANDLE, site);
					break;
				default:
					break;
			}
			index++;
		}
	}

	void constant(const Constant& value, const char* handleKind, const Site& site) {
		switch (value.kind) {
			case Constant::MethodHandle:
				check(value.handle->owner, value.handle->name, value.handle->desc, handleKind, site);
				break;
			case Constant::Dynamic: {
				const Handle& bootstrap = value.condy->bsm;
				check(bootstrap.owner, bootstrap.name, bootstrap.desc, KIND_BOOTSTRAP, site);
				for (const Constant& argument : value.condy->args)
					constant(argument, KIND_METHOD_HANDLE, site);
				break;
			}
			case Constant::String:
				classNameString(value.s, site);
				stringPatterns(value.s, site);
				break;
			default:
				break;
		}
	}

	void stringPatterns(const std::string& string, const Site& site) {
		if (stringRules_.empty()) return;
		size_t length = javaLength(string);
		if (length < 3) return;
		std::string lower = javaLower(string);
		std::string shown = length > 300 ? javaPrefix(string, 300) + "\u2026" : string;
		for (const StringRule& rule : stringRules_)
			if (lower.find(rule.lowerPattern) != std::string::npos)
				record(results_[rule.profile], "", rule.pattern, KIND_STRING, nullptr, &shown, site);
	}

	void classNameString(const std::string& string, const Site& site) {
		if (string.size() < 5 || string.find(' ') != std::string::npos) return;
		size_t length = javaLength(string);
		if (length < 5 || length > 200) return;
		if (string.find('.') == std::string::npos && string.find('/') == std::string::npos) return;
		std::string owner = internalName(string);
		if (!rulesByOwner_.count(owner)) return;
		record(stringResults_, owner, "*", KIND_STRING, nullptr, nullptr, site);
	}

	void check(const std::string& owner, const std::string& name, const std::string& desc, const char* kind, const Site& site) {
		auto cached = candidates_.find(owner);
		if (cached == candidates_.end()) cached = candidates_.emplace(owner, candidatesFor(owner)).first;
		const std::vector<Candidate>& list = cached->second;
		if (list.empty()) return;
		std::fill(matched_.begin(), matched_.end(), false);
		for (const Candidate& candidate : list) {
			if (matched_[candidate.profile] || !candidate.rule->matches(name)) continue;
			if (candidate.inherited) {
				const ClassEntry* own = archive_.classNamed(owner);
				if (own && own->declares(name, desc)) continue;
				if (candidate.rule->anyMethod() && !hierarchy_.declares(candidate.rule->owner, name)) continue;
			}
			matched_[candidate.profile] = true;
			record(results_[candidate.profile], candidate.rule->owner, name, kind, candidate.inherited ? &owner : nullptr, &desc, site);
		}
	}

	std::vector<Candidate> candidatesFor(const std::string& owner) {
		std::vector<Candidate> list;
		if (auto it = rulesByOwner_.find(owner); it != rulesByOwner_.end())
			for (const RuleRef& ref : it->second)
				list.push_back({ref.profile, ref.rule, false});
		for (const std::string& supertype : hierarchy_.supertypes(owner))
			if (auto it = rulesByOwner_.find(supertype); it != rulesByOwner_.end())
				for (const RuleRef& ref : it->second)
					list.push_back({ref.profile, ref.rule, true});
		return list;
	}

	void record(ApiResults& target, const std::string& owner, const std::string& name, const char* kind, const std::string* calledAs,
			const std::string* targetDesc, const Site& site) {
		ApiAccumulator& api = target.get(owner, name);
		api.count++;
		if (std::find_if(api.kinds.begin(), api.kinds.end(), [&](const char* k) { return std::string_view(k) == kind; }) == api.kinds.end())
			api.kinds.push_back(kind);
		if (calledAs && api.viaSeen.insert(*calledAs).second) api.via.push_back(*calledAs);
		if (api.locations.size() < MAX_LOCATIONS_PER_API) {
			Location location{&site.entry->path, nullptr, nullptr, nullptr, site.line, site.insn, kind, std::nullopt, std::nullopt};
			// Names are copied: the class models are released while scanning.
			location.className = intern(*site.className);
			location.method = intern(*site.method);
			location.methodDesc = intern(*site.methodDesc);
			if (calledAs) location.calledAs = *calledAs;
			if (targetDesc) location.targetDesc = *targetDesc;
			api.locations.push_back(std::move(location));
		}
	}

	const std::string* intern(const std::string& value) { return &*pool_.insert(value).first; }

	static std::optional<Category> category(const std::string& id, const std::string& name, Severity severity,
			const std::string& description, const ApiResults& found) {
		if (found.items.empty()) return std::nullopt;
		Category category{id, name, severity, description, 0, {}};
		for (const ApiAccumulator& api : found.items)
			category.apis.push_back(&api);
		std::stable_sort(category.apis.begin(), category.apis.end(), [](const ApiAccumulator* a, const ApiAccumulator* b) {
			if (a->count != b->count) return a->count > b->count;
			if (a->owner != b->owner) return a->owner < b->owner;
			return a->name < b->name;
		});
		for (const ApiAccumulator* api : category.apis)
			category.findings += api->count;
		return category;
	}

	std::string buildReport(int64_t durationMs) {
		std::vector<Category> categories;
		int findings = 0;
		int apiCount = 0;
		for (size_t i = 0; i < profiles_.size(); i++) {
			const ThreatProfile& profile = profiles_[i];
			std::optional<Category> found = category(profile.id, profile.name, profile.severity, profile.description, results_[i]);
			if (!found) continue;
			findings += found->findings;
			apiCount += static_cast<int>(found->apis.size());
			categories.push_back(std::move(*found));
		}
		std::optional<Category> strings = category(STRING_CATEGORY_ID, "Flagged class names in strings", Severity::Medium,
				"String constants that spell out a flagged class name, e.g. Class.forName(\"java.lang.Runtime\"). "
				"Malware uses reflection like this to hide which APIs it calls.",
				stringResults_);
		if (strings) {
			findings += strings->findings;
			apiCount += static_cast<int>(strings->apis.size());
			categories.push_back(std::move(*strings));
		}
		std::stable_sort(categories.begin(), categories.end(), [](const Category& a, const Category& b) {
			if (a.severity != b.severity) return static_cast<int>(a.severity) > static_cast<int>(b.severity);
			return a.findings > b.findings;
		});

		double score = 0;
		for (const Category& category : categories)
			score += severityWeight(category.severity) * (1 + 0.25 * std::min(static_cast<int>(category.apis.size()) - 1, 4));
		for (const Indicator& indicator : archive_.indicators)
			score += severityWeight(indicator.severity) * 0.6;
		int risk = static_cast<int>(std::min<int64_t>(100, static_cast<int64_t>(std::floor(score + 0.5))));
		const char* level = risk == 0 ? "clean" : risk < 15 ? "low" : risk < 40 ? "medium" : risk < 70 ? "high" : "critical";

		JsonWriter json;
		json.beginObject();
		json.key("archive");
		writeSummary(json, archive_);
		json.key("profiles").beginArray();
		for (const ThreatProfile& profile : profiles_)
			json.value(profile.id);
		json.endArray();
		json.key("risk").beginObject().field("score", risk).field("level", level).endObject();
		json.key("stats").beginObject();
		json.field("classes", static_cast<int64_t>(archive_.classes.size()) - failedClasses_);
		json.field("methods", methods_);
		json.field("instructions", instructions_);
		json.field("findings", findings);
		json.field("apis", apiCount);
		json.field("failedClasses", failedClasses_);
		json.endObject();
		json.key("categories").beginArray();
		for (const Category& category : categories) {
			json.beginObject();
			json.field("id", category.id);
			json.field("name", category.name);
			json.field("severity", severityName(category.severity));
			json.field("description", category.description);
			json.field("findings", category.findings);
			json.key("apis").beginArray();
			for (const ApiAccumulator* api : category.apis) {
				json.beginObject();
				json.field("owner", api->owner);
				json.field("name", api->name);
				json.field("count", api->count);
				json.key("kinds").beginArray();
				for (const char* kind : api->kinds)
					json.value(kind);
				json.endArray();
				json.stringArray("calledVia", api->via);
				json.key("locations").beginArray();
				for (const Location& location : api->locations) {
					json.beginObject();
					json.field("path", *location.path);
					json.field("className", *location.className);
					json.field("method", *location.method);
					json.field("methodDesc", *location.methodDesc);
					json.field("line", location.line);
					json.field("insn", location.insn);
					json.field("kind", location.kind);
					if (location.calledAs) json.field("calledAs", *location.calledAs);
					if (location.targetDesc) json.field("targetDesc", *location.targetDesc);
					json.endObject();
				}
				json.endArray();
				json.field("truncated", api->count > static_cast<int>(api->locations.size()));
				json.endObject();
			}
			json.endArray();
			json.endObject();
		}
		json.endArray();
		json.key("indicators").beginArray();
		for (const Indicator& indicator : archive_.indicators)
			writeIndicator(json, indicator);
		json.endArray();
		json.field("durationMs", durationMs);
		json.endObject();
		return std::move(json.str());
	}

	const LoadedArchive& archive_;
	const std::vector<ThreatProfile>& profiles_;
	TypeHierarchy hierarchy_;
	std::unordered_map<std::string, std::vector<RuleRef>> rulesByOwner_;
	std::vector<StringRule> stringRules_;
	std::unordered_map<std::string, std::vector<Candidate>> candidates_;
	std::vector<ApiResults> results_;
	ApiResults stringResults_;
	std::vector<char> matched_;
	std::unordered_set<std::string> pool_;
	int methods_ = 0;
	int64_t instructions_ = 0;
	int failedClasses_ = 0;
};

} // namespace

ThreatRule ThreatRule::of(const std::string* owner, const std::vector<std::optional<std::string>>& methods) {
	if (!owner || isBlank(*owner)) throw HttpError(400, "A threat rule needs an owner class");
	ThreatRule rule;
	rule.owner = internalName(*owner);
	for (const auto& method : methods) {
		if (!method || isBlank(*method) || *method == "*") continue;
		std::string trimmed(javaTrim(*method));
		if (std::find(rule.methods.begin(), rule.methods.end(), trimmed) == rule.methods.end()) rule.methods.push_back(trimmed);
	}
	return rule;
}

bool ThreatRule::matches(const std::string& method) const {
	return anyMethod() || std::find(methods.begin(), methods.end(), method) != methods.end();
}

const std::vector<ThreatProfile>& builtInProfiles() {
	static const std::vector<ThreatProfile> profiles = parseBuiltInProfiles();
	return profiles;
}

std::vector<ThreatProfile> resolveProfiles(const std::vector<std::optional<std::string>>& ids) {
	std::vector<ThreatProfile> profiles;
	for (const auto& id : ids) {
		if (!id || isBlank(*id)) continue;
		std::string_view wanted = javaTrim(*id);
		const ThreatProfile* found = nullptr;
		for (const ThreatProfile& profile : builtInProfiles()) {
			if (equalsIgnoreCase(profile.id, wanted)) {
				found = &profile;
				break;
			}
		}
		if (!found) throw HttpError(400, "Unknown threat profile: " + *id);
		profiles.push_back(*found);
	}
	return profiles;
}

ThreatProfile customProfile(std::vector<ThreatRule> rules, const std::vector<std::optional<std::string>>& strings) {
	ThreatProfile profile;
	profile.id = "custom";
	profile.name = "Custom rules";
	profile.severity = Severity::Medium;
	profile.description = "Classes, methods and strings you selected manually.";
	profile.rules = std::move(rules);
	for (const auto& value : strings)
		if (value && !isBlank(*value)) profile.strings.push_back(*value);
	return profile;
}

void writeProfiles(JsonWriter& json, const std::vector<ThreatProfile>& profiles) {
	json.beginArray();
	for (const ThreatProfile& profile : profiles) {
		json.beginObject();
		json.field("id", profile.id);
		json.field("name", profile.name);
		json.field("severity", severityName(profile.severity));
		json.field("description", profile.description);
		json.key("rules").beginArray();
		for (const ThreatRule& rule : profile.rules) {
			json.beginObject();
			json.field("owner", rule.owner);
			json.stringArray("methods", rule.methods);
			json.endObject();
		}
		json.endArray();
		json.stringArray("strings", profile.strings);
		json.endObject();
	}
	json.endArray();
}

std::string scanArchive(const LoadedArchive& archive, const std::vector<ThreatProfile>& profiles, const RuntimeIndex& runtime) {
	return Scanner(archive, profiles, runtime).run();
}

} // namespace jsc
