#include "archive.h"

#include "json.h"

namespace jsc {

void writeIndicator(JsonWriter& json, const Indicator& indicator) {
	json.beginObject();
	json.field("severity", severityName(indicator.severity));
	json.field("title", indicator.title);
	json.field("detail", indicator.detail);
	json.field("count", indicator.count);
	json.stringArray("examples", indicator.examples);
	json.endObject();
}

void writeSummary(JsonWriter& json, const LoadedArchive& archive) {
	json.beginObject();
	json.field("id", archive.id);
	json.field("name", archive.name);
	json.field("type", archive.type);
	json.key("size").integer(static_cast<int64_t>(archive.size));
	json.field("sha256", archive.sha256);
	json.field("classCount", static_cast<int64_t>(archive.classes.size()));
	json.field("resourceCount", archive.resourceCount);
	json.field("entryCount", archive.entryCount);
	json.key("classBytes").integer(static_cast<int64_t>(archive.classBytes));
	json.stringArray("nestedArchives", archive.nestedArchives);
	json.key("javaVersions").beginObject();
	for (const auto& [version, count] : archive.javaVersions)
		json.field(version, count);
	json.endObject();
	if (archive.manifest) {
		json.key("manifest").beginObject();
		if (archive.manifest->mainClass) json.field("mainClass", *archive.manifest->mainClass);
		json.key("attributes").beginObject();
		for (const auto& [name, value] : archive.manifest->attributes)
			json.field(name, value);
		json.endObject();
		json.field("signed", archive.manifest->isSigned);
		json.endObject();
	}
	json.key("indicators").beginArray();
	for (const Indicator& indicator : archive.indicators)
		writeIndicator(json, indicator);
	json.endArray();
	json.stringArray("errors", archive.errors);
	json.field("errorCount", archive.errorCount);
	json.key("loadMillis").integer(archive.loadMillis);
	json.field("loadedAt", archive.loadedAt);
	json.endObject();
}

} // namespace jsc
