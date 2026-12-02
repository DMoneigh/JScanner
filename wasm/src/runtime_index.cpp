#include "runtime_index.h"

#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <string_view>

#include "util.h"

namespace jsc {

namespace {

std::string inflateGzip(const uint8_t* data, size_t size) {
	z_stream zs{};
	if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) throw ParseError("Unable to initialize zlib");
	std::string out;
	out.reserve(size * 4);
	zs.next_in = const_cast<Bytef*>(data);
	zs.avail_in = static_cast<uInt>(size);
	char buffer[65536];
	int status;
	do {
		zs.next_out = reinterpret_cast<Bytef*>(buffer);
		zs.avail_out = sizeof(buffer);
		status = inflate(&zs, Z_NO_FLUSH);
		if (status != Z_OK && status != Z_STREAM_END) {
			inflateEnd(&zs);
			throw ParseError("The runtime index is corrupt");
		}
		out.append(buffer, sizeof(buffer) - zs.avail_out);
		if (status == Z_OK && zs.avail_in == 0 && zs.avail_out != 0) {
			inflateEnd(&zs);
			throw ParseError("The runtime index is truncated");
		}
	} while (status != Z_STREAM_END);
	inflateEnd(&zs);
	return out;
}

std::vector<std::string> splitList(std::string_view text) {
	std::vector<std::string> items;
	if (text.empty()) return items;
	size_t start = 0;
	while (true) {
		size_t comma = text.find(',', start);
		items.emplace_back(text.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start));
		if (comma == std::string_view::npos) break;
		start = comma + 1;
	}
	return items;
}

} // namespace

bool RuntimeClass::declares(const std::string& method) const {
	return std::find(methods.begin(), methods.end(), method) != methods.end();
}

void RuntimeIndex::load(const uint8_t* data, size_t size) {
	auto start = std::chrono::steady_clock::now();
	std::string text = inflateGzip(data, size);
	std::vector<Entry> classes;
	size_t position = 0;
	while (position < text.size()) {
		size_t end = text.find('\n', position);
		if (end == std::string::npos) end = text.size();
		std::string_view line(text.data() + position, end - position);
		position = end + 1;
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		if (line.empty()) continue;
		std::string_view fields[6];
		size_t field = 0;
		size_t from = 0;
		while (field < 5) {
			size_t tab = line.find('\t', from);
			if (tab == std::string_view::npos) break;
			fields[field++] = line.substr(from, tab - from);
			from = tab + 1;
		}
		if (field != 5) throw ParseError("Malformed runtime index line: " + std::string(line));
		fields[5] = line.substr(from);
		Entry entry;
		RuntimeClass& runtimeClass = entry.runtimeClass;
		runtimeClass.name = std::string(fields[0]);
		runtimeClass.module = std::string(fields[1]);
		runtimeClass.access = static_cast<int>(std::stoul(std::string(fields[2]), nullptr, 16));
		if (!fields[3].empty()) runtimeClass.superName = std::string(fields[3]);
		runtimeClass.interfaces = splitList(fields[4]);
		runtimeClass.methods = splitList(fields[5]);
		entry.lowerName = javaLower(runtimeClass.name);
		size_t slash = runtimeClass.name.rfind('/');
		entry.lowerSimple = javaLower(slash == std::string::npos ? runtimeClass.name : runtimeClass.name.substr(slash + 1));
		classes.push_back(std::move(entry));
	}
	std::sort(classes.begin(), classes.end(), [](const Entry& a, const Entry& b) { return a.runtimeClass.name < b.runtimeClass.name; });
	classes_ = std::move(classes);
	byName_.clear();
	for (size_t i = 0; i < classes_.size(); i++)
		byName_.emplace(classes_[i].runtimeClass.name, i);
	buildMillis_ = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
	ready_ = true;
}

const RuntimeClass* RuntimeIndex::find(const std::string& name) const {
	auto it = byName_.find(name);
	if (it == byName_.end()) it = byName_.find(internalName(name));
	return it == byName_.end() ? nullptr : &classes_[it->second].runtimeClass;
}

std::vector<const RuntimeClass*> RuntimeIndex::search(const std::string& query, int limit) const {
	std::string q = javaLower(internalName(query));
	std::vector<const RuntimeClass*> result;
	if (q.empty()) return result;
	struct Ranked {
		const RuntimeClass* runtimeClass;
		int rank;
		bool nested;
		size_t length;
	};
	std::vector<Ranked> ranked;
	for (const Entry& entry : classes_) {
		const std::string& name = entry.lowerName;
		const std::string& simple = entry.lowerSimple;
		int rank;
		if (name == q) rank = 0;
		else if (simple == q) rank = 1;
		else if (startsWith(simple, q)) rank = 2;
		else if (startsWith(name, q)) rank = 3;
		else if (simple.find(q) != std::string::npos) rank = 4;
		else if (name.find(q) != std::string::npos) rank = 5;
		else continue;
		const RuntimeClass& runtimeClass = entry.runtimeClass;
		ranked.push_back({&runtimeClass, rank, runtimeClass.name.find('$') != std::string::npos, javaLength(runtimeClass.name)});
	}
	std::stable_sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
		if (a.rank != b.rank) return a.rank < b.rank;
		bool aHidden = !a.runtimeClass->isPublic();
		bool bHidden = !b.runtimeClass->isPublic();
		if (aHidden != bHidden) return !aHidden;
		if (a.nested != b.nested) return !a.nested;
		if (a.length != b.length) return a.length < b.length;
		return a.runtimeClass->name < b.runtimeClass->name;
	});
	size_t count = std::min(ranked.size(), static_cast<size_t>(std::max(1, limit)));
	for (size_t i = 0; i < count; i++)
		result.push_back(ranked[i].runtimeClass);
	return result;
}

RuntimeIndex& runtimeIndex() {
	static RuntimeIndex index;
	return index;
}

} // namespace jsc
