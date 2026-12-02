#include "loader.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstring>
#include <map>
#include <optional>
#include <unordered_map>

#include "classfile.h"
#include "sha256.h"
#include "zip.h"

namespace jsc {

namespace {

constexpr size_t MAX_EXAMPLES = 8;
constexpr size_t MAX_ERRORS = 100;
constexpr const char* NOT_AN_ARCHIVE = "Not a Java class file or archive (expected a .class, .jar, .war, .ear or .zip file)";

bool isOneOf(const std::string& value, std::initializer_list<const char*> options) {
	for (const char* option : options)
		if (value == option) return true;
	return false;
}

bool isArchiveExtension(const std::string& extension) {
	return isOneOf(extension, {".jar", ".war", ".ear", ".zip", ".rar", ".sar", ".har"});
}

bool isNativeExtension(const std::string& extension) {
	return isOneOf(extension, {".dll", ".so", ".dylib", ".jnilib"});
}

bool isExecutableExtension(const std::string& extension) {
	return isOneOf(extension, {".exe", ".scr", ".msi", ".com", ".bat", ".cmd", ".ps1", ".vbs", ".vbe", ".jse", ".wsf", ".hta", ".lnk"});
}

bool isScriptExtension(const std::string& extension) {
	return isOneOf(extension, {".sh", ".command", ".py", ".pl"});
}

bool isAsciiDigit(char c) {
	return c >= '0' && c <= '9';
}

/** The position of the first character that java.util.regex's '.' does not match, or npos. */
size_t firstLineTerminator(std::string_view s) {
	for (size_t i = 0; i < s.size(); i++) {
		auto b = static_cast<uint8_t>(s[i]);
		if (b == '\n' || b == '\r') return i;
		if (b == 0xC2 && i + 1 < s.size() && static_cast<uint8_t>(s[i + 1]) == 0x85) return i;
		if (b == 0xE2 && i + 2 < s.size() && static_cast<uint8_t>(s[i + 1]) == 0x80
				&& (static_cast<uint8_t>(s[i + 2]) == 0xA8 || static_cast<uint8_t>(s[i + 2]) == 0xA9))
			return i;
	}
	return std::string_view::npos;
}

/** name.replaceAll("^.*[\\\\/]", ""). */
std::string stripDirectories(const std::string& name) {
	size_t limit = std::min(firstLineTerminator(name), name.size());
	for (size_t i = limit; i-- > 0;)
		if (name[i] == '/' || name[i] == '\\') return name.substr(i + 1);
	return name;
}

std::string fileName(const std::string& displayName) {
	return isBlank(displayName) ? "upload" : stripDirectories(displayName);
}

std::string archiveType(const std::string& name) {
	std::string lower = javaLower(name);
	for (const char* extension : {".war", ".ear", ".zip"})
		if (endsWith(lower, extension)) return extension + 1;
	return "jar";
}

std::string extensionOf(const std::string& lowerName) {
	size_t slash = lowerName.rfind('/');
	std::string file = slash == std::string::npos ? lowerName : lowerName.substr(slash + 1);
	size_t dot = file.rfind('.');
	return dot == std::string::npos ? "" : file.substr(dot);
}

/** lower.matches(".*\\.so\\.\\d+(\\.\\d+)*$"). */
bool isVersionedSharedObject(const std::string& lower) {
	if (firstLineTerminator(lower) != std::string::npos) return false;
	for (size_t at = lower.find(".so."); at != std::string::npos; at = lower.find(".so.", at + 1)) {
		size_t i = at + 4;
		bool valid = i < lower.size();
		bool digitExpected = true;
		for (; valid && i < lower.size(); i++) {
			char c = lower[i];
			if (isAsciiDigit(c)) {
				digitExpected = false;
			} else if (c == '.' && !digitExpected) {
				digitExpected = true;
			} else {
				valid = false;
			}
		}
		if (valid && !digitExpected) return true;
	}
	return false;
}

/** entryName.matches("^[A-Za-z]:.*"). */
bool hasDriveLetter(const std::string& name) {
	if (name.size() < 2 || name[1] != ':') return false;
	char c = name[0];
	if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false;
	return firstLineTerminator(std::string_view(name).substr(2)) == std::string_view::npos;
}

/** CLASS_PATH_PREFIX.matcher(entryName).replaceFirst(""). */
std::string stripClassPathPrefix(const std::string& name) {
	for (const char* prefix : {"BOOT-INF/classes/", "WEB-INF/classes/"})
		if (startsWith(name, prefix)) return name.substr(std::strlen(prefix));
	constexpr std::string_view versions = "META-INF/versions/";
	if (startsWith(name, versions)) {
		size_t i = versions.size();
		while (i < name.size() && isAsciiDigit(name[i])) i++;
		if (i > versions.size() && i < name.size() && name[i] == '/') return name.substr(i + 1);
	}
	return name;
}

/** toUpperCase(Locale.ROOT) for the signature file check (only characters that can become ASCII matter). */
std::string upperForSignatureCheck(const std::string& name) {
	std::string out;
	out.reserve(name.size());
	for (size_t i = 0; i < name.size();) {
		auto b = static_cast<uint8_t>(name[i]);
		if (b < 0x80) {
			out += static_cast<char>(b >= 'a' && b <= 'z' ? b - 32 : b);
			i++;
			continue;
		}
		uint32_t c = nextCodePoint(name, i);
		if (c == 0x131) out += 'I';
		else if (c == 0x17F) out += 'S';
		else appendUtf8(out, c);
	}
	return out;
}

} // namespace

std::string javaDecodeUtf8(const uint8_t* src, size_t length) {
	std::string out;
	out.reserve(length);
	auto continuation = [](int b) { return (b & 0xC0) == 0x80; };
	size_t sp = 0;
	const uint32_t REPL = 0xFFFD;
	while (sp < length) {
		int b1 = src[sp++];
		if (b1 < 0x80) {
			out += static_cast<char>(b1);
		} else if ((b1 & 0xE0) == 0xC0 && (b1 & 0x1E) != 0) {
			if (sp < length) {
				int b2 = src[sp++];
				if (!continuation(b2)) {
					appendUtf8(out, REPL);
					sp--;
				} else {
					appendUtf8(out, static_cast<uint32_t>((b1 & 0x1F) << 6 | (b2 & 0x3F)));
				}
				continue;
			}
			appendUtf8(out, REPL);
			break;
		} else if ((b1 & 0xF0) == 0xE0) {
			if (sp + 1 < length) {
				int b2 = src[sp++];
				int b3 = src[sp++];
				bool malformed = (b1 == 0xE0 && (b2 & 0xE0) == 0x80) || !continuation(b2) || !continuation(b3);
				if (malformed) {
					appendUtf8(out, REPL);
					sp -= 3;
					int c1 = src[sp];
					int c2 = src[sp + 1];
					sp += ((c1 == 0xE0 && (c2 & 0xE0) == 0x80) || !continuation(c2)) ? 1 : 2;
				} else {
					uint32_t c = static_cast<uint32_t>((b1 & 0x0F) << 12 | (b2 & 0x3F) << 6 | (b3 & 0x3F));
					appendUtf8(out, c >= 0xD800 && c <= 0xDFFF ? REPL : c);
				}
				continue;
			}
			if (sp < length && ((b1 == 0xE0 && (src[sp] & 0xE0) == 0x80) || !continuation(src[sp]))) {
				appendUtf8(out, REPL);
				continue;
			}
			appendUtf8(out, REPL);
			break;
		} else if ((b1 & 0xF8) == 0xF0) {
			if (sp + 2 < length) {
				int b2 = src[sp++];
				int b3 = src[sp++];
				int b4 = src[sp++];
				uint32_t uc = static_cast<uint32_t>((b1 & 0x07) << 18 | (b2 & 0x3F) << 12 | (b3 & 0x3F) << 6 | (b4 & 0x3F));
				if (!continuation(b2) || !continuation(b3) || !continuation(b4) || uc < 0x10000 || uc > 0x10FFFF) {
					appendUtf8(out, REPL);
					sp -= 4;
					int c1 = src[sp];
					int c2 = src[sp + 1];
					size_t skip = 3;
					if (c1 > 0xF4 || (c1 == 0xF0 && (c2 < 0x90 || c2 > 0xBF)) || (c1 == 0xF4 && (c2 & 0xF0) != 0x80) || !continuation(c2))
						skip = 1;
					else if (!continuation(src[sp + 2]))
						skip = 2;
					sp += skip;
				} else {
					appendUtf8(out, uc);
				}
				continue;
			}
			if (b1 > 0xF4
					|| (sp < length
							&& ((b1 == 0xF0 && (src[sp] < 0x90 || src[sp] > 0xBF)) || (b1 == 0xF4 && (src[sp] & 0xF0) != 0x80)
									|| !continuation(src[sp])))) {
				appendUtf8(out, REPL);
				continue;
			}
			sp++;
			appendUtf8(out, REPL);
			if (sp < length && !continuation(src[sp])) continue;
			break;
		} else {
			appendUtf8(out, REPL);
		}
	}
	return out;
}

namespace {

std::string decodeBytes(const std::vector<uint8_t>& bytes) {
	return jsc::javaDecodeUtf8(bytes.data(), bytes.size());
}

/** java.util.jar.Manifest.FastInputStream over an entry stream. */
class FastInput {
public:
	explicit FastInput(EntryInput& in) : in_(in) {}

	int readLine(uint8_t* b, int len) {
		int off = 0;
		int total = 0;
		while (total < len) {
			int avail = count_ - pos_;
			if (avail <= 0) {
				fill();
				avail = count_ - pos_;
				if (avail <= 0) return -1;
			}
			int n = std::min(len - total, avail);
			int tpos = pos_;
			int maxpos = tpos + n;
			uint8_t c = 0;
			while (tpos < maxpos && (c = buf_[tpos++]) != '\n' && c != '\r') {
			}
			if (c == '\r' && tpos < maxpos && buf_[tpos] == '\n') tpos++;
			n = tpos - pos_;
			std::memcpy(b + off, buf_ + pos_, static_cast<size_t>(n));
			off += n;
			total += n;
			pos_ = tpos;
			c = buf_[tpos - 1];
			if (c == '\n') break;
			if (c == '\r') {
				if (count_ == pos_) {
					fill();
					if (pos_ < count_ && buf_[pos_] == '\n') {
						if (total < len) {
							b[off++] = '\n';
							total++;
						} else {
							b[off - 1] = '\n';
						}
						pos_++;
					}
				}
				break;
			}
		}
		return total;
	}

	int peek() {
		if (pos_ == count_) fill();
		if (pos_ == count_) return -1;
		return static_cast<int8_t>(buf_[pos_]);
	}

private:
	void fill() {
		count_ = pos_ = 0;
		int64_t n = in_.read(buf_, sizeof(buf_));
		if (n > 0) count_ = static_cast<int>(n);
	}

	EntryInput& in_;
	uint8_t buf_[8192];
	int count_ = 0;
	int pos_ = 0;
};

using Attributes = std::vector<std::pair<std::string, std::string>>;

std::string linePosition(int lineNumber) {
	return "line " + std::to_string(lineNumber);
}

bool isValidAttributeName(const std::string& name) {
	if (name.empty() || javaLength(name) > 70) return false;
	for (char c : name)
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || isAsciiDigit(c) || c == '_' || c == '-')) return false;
	return true;
}

const std::string* attributeValue(const Attributes& attributes, std::string_view name) {
	for (const auto& [key, value] : attributes)
		if (key.size() == name.size() && equalsIgnoreCase(key, name)) return &value;
	return nullptr;
}

void putAttribute(Attributes& attributes, const std::string& name, std::string value) {
	for (auto& [key, existing] : attributes) {
		if (key.size() == name.size() && equalsIgnoreCase(key, name)) {
			existing = std::move(value);
			return;
		}
	}
	attributes.emplace_back(name, std::move(value));
}

/** java.util.jar.Attributes.read. */
int readAttributes(FastInput& is, uint8_t* lbuf, Attributes& attributes, int lineNumber) {
	std::optional<std::string> name;
	std::vector<uint8_t> fullLine;
	int len;
	while ((len = is.readLine(lbuf, 512)) != -1) {
		uint8_t c = lbuf[--len];
		lineNumber++;
		if (c != '\n' && c != '\r') throw ParseError("line too long (" + linePosition(lineNumber) + ")");
		if (len > 0 && lbuf[len - 1] == '\r') --len;
		if (len == 0) break;
		int i = 0;
		std::string value;
		if (lbuf[0] == ' ') {
			if (!name) throw ParseError("misplaced continuation line (" + linePosition(lineNumber) + ")");
			fullLine.insert(fullLine.end(), lbuf + 1, lbuf + len);
			if (is.peek() == ' ') continue;
			value = decodeBytes(fullLine);
			fullLine.clear();
		} else {
			while (lbuf[i++] != ':') {
				if (i >= len) throw ParseError("invalid header field (" + linePosition(lineNumber) + ")");
			}
			if (lbuf[i++] != ' ') throw ParseError("invalid header field (" + linePosition(lineNumber) + ")");
			name = javaDecodeUtf8(lbuf, static_cast<size_t>(i - 2));
			if (is.peek() == ' ') {
				fullLine.assign(lbuf + i, lbuf + len);
				continue;
			}
			value = javaDecodeUtf8(lbuf + i, static_cast<size_t>(len - i));
		}
		if (!isValidAttributeName(*name))
			throw ParseError("invalid header field name: " + *name + " (" + linePosition(lineNumber) + ")");
		putAttribute(attributes, *name, std::move(value));
	}
	return lineNumber;
}

int lowerAscii(int c) {
	return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

/** java.util.jar.Manifest.read; returns the main attributes. */
Attributes readManifestAttributes(EntryInput& input) {
	FastInput fis(input);
	uint8_t lbuf[512] = {};
	Attributes main;
	int lineNumber = readAttributes(fis, lbuf, main, 0);
	bool named = false;
	bool skipEmptyLines = true;
	std::vector<uint8_t> lastline;
	int len;
	while ((len = fis.readLine(lbuf, 512)) != -1) {
		uint8_t c = lbuf[--len];
		lineNumber++;
		if (c != '\n' && c != '\r') throw ParseError("manifest line too long (" + linePosition(lineNumber) + ")");
		if (len > 0 && lbuf[len - 1] == '\r') --len;
		if (len == 0 && skipEmptyLines) continue;
		skipEmptyLines = false;
		if (!named) {
			bool isName = lowerAscii(lbuf[0]) == 'n' && lowerAscii(lbuf[1]) == 'a' && lowerAscii(lbuf[2]) == 'm'
					&& lowerAscii(lbuf[3]) == 'e' && lbuf[4] == ':' && lbuf[5] == ' ';
			if (!isName) throw ParseError("invalid manifest format (" + linePosition(lineNumber) + ")");
			named = true;
			if (fis.peek() == ' ') {
				lastline.assign(lbuf + 6, lbuf + len);
				continue;
			}
		} else {
			lastline.insert(lastline.end(), lbuf + 1, lbuf + len);
			if (fis.peek() == ' ') continue;
			lastline.clear();
		}
		Attributes section;
		lineNumber = readAttributes(fis, lbuf, section, lineNumber);
		named = false;
		skipEmptyLines = true;
	}
	return main;
}

/** ZipFile.Source.isMetaName + isManifestName on the raw entry name. */
bool isManifestName(const std::string& name) {
	static const char expected[] = "meta-inf/manifest.mf";
	if (name.size() != 20) return false;
	for (size_t i = 0; i < 20; i++) {
		auto b = static_cast<uint8_t>(name[i]);
		char e = expected[i];
		bool letter = e >= 'a' && e <= 'z';
		if (letter ? (b >= 0x80 || (b | 0x20) != static_cast<uint8_t>(e)) : b != static_cast<uint8_t>(e)) return false;
	}
	return true;
}

/** Collects indicators, merging repeated occurrences. */
class Indicators {
public:
	void add(Severity severity, const std::string& title, const std::string& detail, const std::string* example) {
		auto [it, added] = index_.emplace(title, list_.size());
		if (added) list_.push_back(Indicator{severity, title, detail, 0, {}});
		Indicator& indicator = list_[it->second];
		indicator.count++;
		if (example && indicator.examples.size() < MAX_EXAMPLES
				&& std::find(indicator.examples.begin(), indicator.examples.end(), *example) == indicator.examples.end())
			indicator.examples.push_back(*example);
	}

	void add(Severity severity, const std::string& title, const std::string& detail, const std::string& example) {
		add(severity, title, detail, &example);
	}

	std::vector<Indicator> toList() const {
		std::vector<Indicator> indicators = list_;
		std::stable_sort(indicators.begin(), indicators.end(),
				[](const Indicator& a, const Indicator& b) { return static_cast<int>(a.severity) > static_cast<int>(b.severity); });
		return indicators;
	}

private:
	std::vector<Indicator> list_;
	std::unordered_map<std::string, size_t> index_;
};

class Session {
public:
	Session(std::string name, const LoadLimits& limits) : name_(std::move(name)), limits_(limits) {}

	std::string type;
	uint64_t size = 0;
	std::string sha256;

	void readZip(const uint8_t* data, size_t length, const std::string& prefix, int depth) {
		std::vector<ZipEntry> entries;
		try {
			entries = readCentralDirectory(data, length);
		} catch (const ParseError&) {
			indicators_.add(Severity::Medium, "Corrupt ZIP structure",
					"The central directory could not be read, so entries were recovered by streaming the local headers. "
					"Malformed archives are sometimes used to evade scanners.",
					prefix.empty() ? name_ : prefix);
			readZipStream(data, length, prefix, depth);
			return;
		}
		if (depth == 0) readManifest(data, length, entries);
		for (const ZipEntry& entry : entries) {
			if (limitHit_) break;
			if (entry.isDirectory()) continue;
			if (!countEntry()) return;
			std::string fullPath = prefix + entry.name;
			checkEntryName(entry.name, fullPath, depth);
			try {
				ZipFileInput in(data, length, entry);
				readEntry(in, entry.name, fullPath, depth);
			} catch (const ParseError& e) {
				error(fullPath, e.what());
			}
		}
	}

	void prependedData(const std::string& path, int64_t length, const uint8_t* head, size_t headSize) {
		bool executable = headSize >= 2 && head[0] == 'M' && head[1] == 'Z';
		bool installer = headSize >= 4 && head[0] == 0xD0 && head[1] == 0xCF && head[2] == 0x11 && head[3] == 0xE0;
		if (executable || installer) {
			indicators_.add(Severity::High, "Archive disguised as a Windows program",
					std::string("The file is both a Windows ") + (executable ? "executable" : "installer/Office document")
							+ " and a runnable Java archive (a polyglot). Malware uses this to slip jars past filters.",
					path + " (" + std::to_string(length) + " bytes before the ZIP data)");
		} else {
			bool script = headSize >= 2 && head[0] == '#' && head[1] == '!';
			indicators_.add(Severity::Medium, "Data prepended to archive",
					"Bytes precede the ZIP data, yet the JVM still runs the jar. Spring Boot \"fully executable\" jars do this "
					"with a shell launch script; polyglot malware (e.g. HTA + JAR) does it to disguise the jar.",
					path + " (" + std::to_string(length) + " bytes" + (script ? ", starts with a shell script" : "") + ")");
		}
	}

	void addClass(Bytes bytes, const std::string* entryName, const std::string* fullPath, bool classExtension) {
		const std::string& location = fullPath ? *fullPath : name_;
		try {
			ParseOptions options;
			options.code = false;
			ClassModel model = parseClass(bytes.data(), bytes.size(), options);
			int major = classMajor(bytes.data());
			std::string path = fullPath ? *fullPath : model.name + ".class";
			ClassEntry entry;
			entry.path = path;
			entry.name = model.name;
			entry.major = major;
			entry.access = model.rawAccess;
			entry.superName = model.superName;
			entry.interfaces = model.interfaces;
			for (const Method& method : model.methods)
				entry.methods.insert(method.name + method.desc);
			entry.bytes = std::move(bytes);
			classes_.push_back(std::move(entry));
			versions_[major]++;
			if (major > MAX_SUPPORTED_MAJOR)
				indicators_.add(Severity::Info, "Class files newer than ASM supports",
						"These classes target a Java release newer than the bundled ASM; they were parsed in compatibility mode.",
						path + " (" + javaVersion(major) + ")");
			if (!entryName) return;
			if (!classExtension)
				indicators_.add(Severity::High, "Class file hidden under a non-.class name",
						"Compiled Java classes disguised as resources are a common way to smuggle payloads past scanners.", path);
			else if (stripClassPathPrefix(*entryName) != model.name + ".class")
				indicators_.add(Severity::Low, "Class stored under an unexpected path",
						"The entry path does not match the class name inside it, which usually means custom class loading or obfuscation.",
						path + " -> " + model.name);
		} catch (const ParseError& e) {
			errorCount_++;
			addError(location + ": malformed class file (" + e.what() + ")");
			indicators_.add(Severity::Medium, "Malformed class files",
					"Class files that cannot be parsed. They may target an unsupported Java version or be crafted to crash analysis tools.",
					location);
		}
	}

	LoadedArchive finish() {
		if (signed_)
			indicators_.add(Severity::Info, "Signed archive",
					"The jar contains signature files. Signatures were not verified; malware can be signed too.", nullptr);
		LoadedArchive archive;
		archive.name = name_;
		archive.type = type;
		archive.size = size;
		archive.sha256 = sha256;
		archive.classes = std::move(classes_);
		archive.resourceCount = resources_;
		archive.entryCount = entries_;
		archive.nestedArchives = std::move(nested_);
		for (const auto& [major, count] : versions_) {
			std::string version = javaVersion(major);
			auto it = std::find_if(archive.javaVersions.begin(), archive.javaVersions.end(),
					[&](const auto& item) { return item.first == version; });
			if (it == archive.javaVersions.end()) archive.javaVersions.emplace_back(version, count);
			else it->second += count;
		}
		if (manifestAttributes_) {
			ManifestInfo manifest;
			manifest.mainClass = mainClass_;
			manifest.attributes = std::move(*manifestAttributes_);
			manifest.isSigned = signed_;
			archive.manifest = std::move(manifest);
		}
		archive.indicators = indicators_.toList();
		archive.errors = std::move(errors_);
		archive.errorCount = errorCount_;
		archive.loadMillis = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_).count();
		archive.index();
		return archive;
	}

private:
	void readZipStream(const uint8_t* data, size_t length, const std::string& prefix, int depth) {
		ZipStream zip(data, length);
		ZipEntry entry;
		while (!limitHit_ && zip.next(entry)) {
			if (entry.isDirectory()) continue;
			if (!countEntry()) return;
			std::string fullPath = prefix + entry.name;
			checkEntryName(entry.name, fullPath, depth);
			try {
				readEntry(zip, entry.name, fullPath, depth);
			} catch (const ParseError& e) {
				error(fullPath, e.what());
				return;
			}
		}
	}

	bool countEntry() {
		if (++entries_ > limits_.maxEntries) {
			limit("The archive has more than " + std::to_string(limits_.maxEntries) + " entries.");
			return false;
		}
		return true;
	}

	void checkEntryName(const std::string& entryName, const std::string& fullPath, int depth) {
		if (startsWith(entryName, "/") || startsWith(entryName, "../") || entryName.find("/../") != std::string::npos
				|| hasDriveLetter(entryName))
			indicators_.add(Severity::Medium, "Suspicious entry paths",
					"Entry names containing absolute paths, '..' segments or drive letters can overwrite files when extracted (zip slip).",
					fullPath);
		if (depth != 0) return;
		std::string upper = upperForSignatureCheck(entryName);
		if (startsWith(upper, "META-INF/") && upper.find('/', 9) == std::string::npos
				&& (endsWith(upper, ".SF") || endsWith(upper, ".RSA") || endsWith(upper, ".DSA") || endsWith(upper, ".EC")))
			signed_ = true;
	}

	void readEntry(EntryInput& in, const std::string& entryName, const std::string& fullPath, int depth) {
		Bytes head = in.readNBytes(8);
		std::string lower = javaLower(entryName);
		std::string extension = extensionOf(lower);
		bool classExtension = extension == ".class";
		if (isClassFile(head.data(), head.size())) {
			std::optional<Bytes> bytes = readRest(head, in, fullPath);
			if (bytes) addClass(std::move(*bytes), &entryName, &fullPath, classExtension);
		} else if (isZip(head.data(), head.size()) || isArchiveExtension(extension)) {
			readNested(head, in, extension, fullPath, depth);
		} else if (classExtension) {
			errorCount_++;
			addError(fullPath + ": not a valid class file (missing 0xCAFEBABE header)");
			indicators_.add(Severity::Medium, "Encrypted or invalid .class entries",
					"Entries named .class that are not class files. Malware loaders often store encrypted classes and decrypt them at runtime.",
					fullPath);
		} else {
			resources_++;
			if (isNativeExtension(extension) || isVersionedSharedObject(lower))
				indicators_.add(Severity::Low, "Bundled native libraries",
						"Native libraries run outside the JVM sandbox. Common in legitimate libraries, but review unexpected ones.", fullPath);
			else if (isExecutableExtension(extension))
				indicators_.add(Severity::High, "Bundled Windows executables or scripts",
						"Executables and scripts packaged inside a Java archive are frequently dropped to disk and launched.", fullPath);
			else if (isScriptExtension(extension))
				indicators_.add(Severity::Low, "Bundled shell scripts", "Scripts packaged inside the archive.", fullPath);
		}
	}

	void readNested(const Bytes& head, EntryInput& in, const std::string& extension, const std::string& fullPath, int depth) {
		bool zipHeader = isZip(head.data(), head.size());
		if (zipHeader && depth + 1 > limits_.maxDepth) {
			skipDeepArchive(fullPath);
			return;
		}
		std::optional<Bytes> bytes = readRest(head, in, fullPath);
		if (!bytes) return;
		if (!zipHeader) {
			int64_t prepended = zipPrefixLength(bytes->data(), bytes->size(), bytes->size());
			if (prepended <= 0) {
				resources_++;
				return;
			}
			if (depth + 1 > limits_.maxDepth) {
				skipDeepArchive(fullPath);
				return;
			}
			prependedData(fullPath, prepended, bytes->data(), bytes->size());
		}
		nested_.push_back(fullPath);
		if (!isArchiveExtension(extension))
			indicators_.add(Severity::Medium, "Archive hidden under a non-archive name",
					"A ZIP/JAR archive is stored with a misleading file extension. Droppers hide second-stage payloads this way.", fullPath);
		readZip(bytes->data(), bytes->size(), fullPath + "!/", depth + 1);
	}

	void skipDeepArchive(const std::string& fullPath) {
		resources_++;
		indicators_.add(Severity::Low, "Deeply nested archives skipped",
				"Archives nested more than " + std::to_string(limits_.maxDepth) + " levels deep were not scanned.", fullPath);
	}

	std::optional<Bytes> readRest(const Bytes& head, EntryInput& in, const std::string& fullPath) {
		uint64_t budget = limits_.maxBytes - bytesRead_;
		std::string message = "More than " + std::to_string(limits_.maxBytes >> 20) + " MB would have to be decompressed (stopped at "
				+ fullPath + ").";
		if (budget <= head.size()) {
			limit(message);
			return std::nullopt;
		}
		uint64_t max = std::min<uint64_t>(INT_MAX - 64ll, budget - head.size() + 1);
		Bytes rest = in.readNBytes(static_cast<size_t>(max));
		if (head.size() + rest.size() > budget) {
			limit(message);
			return std::nullopt;
		}
		bytesRead_ += head.size() + rest.size();
		Bytes bytes;
		bytes.reserve(head.size() + rest.size());
		bytes.insert(bytes.end(), head.begin(), head.end());
		bytes.insert(bytes.end(), rest.begin(), rest.end());
		return bytes;
	}

	void readManifest(const uint8_t* data, size_t length, const std::vector<ZipEntry>& entries) {
		const ZipEntry* manifestEntry = nullptr;
		for (const ZipEntry& entry : entries)
			if (isManifestName(entry.name)) manifestEntry = &entry;
		if (!manifestEntry) return;
		try {
			ZipFileInput in(data, length, *manifestEntry);
			Attributes main = readManifestAttributes(in);
			Attributes attributes;
			for (const auto& [key, value] : main) {
				if (attributes.size() >= 40) break;
				attributes.emplace_back(key, javaLength(value) > 300 ? javaPrefix(value, 300) + "..." : value);
			}
			manifestAttributes_ = std::move(attributes);
			if (const std::string* value = attributeValue(main, "Main-Class")) mainClass_ = *value;
			for (const char* agent : {"Premain-Class", "Agent-Class", "Launcher-Agent-Class"})
				if (const std::string* value = attributeValue(main, agent))
					indicators_.add(Severity::High, "Java agent entry point",
							"The manifest declares a Java agent, which can intercept and rewrite every class the JVM loads.",
							std::string(agent) + ": " + *value);
			for (const char* redefine : {"Can-Redefine-Classes", "Can-Retransform-Classes"}) {
				const std::string* value = attributeValue(main, redefine);
				if (value && equalsIgnoreCase(*value, "true"))
					indicators_.add(Severity::Medium, "Agent may redefine loaded classes",
							"The agent requests permission to modify classes that are already loaded.", std::string(redefine) + ": true");
			}
			for (const char* open : {"Add-Opens", "Add-Exports"})
				if (const std::string* value = attributeValue(main, open))
					indicators_.add(Severity::Medium, "Opens JDK internals", "The manifest breaks module encapsulation to reach JDK internals.",
							std::string(open) + ": " + *value);
			if (const std::string* value = attributeValue(main, "Boot-Class-Path"))
				indicators_.add(Severity::Medium, "Extends the boot class path",
						"Classes on the boot class path are loaded with full platform trust.", "Boot-Class-Path: " + *value);
			if (const std::string* value = attributeValue(main, "Enable-Native-Access"))
				indicators_.add(Severity::Low, "Requests native access", "The manifest enables restricted native (FFM/JNI) operations.",
						"Enable-Native-Access: " + *value);
		} catch (const ParseError& e) {
			error("META-INF/MANIFEST.MF", e.what());
			indicators_.add(Severity::Low, "Unreadable manifest", "The jar manifest could not be parsed.", std::string("META-INF/MANIFEST.MF"));
		}
	}

	void limit(const std::string& message) {
		if (limitHit_) return;
		limitHit_ = true;
		indicators_.add(Severity::High, "Archive exceeds safety limits",
				"Loading stopped early, so the scan is incomplete. Extremely large or deeply nested archives can be decompression bombs.",
				message);
	}

	void error(const std::string& path, const std::string& message) {
		errorCount_++;
		addError(path + ": " + message);
	}

	void addError(const std::string& message) {
		if (errors_.size() < MAX_ERRORS) errors_.push_back(message);
	}

	std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
	std::string name_;
	LoadLimits limits_;
	std::vector<ClassEntry> classes_;
	std::vector<std::string> nested_;
	std::map<int, int> versions_;
	Indicators indicators_;
	std::vector<std::string> errors_;
	uint64_t bytesRead_ = 0;
	int entries_ = 0;
	int resources_ = 0;
	int errorCount_ = 0;
	bool limitHit_ = false;
	std::optional<Attributes> manifestAttributes_;
	std::optional<std::string> mainClass_;
	bool signed_ = false;
};

} // namespace

LoadedArchive loadArchive(const uint8_t* data, size_t size, const std::string& displayName, const LoadLimits& limits) {
	size_t headSize = std::min<size_t>(size, 8);
	std::string name = fileName(displayName);
	int64_t prepended = 0;
	bool zip = isZip(data, headSize);
	if (!zip && !isClassFile(data, headSize)) {
		size_t tail = std::min(size, ZIP_TAIL_BYTES);
		prepended = zipPrefixLength(data + size - tail, tail, size);
		if (prepended <= 0) throw ParseError(NOT_AN_ARCHIVE);
	}
	if (prepended > 0 || zip) {
		Session session(name, limits);
		session.size = size;
		session.sha256 = sha256Hex(data, size);
		session.type = archiveType(name);
		if (prepended > 0) session.prependedData(name, prepended, data, headSize);
		session.readZip(data, size, "", 0);
		return session.finish();
	}
	// ArchiveLoader.load(byte[], name, limits) for a class file.
	Session session(fileName(name), limits);
	session.size = size;
	session.sha256 = sha256Hex(data, size);
	session.type = "class";
	session.addClass(Bytes(data, data + size), nullptr, nullptr, true);
	return session.finish();
}

} // namespace jsc
