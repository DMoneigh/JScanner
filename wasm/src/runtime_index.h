// The Java runtime class index (hierarchy and method names of the JDK classes), mirroring
// com.jscanner.scan.RuntimeIndex. The browser has no jrt:/ file system, so the index is generated at build time
// (tools/JdkIndex.java) and loaded from a gzip file with one line per class:
// name \t module \t access (hex) \t super name \t interfaces (comma separated) \t method names (comma separated)
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace jsc {

struct RuntimeClass {
	std::string name;
	std::string module;
	int access = 0;
	std::optional<std::string> superName;
	std::vector<std::string> interfaces;
	std::vector<std::string> methods; // sorted, without synthetic methods and <clinit>

	bool isPublic() const { return (access & 0x0001) != 0; }
	bool declares(const std::string& method) const;
};

class RuntimeIndex {
public:
	/** Loads the gzip-compressed index. Throws ParseError. */
	void load(const uint8_t* data, size_t size);

	bool ready() const { return ready_; }
	size_t size() const { return classes_.size(); }
	int64_t buildMillis() const { return buildMillis_; }

	/** The class with the name, or with ClassFiles.internalName(name). */
	const RuntimeClass* find(const std::string& name) const;

	/** Ranked search by name, like RuntimeIndex.search. */
	std::vector<const RuntimeClass*> search(const std::string& query, int limit) const;

private:
	struct Entry {
		RuntimeClass runtimeClass;
		std::string lowerName;
		std::string lowerSimple;
	};

	std::vector<Entry> classes_; // sorted by name
	std::unordered_map<std::string, size_t> byName_;
	bool ready_ = false;
	int64_t buildMillis_ = 0;
};

/** The process-wide runtime index. */
RuntimeIndex& runtimeIndex();

} // namespace jsc
