#include "classfile.h"

#include <cstring>
#include <unordered_map>

#include "textify.h"

namespace jsc {

namespace {

constexpr int ACC_INTERFACE = 0x0200;
constexpr int ACC_ABSTRACT = 0x0400;
constexpr int ACC_SYNTHETIC = 0x1000;
constexpr int ACC_ANNOTATION = 0x2000;
constexpr int ACC_ENUM = 0x4000;
constexpr int ACC_MODULE = 0x8000;
constexpr int ACC_RECORD = 0x10000;
constexpr int ACC_DEPRECATED = 0x20000;
constexpr int ACC_STATIC = 0x0008;
constexpr int ACC_NATIVE = 0x0100;
constexpr int ACC_VARARGS = 0x0080;
constexpr int ACC_BRIDGE = 0x0040;

const char* const TAB = "  ";
const char* const TAB2 = "    ";
const char* const INVISIBLE = " // invisible\n";

[[noreturn]] void illegalArgument() {
	throw ParseError("java.lang.IllegalArgumentException");
}

std::string str(const std::optional<std::string>& value) {
	return value ? *value : "null";
}

std::string hexUpper(int value) {
	return toHex(static_cast<uint32_t>(value), true);
}

/** Textifier.appendAccess. */
std::string accessText(int access) {
	std::string out;
	if (access & 0x0001) out += "public ";
	if (access & 0x0002) out += "private ";
	if (access & 0x0004) out += "protected ";
	if (access & 0x0010) out += "final ";
	if (access & 0x0008) out += "static ";
	if (access & 0x0020) out += "synchronized ";
	if (access & 0x0040) out += "volatile ";
	if (access & 0x0080) out += "transient ";
	if (access & 0x0400) out += "abstract ";
	if (access & 0x0800) out += "strictfp ";
	if (access & 0x1000) out += "synthetic ";
	if (access & 0x8000) out += "mandated ";
	if (access & 0x4000) out += "enum ";
	return out;
}

std::string rawAccess(int access) {
	return "// access flags 0x" + hexUpper(access) + "\n";
}

std::string signatureLines(const char* tab, const std::string& name, const std::string& signature, int classAccess) {
	std::string out;
	out += tab;
	out += "// signature " + signature + "\n";
	out += tab;
	out += "// declaration: " + javaDeclaration(name, signature, classAccess) + "\n";
	return out;
}

struct Context {
	std::vector<char>* labels = nullptr; // labels[offset] != 0 when a label exists
	int codeLength = 0;
	int typeRef = 0;
	std::string typePath;
	std::vector<int> rangeStarts;
	std::vector<int> rangeEnds;
	std::vector<int> rangeIndices;
};

class Reader {
public:
	Reader(const uint8_t* data, size_t size, const ParseOptions& options) : options_(options) {
		b_ = data;
		n_ = static_cast<int64_t>(size);
		if (size >= 8) {
			int major = data[6] << 8 | data[7];
			if (major > MAX_SUPPORTED_MAJOR && major < 0x100) {
				patched_.assign(data, data + size);
				patched_[6] = 0;
				patched_[7] = static_cast<uint8_t>(MAX_SUPPORTED_MAJOR);
				b_ = patched_.data();
			}
		}
		int majorField = s2(6);
		if (majorField > MAX_SUPPORTED_MAJOR)
			throw ParseError("java.lang.IllegalArgumentException: Unsupported class file major version " + std::to_string(majorField));
		int count = u2(8);
		cp_.assign(count, 0);
		utf_.resize(count);
		int index = 1;
		int64_t offset = 10;
		bool hasBootstrapMethods = false;
		while (index < count) {
			cp_[index++] = offset + 1;
			int size;
			switch (u1(offset)) {
				case 9: case 10: case 11: case 3: case 4: case 12: size = 5; break;
				case 17: size = 5; hasBootstrapMethods = true; break;
				case 18: size = 5; hasBootstrapMethods = true; break;
				case 5: case 6: size = 9; index++; break;
				case 1: size = 3 + u2(offset + 1); break;
				case 15: size = 4; break;
				case 7: case 8: case 16: case 19: case 20: size = 3; break;
				default: illegalArgument();
			}
			offset += size;
		}
		header_ = offset;
		if (hasBootstrapMethods) readBootstrapMethods();
	}

	ClassModel accept();

private:
	// ----- primitive reads (Java array semantics) -----

	int u1(int64_t o) const {
		if (o < 0 || o >= n_) outOfBounds(o, static_cast<size_t>(n_));
		return b_[o];
	}

	int u2(int64_t o) const {
		if (o < 0 || o + 2 > n_) outOfBounds(o < 0 || o >= n_ ? o : n_, static_cast<size_t>(n_));
		return b_[o] << 8 | b_[o + 1];
	}

	int s2(int64_t o) const { return static_cast<int16_t>(u2(o)); }

	int s4(int64_t o) const {
		if (o < 0 || o + 4 > n_) outOfBounds(o < 0 || o >= n_ ? o : n_, static_cast<size_t>(n_));
		return static_cast<int32_t>(static_cast<uint32_t>(b_[o]) << 24 | static_cast<uint32_t>(b_[o + 1]) << 16
				| static_cast<uint32_t>(b_[o + 2]) << 8 | b_[o + 3]);
	}

	int64_t s8(int64_t o) const {
		return static_cast<int64_t>(static_cast<uint64_t>(static_cast<uint32_t>(s4(o))) << 32 | static_cast<uint32_t>(s4(o + 4)));
	}

	int64_t cpOffset(int64_t index) const {
		if (index < 0 || index >= static_cast<int64_t>(cp_.size())) outOfBounds(index, cp_.size());
		return cp_[index];
	}

	std::string utfAt(int index) {
		if (index < 0 || index >= static_cast<int>(utf_.size())) outOfBounds(index, utf_.size());
		if (utf_[index]) return *utf_[index];
		int64_t offset = cp_[index];
		int length = u2(offset);
		if (offset + 2 + length > n_) outOfBounds(n_, static_cast<size_t>(n_));
		utf_[index] = modifiedUtf8(offset + 2, length);
		return *utf_[index];
	}

	/** ClassReader.readUtf(int, int, char[]): reads past the end of the string for a truncated multi-byte sequence. */
	std::string modifiedUtf8(int64_t offset, int64_t length) {
		auto text = decodeModifiedUtf8(b_ + offset, static_cast<size_t>(length), static_cast<size_t>(n_ - offset));
		if (!text) outOfBounds(n_, static_cast<size_t>(n_));
		return std::move(*text);
	}

	/** ClassReader.readUTF8. */
	std::optional<std::string> utf8(int64_t offset) {
		int index = u2(offset);
		if (offset == 0 || index == 0) return std::nullopt;
		return utfAt(index);
	}

	/** ClassReader.readClass/readModule/readPackage (readStringish). */
	std::optional<std::string> stringish(int64_t offset) { return utf8(cpOffset(u2(offset))); }

	int tagAt(int64_t cpInfoOffset) const { return u1(cpInfoOffset - 1); }

	Handle readHandle(int64_t cpInfoOffset) {
		Handle handle;
		handle.tag = u1(cpInfoOffset);
		int64_t reference = cpOffset(u2(cpInfoOffset + 1));
		int64_t nameAndType = cpOffset(u2(reference + 2));
		handle.owner = str(stringish(reference));
		handle.name = str(utf8(nameAndType));
		handle.desc = str(utf8(nameAndType + 2));
		handle.itf = tagAt(reference) == 11;
		return handle;
	}

	/** ClassReader.readConst. */
	Constant constant(int index, int depth = 0) {
		int64_t offset = cpOffset(index);
		Constant c;
		switch (tagAt(offset)) {
			case 3:
				c.kind = Constant::Int;
				c.i = s4(offset);
				break;
			case 4: {
				c.kind = Constant::Float;
				int32_t bits = s4(offset);
				float f;
				std::memcpy(&f, &bits, 4);
				c.d = f;
				break;
			}
			case 5:
				c.kind = Constant::Long;
				c.i = s8(offset);
				break;
			case 6: {
				c.kind = Constant::Double;
				int64_t bits = s8(offset);
				std::memcpy(&c.d, &bits, 8);
				break;
			}
			case 7: {
				c.kind = Constant::Type;
				auto name = utf8(offset);
				if (!name) throw ParseError("java.lang.NullPointerException");
				if (name->empty()) throw ParseError("java.lang.StringIndexOutOfBoundsException: Index 0 out of bounds for length 0");
				c.s = *name;
				break;
			}
			case 8: {
				c.kind = Constant::String;
				auto value = utf8(offset);
				if (!value) throw ParseError("java.lang.NullPointerException");
				c.s = *value;
				break;
			}
			case 16:
				c.kind = Constant::MethodType;
				c.s = str(utf8(offset));
				break;
			case 15:
				c.kind = Constant::MethodHandle;
				c.handle = std::make_shared<Handle>(readHandle(offset));
				break;
			case 17: {
				if (depth > 64) throw ParseError("java.lang.StackOverflowError");
				c.kind = Constant::Dynamic;
				auto condy = std::make_shared<ConstantDynamic>();
				int64_t nameAndType = cpOffset(u2(offset + 2));
				condy->name = str(utf8(nameAndType));
				condy->desc = str(utf8(nameAndType + 2));
				int64_t bsmOffset = bootstrapMethod(u2(offset));
				condy->bsm = bootstrapHandle(u2(bsmOffset), depth);
				int argumentCount = u2(bsmOffset + 2);
				bsmOffset += 4;
				for (int i = 0; i < argumentCount; i++) {
					condy->args.push_back(constant(u2(bsmOffset), depth + 1));
					bsmOffset += 2;
				}
				c.condy = condy;
				break;
			}
			default:
				illegalArgument();
		}
		return c;
	}

	Handle bootstrapHandle(int index, int depth) {
		Constant c = constant(index, depth + 1);
		if (c.kind != Constant::MethodHandle) throw ParseError("java.lang.ClassCastException");
		return *c.handle;
	}

	int64_t bootstrapMethod(int index) const {
		if (!hasBsm_) throw ParseError("java.lang.NullPointerException");
		if (index < 0 || index >= static_cast<int>(bsm_.size())) outOfBounds(index, bsm_.size());
		return bsm_[index];
	}

	int64_t firstAttributeOffset() {
		int64_t offset = header_ + 8 + u2(header_ + 6) * 2;
		int fieldsCount = u2(offset);
		offset += 2;
		while (fieldsCount-- > 0) {
			int attributesCount = u2(offset + 6);
			offset += 8;
			while (attributesCount-- > 0) offset += 6 + static_cast<int64_t>(s4(offset + 2));
		}
		int methodsCount = u2(offset);
		offset += 2;
		while (methodsCount-- > 0) {
			int attributesCount = u2(offset + 6);
			offset += 8;
			while (attributesCount-- > 0) offset += 6 + static_cast<int64_t>(s4(offset + 2));
		}
		return offset + 2;
	}

	void readBootstrapMethods() {
		int64_t offset = firstAttributeOffset();
		for (int i = u2(offset - 2); i > 0; --i) {
			auto name = utf8(offset);
			int length = s4(offset + 2);
			offset += 6;
			if (name && *name == "BootstrapMethods") {
				int count = u2(offset);
				int64_t current = offset + 2;
				for (int j = 0; j < count; ++j) {
					bsm_.push_back(current);
					current += 4 + static_cast<int64_t>(u2(current + 2)) * 2;
				}
				hasBsm_ = true;
				return;
			}
			offset += length;
		}
		illegalArgument();
	}

	/** Attribute.read copies the content of non-standard attributes (ClassReader.readBytes). */
	void checkAttribute(int64_t offset, int length) const {
		if (length < 0) throw ParseError("java.lang.NegativeArraySizeException: " + std::to_string(length));
		if (offset + length > n_) {
			uint32_t last = static_cast<uint32_t>(offset) + static_cast<uint32_t>(length);
			throw ParseError("java.lang.ArrayIndexOutOfBoundsException: arraycopy: last source index " + std::to_string(last)
					+ " out of bounds for byte[" + std::to_string(n_) + "]");
		}
	}

	static int64_t add32(int64_t a, int64_t b) {
		return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b));
	}

	// ----- annotations -----

	void appendValue(std::string* out, int& count, const std::optional<std::string>& name) {
		if (!out) return;
		if (count++ > 0) *out += ", ";
		if (name) *out += *name + "=";
	}

	void appendConstantValue(std::string* out, const Constant& c) {
		if (!out) return;
		switch (c.kind) {
			case Constant::String: appendQuoted(*out, c.s); break;
			case Constant::Type: *out += descriptorClassName(c.s[0] == '[' ? c.s : "L" + c.s + ";") + ".class"; break;
			case Constant::Int: *out += std::to_string(c.i); break;
			case Constant::Float: *out += javaFloat(static_cast<float>(c.d)) + "F"; break;
			case Constant::Long: *out += std::to_string(c.i) + "L"; break;
			case Constant::Double: *out += javaDouble(c.d) + "D"; break;
			default: break;
		}
	}

	/** ClassReader.readElementValues. visit = false behaves like a null AnnotationVisitor. */
	int64_t elementValues(bool visit, std::string* out, int64_t offset, bool named, int depth = 0) {
		if (depth > 128) throw ParseError("java.lang.StackOverflowError");
		int count = u2(offset);
		offset += 2;
		int rendered = 0;
		while (count-- > 0) {
			std::optional<std::string> name;
			if (named) {
				name = utf8(offset);
				offset += 2;
			}
			offset = elementValue(visit, out, rendered, offset, name, depth + 1);
		}
		return offset;
	}

	int64_t elementValue(bool visit, std::string* out, int& rendered, int64_t offset, const std::optional<std::string>& name,
			int depth) {
		if (!visit) {
			switch (u1(offset)) {
				case 'e': return offset + 5;
				case '@': return elementValues(false, nullptr, offset + 3, true, depth);
				case '[': return elementValues(false, nullptr, offset + 1, false, depth);
				default: return offset + 3;
			}
		}
		int tag = u1(offset++);
		switch (tag) {
			case 'B':
				appendValue(out, rendered, name);
				if (out) *out += "(byte)" + std::to_string(static_cast<int8_t>(s4(cpOffset(u2(offset)))));
				else s4(cpOffset(u2(offset)));
				offset += 2;
				break;
			case 'C':
				appendValue(out, rendered, name);
				if (out) *out += "(char)" + std::to_string(static_cast<uint16_t>(s4(cpOffset(u2(offset)))));
				else s4(cpOffset(u2(offset)));
				offset += 2;
				break;
			case 'S':
				appendValue(out, rendered, name);
				if (out) *out += "(short)" + std::to_string(static_cast<int16_t>(s4(cpOffset(u2(offset)))));
				else s4(cpOffset(u2(offset)));
				offset += 2;
				break;
			case 'Z':
				appendValue(out, rendered, name);
				if (out) *out += s4(cpOffset(u2(offset))) == 0 ? "false" : "true";
				else s4(cpOffset(u2(offset)));
				offset += 2;
				break;
			case 'D': case 'F': case 'I': case 'J': {
				Constant c = constant(u2(offset));
				appendValue(out, rendered, name);
				appendConstantValue(out, c);
				offset += 2;
				break;
			}
			case 's': {
				auto value = utf8(offset);
				appendValue(out, rendered, name);
				if (out) {
					if (!value) throw ParseError("java.lang.NullPointerException");
					appendQuoted(*out, *value);
				}
				offset += 2;
				break;
			}
			case 'e': {
				auto desc = utf8(offset);
				auto value = utf8(offset + 2);
				appendValue(out, rendered, name);
				if (out) *out += str(desc) + "." + str(value);
				offset += 4;
				break;
			}
			case 'c': {
				auto desc = utf8(offset);
				if (!desc) throw ParseError("java.lang.NullPointerException");
				std::string className = out ? descriptorClassName(*desc) : std::string();
				appendValue(out, rendered, name);
				if (out) *out += className + ".class";
				offset += 2;
				break;
			}
			case '@': {
				auto desc = utf8(offset);
				appendValue(out, rendered, name);
				if (out) *out += "@" + str(desc) + "(";
				offset = elementValues(true, out, offset + 2, true, depth);
				if (out) *out += ")";
				break;
			}
			case '[': {
				int count = u2(offset);
				offset += 2;
				appendValue(out, rendered, name);
				if (out) *out += "{";
				if (count == 0) {
					offset = elementValues(true, out, offset - 2, false, depth);
				} else {
					int first = u1(offset);
					switch (first) {
						case 'B': case 'Z': case 'S': case 'C': case 'I': case 'J': case 'F': case 'D':
							for (int i = 0; i < count; i++) {
								int64_t cp = cpOffset(u2(offset + 1));
								std::string value;
								if (first == 'J' || first == 'D') {
									int64_t bits = s8(cp);
									if (first == 'J') {
										value = std::to_string(bits) + "L";
									} else {
										double d;
										std::memcpy(&d, &bits, 8);
										value = javaDouble(d) + "D";
									}
								} else {
									int32_t bits = s4(cp);
									switch (first) {
										case 'B': value = "(byte)" + std::to_string(static_cast<int8_t>(bits)); break;
										case 'Z': value = bits == 0 ? "false" : "true"; break;
										case 'S': value = "(short)" + std::to_string(static_cast<int16_t>(bits)); break;
										case 'C': value = "(char)" + std::to_string(static_cast<uint16_t>(bits)); break;
										case 'I': value = std::to_string(bits); break;
										default: {
											float f;
											std::memcpy(&f, &bits, 4);
											value = javaFloat(f) + "F";
										}
									}
								}
								if (out) {
									if (i) *out += ", ";
									*out += value;
								}
								offset += 3;
							}
							break;
						default:
							offset = elementValues(true, out, offset - 2, false, depth);
							break;
					}
				}
				if (out) *out += "}";
				break;
			}
			default:
				illegalArgument();
		}
		return offset;
	}

	/** Reads a RuntimeVisible/InvisibleAnnotations attribute. */
	void annotations(int64_t offset, bool visible, bool visit, std::string* out, bool classLevel = false) {
		int count = u2(offset);
		offset += 2;
		while (count-- > 0) {
			auto desc = utf8(offset);
			offset += 2;
			if (out) *out += std::string(classLevel ? "\n" : "") + TAB + "@" + str(desc) + "(";
			offset = elementValues(visit, out, offset, true);
			if (out) *out += visible ? ")\n" : ") // invisible\n";
		}
	}

	/** ClassReader.readTypeAnnotationTarget. */
	int64_t typeAnnotationTarget(Context& context, int64_t offset) {
		int64_t current = offset;
		int targetType = s4(offset);
		switch (static_cast<uint32_t>(targetType) >> 24) {
			case 0x00: case 0x01: case 0x16:
				targetType &= static_cast<int>(0xFFFF0000);
				current += 2;
				break;
			case 0x13: case 0x14: case 0x15:
				targetType &= static_cast<int>(0xFF000000);
				current += 1;
				break;
			case 0x40: case 0x41: {
				targetType &= static_cast<int>(0xFF000000);
				int tableLength = u2(current + 1);
				current += 3;
				context.rangeStarts.clear();
				context.rangeEnds.clear();
				context.rangeIndices.clear();
				for (int i = 0; i < tableLength; ++i) {
					int startPc = u2(current);
					int length = u2(current + 2);
					int index = u2(current + 4);
					current += 6;
					if (!context.labels) throw ParseError("java.lang.NullPointerException");
					createLabel(context, startPc);
					createLabel(context, startPc + length);
					context.rangeStarts.push_back(startPc);
					context.rangeEnds.push_back(startPc + length);
					context.rangeIndices.push_back(index);
				}
				break;
			}
			case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B:
				targetType &= static_cast<int>(0xFF0000FF);
				current += 4;
				break;
			case 0x10: case 0x11: case 0x12: case 0x17: case 0x42:
				targetType &= static_cast<int>(0xFFFFFF00);
				current += 3;
				break;
			case 0x43: case 0x44: case 0x45: case 0x46:
				targetType &= static_cast<int>(0xFF000000);
				current += 3;
				break;
			default:
				illegalArgument();
		}
		context.typeRef = targetType;
		int pathLength = u1(current);
		context.typePath = current + 1 + 2 * pathLength <= n_ ? typePathString(b_ + current + 1, pathLength) : "null";
		return current + 1 + 2 * pathLength;
	}

	/** Reads a member-level RuntimeVisible/InvisibleTypeAnnotations attribute. */
	void typeAnnotations(int64_t offset, bool visible, bool visit, std::string* out, bool classLevel = false) {
		Context context;
		int count = u2(offset);
		offset += 2;
		while (count-- > 0) {
			offset = typeAnnotationTarget(context, offset);
			auto desc = utf8(offset);
			offset += 2;
			if (out) *out += std::string(classLevel ? "\n" : "") + TAB + "@" + str(desc) + "(";
			offset = elementValues(visit, out, offset, true);
			if (out) *out += ") : " + typeReferenceString(context.typeRef) + ", " + context.typePath + (visible ? "\n" : INVISIBLE);
		}
	}

	TypeAnnotation readTypeAnnotation(Context& context, int64_t offset, bool visible) {
		TypeAnnotation annotation;
		offset = typeAnnotationTarget(context, offset);
		annotation.typeRef = context.typeRef;
		annotation.path = context.typePath;
		annotation.desc = str(utf8(offset));
		annotation.visible = visible;
		elementValues(true, (options_.text || options_.annotationValues) ? &annotation.values : nullptr, offset + 2, true);
		return annotation;
	}

	// ----- code -----

	static void createLabel(Context& context, int64_t offset) {
		if (offset < 0 || offset > context.codeLength) outOfBounds(offset, static_cast<size_t>(context.codeLength) + 1);
		(*context.labels)[offset] = 1;
	}

	void readCode(Method& method, int64_t codeOffset);

	void readMethod(ClassModel& model, int64_t& offset);
	void readField(ClassModel& model, int64_t& offset);
	int64_t readRecordComponent(std::string* out, int64_t offset);
	void readModule(std::string* out, int64_t moduleOffset, int64_t packagesOffset, const std::optional<std::string>& mainClass);
	void attributeText(std::string* out, const std::vector<std::string>& names, bool classLevel) {
		if (!out) return;
		for (auto it = names.rbegin(); it != names.rend(); ++it) {
			if (classLevel) *out += "\n";
			*out += std::string(TAB) + "ATTRIBUTE " + *it + " : unknown\n";
		}
	}

	const ParseOptions& options_;
	const uint8_t* b_;
	int64_t n_;
	std::vector<uint8_t> patched_;
	std::vector<int64_t> cp_;
	std::vector<std::optional<std::string>> utf_;
	std::vector<int64_t> bsm_;
	bool hasBsm_ = false;
	int64_t header_ = 0;
	int classAccess_ = 0;
};

ClassModel Reader::accept() {
	ClassModel model;
	bool text = options_.text;
	bool full = options_.code;
	int64_t offset = header_;
	int accessFlags = u2(offset);
	model.rawAccess = accessFlags;
	auto thisClass = stringish(offset + 2);
	auto superClass = stringish(offset + 4);
	int interfaceCount = u2(offset + 6);
	offset += 8;
	for (int i = 0; i < interfaceCount; ++i) {
		model.interfaces.push_back(str(stringish(offset)));
		offset += 2;
	}
	int64_t innerClassesOffset = 0, enclosingMethodOffset = 0, nestMembersOffset = 0, permittedSubclassesOffset = 0;
	int64_t visibleAnnotations = 0, invisibleAnnotations = 0, visibleTypeAnnotations = 0, invisibleTypeAnnotations = 0;
	int64_t recordOffset = 0, moduleOffset = 0, modulePackagesOffset = 0;
	std::optional<std::string> signature, sourceFile, sourceDebug, nestHost, moduleMainClass;
	std::vector<std::string> attributes;
	int64_t attributeOffset = firstAttributeOffset();
	for (int i = u2(attributeOffset - 2); i > 0; --i) {
		auto name = utf8(attributeOffset);
		int length = s4(attributeOffset + 2);
		attributeOffset += 6;
		std::string n = str(name);
		if (n == "SourceFile") sourceFile = utf8(attributeOffset);
		else if (n == "InnerClasses") innerClassesOffset = attributeOffset;
		else if (n == "EnclosingMethod") enclosingMethodOffset = attributeOffset;
		else if (n == "NestHost") nestHost = stringish(attributeOffset);
		else if (n == "NestMembers") nestMembersOffset = attributeOffset;
		else if (n == "PermittedSubclasses") permittedSubclassesOffset = attributeOffset;
		else if (n == "Signature") signature = utf8(attributeOffset);
		else if (n == "RuntimeVisibleAnnotations") visibleAnnotations = attributeOffset;
		else if (n == "RuntimeVisibleTypeAnnotations") visibleTypeAnnotations = attributeOffset;
		else if (n == "Deprecated") accessFlags |= ACC_DEPRECATED;
		else if (n == "Synthetic") accessFlags |= ACC_SYNTHETIC;
		else if (n == "SourceDebugExtension") {
			if (length > n_ - attributeOffset) illegalArgument();
			if (length < 0) throw ParseError("java.lang.NegativeArraySizeException: " + std::to_string(length));
			sourceDebug = modifiedUtf8(attributeOffset, length);
		} else if (n == "RuntimeInvisibleAnnotations") invisibleAnnotations = attributeOffset;
		else if (n == "RuntimeInvisibleTypeAnnotations") invisibleTypeAnnotations = attributeOffset;
		else if (n == "Record") {
			recordOffset = attributeOffset;
			accessFlags |= ACC_RECORD;
		} else if (n == "Module") moduleOffset = attributeOffset;
		else if (n == "ModuleMainClass") moduleMainClass = stringish(attributeOffset);
		else if (n == "ModulePackages") modulePackagesOffset = attributeOffset;
		else if (n != "BootstrapMethods") {
			checkAttribute(attributeOffset, length);
			attributes.push_back(n);
		}
		attributeOffset += length;
	}
	model.version = s4(cpOffset(1) - 7);
	model.access = accessFlags;
	// Textifier only records the class access for non-module classes.
	classAccess_ = (accessFlags & ACC_MODULE) ? 0 : accessFlags;
	model.name = str(thisClass);
	model.superName = superClass;
	model.signature = signature;
	model.sourceFile = sourceFile;
	std::string* out = text ? &model.text : nullptr;

	if (out && !(accessFlags & ACC_MODULE)) {
		int major = model.version & 0xFFFF;
		int minor = static_cast<uint32_t>(model.version) >> 16;
		std::string& t = *out;
		t += "// class version " + std::to_string(major) + "." + std::to_string(minor) + " (" + std::to_string(model.version) + ")\n";
		if (accessFlags & ACC_DEPRECATED) t += "// DEPRECATED\n";
		if (accessFlags & ACC_RECORD) t += "// RECORD\n";
		t += rawAccess(accessFlags);
		if (signature) t += signatureLines("", model.name, *signature, accessFlags);
		t += accessText(accessFlags & ~(0x0020 | ACC_MODULE));
		if (accessFlags & ACC_ANNOTATION) t += "@interface ";
		else if (accessFlags & ACC_INTERFACE) t += "interface ";
		else if (!(accessFlags & ACC_ENUM)) t += "class ";
		t += model.name;
		if (superClass && *superClass != "java/lang/Object") t += " extends " + *superClass;
		if (!model.interfaces.empty()) {
			t += " implements ";
			for (size_t i = 0; i < model.interfaces.size(); i++) {
				t += model.interfaces[i];
				if (i + 1 != model.interfaces.size()) t += ' ';
			}
		}
		t += " {\n\n";
	}
	if (full && (sourceFile || sourceDebug) && out) {
		if (sourceFile) *out += std::string(TAB) + "// compiled from: " + *sourceFile + "\n";
		if (sourceDebug) *out += std::string(TAB) + "// debug info: " + *sourceDebug + "\n";
	}
	if (moduleOffset != 0) readModule(out, moduleOffset, modulePackagesOffset, moduleMainClass);
	if (nestHost && out) *out += std::string(TAB) + "NESTHOST " + *nestHost + "\n";
	if (enclosingMethodOffset != 0) {
		auto owner = stringish(enclosingMethodOffset);
		int methodIndex = u2(enclosingMethodOffset + 2);
		std::optional<std::string> name, type;
		if (methodIndex != 0) {
			name = utf8(cpOffset(methodIndex));
			type = utf8(cpOffset(methodIndex) + 2);
		}
		if (out) *out += std::string(TAB) + "OUTERCLASS " + str(owner) + " " + (name ? *name + " " : "") + str(type) + "\n";
	}
	if (visibleAnnotations) annotations(visibleAnnotations, true, full, out, true);
	if (invisibleAnnotations) annotations(invisibleAnnotations, false, full, out, true);
	if (visibleTypeAnnotations) typeAnnotations(visibleTypeAnnotations, true, full, out, true);
	if (invisibleTypeAnnotations) typeAnnotations(invisibleTypeAnnotations, false, full, out, true);
	attributeText(out, attributes, true);
	if (nestMembersOffset) {
		int count = u2(nestMembersOffset);
		int64_t current = nestMembersOffset + 2;
		while (count-- > 0) {
			auto member = stringish(current);
			if (out) *out += std::string(TAB) + "NESTMEMBER " + str(member) + "\n";
			current += 2;
		}
	}
	if (permittedSubclassesOffset) {
		int count = u2(permittedSubclassesOffset);
		int64_t current = permittedSubclassesOffset + 2;
		while (count-- > 0) {
			auto subclass = stringish(current);
			if (out) *out += std::string(TAB) + "PERMITTEDSUBCLASS " + str(subclass) + "\n";
			current += 2;
		}
	}
	if (innerClassesOffset) {
		int count = u2(innerClassesOffset);
		int64_t current = innerClassesOffset + 2;
		while (count-- > 0) {
			auto name = stringish(current);
			auto outer = stringish(current + 2);
			auto inner = utf8(current + 4);
			int access = u2(current + 6);
			if (out) {
				*out += std::string(TAB) + rawAccess(access & ~0x0020) + TAB + accessText(access) + "INNERCLASS " + str(name) + " " + str(outer)
						+ " " + str(inner) + "\n";
			}
			current += 8;
		}
	}
	if (recordOffset) {
		int count = u2(recordOffset);
		int64_t current = recordOffset + 2;
		while (count-- > 0) current = readRecordComponent(out, current);
	}
	int fieldsCount = u2(offset);
	offset += 2;
	while (fieldsCount-- > 0) readField(model, offset);
	int methodsCount = u2(offset);
	offset += 2;
	while (methodsCount-- > 0) readMethod(model, offset);
	return model;
}

void Reader::readModule(std::string* out, int64_t offset, int64_t packagesOffset, const std::optional<std::string>& mainClass) {
	auto name = stringish(offset);
	int flags = u2(offset + 2);
	auto version = utf8(offset + 4);
	offset += 6;
	if (!options_.code) return;
	if (out) {
		*out += std::string((flags & 0x0020) ? "open " : "") + "module " + str(name) + " { " + (version ? "// " + *version : "") + "\n\n";
	}
	if (mainClass && out) *out += "  // main class " + *mainClass + "\n";
	if (packagesOffset) {
		int count = u2(packagesOffset);
		int64_t current = packagesOffset + 2;
		while (count-- > 0) {
			auto package = stringish(current);
			if (out) *out += "  // package " + str(package) + "\n";
			current += 2;
		}
	}
	int requireCount = u2(offset);
	offset += 2;
	while (requireCount-- > 0) {
		auto module = stringish(offset);
		int access = u2(offset + 2);
		auto requireVersion = utf8(offset + 4);
		offset += 6;
		if (out) {
			*out += std::string(TAB) + "requires ";
			if (access & 0x0020) *out += "transitive ";
			if (access & 0x0040) *out += "static ";
			*out += str(module) + ";" + rawAccess(access);
			if (requireVersion) *out += "  // version " + *requireVersion + "\n";
		}
	}
	for (const char* keyword : {"exports ", "opens "}) {
		int count = u2(offset);
		offset += 2;
		while (count-- > 0) {
			auto package = stringish(offset);
			int access = u2(offset + 2);
			int toCount = u2(offset + 4);
			offset += 6;
			std::vector<std::string> modules;
			for (int i = 0; i < toCount; ++i) {
				modules.push_back(str(stringish(offset)));
				offset += 2;
			}
			if (out) {
				*out += std::string(TAB) + keyword + str(package) + (modules.empty() ? ";" : " to") + rawAccess(access);
				for (size_t i = 0; i < modules.size(); ++i)
					*out += std::string(TAB2) + modules[i] + (i + 1 != modules.size() ? ",\n" : ";\n");
			}
		}
	}
	int uses = u2(offset);
	offset += 2;
	while (uses-- > 0) {
		auto service = stringish(offset);
		if (out) *out += std::string(TAB) + "uses " + str(service) + ";\n";
		offset += 2;
	}
	int provides = u2(offset);
	offset += 2;
	while (provides-- > 0) {
		auto service = stringish(offset);
		int withCount = u2(offset + 2);
		offset += 4;
		std::vector<std::string> providers;
		for (int i = 0; i < withCount; ++i) {
			providers.push_back(str(stringish(offset)));
			offset += 2;
		}
		if (out) {
			*out += std::string(TAB) + "provides " + str(service) + " with\n";
			for (size_t i = 0; i < providers.size(); ++i)
				*out += std::string(TAB2) + providers[i] + (i + 1 != providers.size() ? ",\n" : ";\n");
		}
	}
}

int64_t Reader::readRecordComponent(std::string* out, int64_t offset) {
	auto name = utf8(offset);
	auto desc = utf8(offset + 2);
	offset += 4;
	std::optional<std::string> signature;
	int64_t visible = 0, invisible = 0, visibleType = 0, invisibleType = 0;
	std::vector<std::string> attributes;
	int count = u2(offset);
	offset += 2;
	while (count-- > 0) {
		std::string attributeName = str(utf8(offset));
		int length = s4(offset + 2);
		offset += 6;
		if (attributeName == "Signature") signature = utf8(offset);
		else if (attributeName == "RuntimeVisibleAnnotations") visible = offset;
		else if (attributeName == "RuntimeVisibleTypeAnnotations") visibleType = offset;
		else if (attributeName == "RuntimeInvisibleAnnotations") invisible = offset;
		else if (attributeName == "RuntimeInvisibleTypeAnnotations") invisibleType = offset;
		else {
			checkAttribute(offset, length);
			attributes.push_back(attributeName);
		}
		offset += length;
	}
	if (!options_.code) return offset;
	if (out) {
		*out += std::string(TAB) + "RECORDCOMPONENT ";
		if (signature) *out += signatureLines(TAB, str(name), *signature, classAccess_);
		*out += std::string(TAB) + str(desc) + " " + str(name) + "\n";
	}
	if (visible) annotations(visible, true, true, out);
	if (invisible) annotations(invisible, false, true, out);
	if (visibleType) typeAnnotations(visibleType, true, true, out);
	if (invisibleType) typeAnnotations(invisibleType, false, true, out);
	attributeText(out, attributes, false);
	return offset;
}

void Reader::readField(ClassModel& model, int64_t& offset) {
	Field field;
	int access = u2(offset);
	auto name = utf8(offset + 2);
	auto desc = utf8(offset + 4);
	offset += 6;
	std::optional<Constant> value;
	std::optional<std::string> signature;
	int64_t visible = 0, invisible = 0, visibleType = 0, invisibleType = 0;
	std::vector<std::string> attributes;
	int count = u2(offset);
	offset += 2;
	while (count-- > 0) {
		std::string attributeName = str(utf8(offset));
		int length = s4(offset + 2);
		offset += 6;
		if (attributeName == "ConstantValue") {
			int index = u2(offset);
			if (index != 0) value = constant(index);
			else value.reset();
		} else if (attributeName == "Signature") signature = utf8(offset);
		else if (attributeName == "Deprecated") access |= ACC_DEPRECATED;
		else if (attributeName == "Synthetic") access |= ACC_SYNTHETIC;
		else if (attributeName == "RuntimeVisibleAnnotations") visible = offset;
		else if (attributeName == "RuntimeVisibleTypeAnnotations") visibleType = offset;
		else if (attributeName == "RuntimeInvisibleAnnotations") invisible = offset;
		else if (attributeName == "RuntimeInvisibleTypeAnnotations") invisibleType = offset;
		else {
			checkAttribute(offset, length);
			attributes.push_back(attributeName);
		}
		offset += length;
	}
	if (!options_.code) return;
	field.access = access;
	field.name = str(name);
	field.desc = str(desc);
	field.signature = signature;
	std::string* out = options_.text ? &field.text : nullptr;
	if (out) {
		std::string& t = *out;
		t += "\n";
		if (access & ACC_DEPRECATED) t += std::string(TAB) + "// DEPRECATED\n";
		t += std::string(TAB) + rawAccess(access);
		if (signature) t += signatureLines(TAB, field.name, *signature, classAccess_);
		t += std::string(TAB) + accessText(access) + field.desc + " " + field.name;
		if (value) {
			t += " = ";
			t += value->textify();
		}
		t += "\n";
	}
	if (visible) annotations(visible, true, true, out);
	if (invisible) annotations(invisible, false, true, out);
	if (visibleType) typeAnnotations(visibleType, true, true, out);
	if (invisibleType) typeAnnotations(invisibleType, false, true, out);
	attributeText(out, attributes, false);
	model.fields.push_back(std::move(field));
}

void Reader::readMethod(ClassModel& model, int64_t& offset) {
	Method method;
	int access = u2(offset);
	auto name = utf8(offset + 2);
	auto desc = utf8(offset + 4);
	offset += 6;
	int64_t codeOffset = 0, visible = 0, invisible = 0, visibleType = 0, invisibleType = 0, annotationDefault = 0;
	int64_t visibleParameters = 0, invisibleParameters = 0, parametersOffset = 0;
	std::optional<std::vector<std::string>> exceptions;
	int signatureIndex = 0;
	std::vector<std::string> attributes;
	int count = u2(offset);
	offset += 2;
	while (count-- > 0) {
		std::string attributeName = str(utf8(offset));
		int length = s4(offset + 2);
		offset += 6;
		if (attributeName == "Code") {
			if (options_.code) codeOffset = offset;
		} else if (attributeName == "Exceptions") {
			int exceptionCount = u2(offset);
			exceptions.emplace();
			int64_t current = offset + 2;
			for (int i = 0; i < exceptionCount; ++i) {
				exceptions->push_back(str(stringish(current)));
				current += 2;
			}
		} else if (attributeName == "Signature") signatureIndex = u2(offset);
		else if (attributeName == "Deprecated") access |= ACC_DEPRECATED;
		else if (attributeName == "RuntimeVisibleAnnotations") visible = offset;
		else if (attributeName == "RuntimeVisibleTypeAnnotations") visibleType = offset;
		else if (attributeName == "AnnotationDefault") annotationDefault = offset;
		else if (attributeName == "Synthetic") access |= ACC_SYNTHETIC;
		else if (attributeName == "RuntimeInvisibleAnnotations") invisible = offset;
		else if (attributeName == "RuntimeInvisibleTypeAnnotations") invisibleType = offset;
		else if (attributeName == "RuntimeVisibleParameterAnnotations") visibleParameters = offset;
		else if (attributeName == "RuntimeInvisibleParameterAnnotations") invisibleParameters = offset;
		else if (attributeName == "MethodParameters") parametersOffset = offset;
		else {
			checkAttribute(offset, length);
			attributes.push_back(attributeName);
		}
		offset += length;
	}
	method.access = access;
	method.name = str(name);
	method.desc = str(desc);
	if (signatureIndex != 0) method.signature = utfAt(signatureIndex);
	if (exceptions) method.exceptions = *exceptions;
	if (!options_.code) {
		model.methods.push_back(std::move(method));
		return;
	}
	std::string* out = options_.text ? &method.text : nullptr;
	if (out) {
		std::string& t = *out;
		t += "\n";
		if (access & ACC_DEPRECATED) t += std::string(TAB) + "// DEPRECATED\n";
		t += std::string(TAB) + rawAccess(access);
		if (method.signature) t += signatureLines(TAB, method.name, *method.signature, classAccess_);
		t += std::string(TAB) + accessText(access & ~(0x0040 | 0x0080));
		if (access & ACC_NATIVE) t += "native ";
		if (access & ACC_VARARGS) t += "varargs ";
		if (access & ACC_BRIDGE) t += "bridge ";
		if ((classAccess_ & ACC_INTERFACE) && !(access & (ACC_ABSTRACT | ACC_STATIC))) t += "default ";
		t += method.name + method.desc;
		if (!method.exceptions.empty()) {
			t += " throws";
			for (const auto& exception : method.exceptions) t += " " + exception;
		}
		t += "\n";
	}
	if (parametersOffset) {
		int parameters = u1(parametersOffset);
		int64_t current = parametersOffset + 1;
		while (parameters-- > 0) {
			auto parameterName = utf8(current);
			int parameterAccess = u2(current + 2);
			if (out) *out += std::string(TAB2) + "// parameter " + accessText(parameterAccess) + " " + (parameterName ? *parameterName : "<no name>") + "\n";
			current += 4;
		}
	}
	if (annotationDefault) {
		if (out) *out += std::string(TAB2) + "default=";
		int rendered = 0;
		elementValue(true, out, rendered, annotationDefault, std::nullopt, 0);
		if (out) *out += "\n";
	}
	if (visible) annotations(visible, true, true, out);
	if (invisible) annotations(invisible, false, true, out);
	if (visibleType) typeAnnotations(visibleType, true, true, out);
	if (invisibleType) typeAnnotations(invisibleType, false, true, out);
	for (int pass = 0; pass < 2; pass++) {
		int64_t parameterOffset = pass == 0 ? visibleParameters : invisibleParameters;
		if (!parameterOffset) continue;
		bool isVisible = pass == 0;
		int parameters = u1(parameterOffset);
		int64_t current = parameterOffset + 1;
		if (out)
			*out += std::string(TAB2) + "// annotable parameter count: " + std::to_string(parameters) + (isVisible ? " (visible)\n" : " (invisible)\n");
		for (int i = 0; i < parameters; ++i) {
			int annotationCount = u2(current);
			current += 2;
			while (annotationCount-- > 0) {
				auto annotationDesc = utf8(current);
				current += 2;
				if (!options_.text) {
					// MethodNode.visitParameterAnnotation stores annotations in an array sized by the descriptor.
					int arguments = argumentCount(method.desc);
					if (i >= arguments) outOfBounds(i, static_cast<size_t>(arguments));
				}
				if (out) *out += std::string(TAB2) + "@" + str(annotationDesc) + "(";
				current = elementValues(true, out, current, true);
				if (out) *out += (isVisible ? ") // parameter " : ") // invisible, parameter ") + std::to_string(i) + "\n";
			}
		}
	}
	attributeText(out, attributes, false);
	if (codeOffset) readCode(method, codeOffset);
	model.methods.push_back(std::move(method));
}

void Reader::readCode(Method& method, int64_t codeOffset) {
	int64_t offset = codeOffset;
	method.hasCode = true;
	method.maxStack = u2(offset);
	method.maxLocals = u2(offset + 2);
	int codeLength = s4(offset + 4);
	offset += 8;
	if (codeLength > n_ - offset) illegalArgument();
	if (codeLength < 0) throw ParseError("java.lang.NegativeArraySizeException: " + std::to_string(codeLength + 1));
	const int64_t start = offset;
	const int64_t end = offset + codeLength;
	std::vector<char> labels(static_cast<size_t>(codeLength) + 1, 0);
	Context context;
	context.labels = &labels;
	context.codeLength = codeLength;
	auto label = [&](int64_t target) { createLabel(context, target); };

	// First pass: create labels for jump targets.
	while (offset < end) {
		int bytecodeOffset = static_cast<int>(offset - start);
		int opcode = u1(offset);
		switch (opcode) {
			case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7: case 8: case 9: case 10: case 11: case 12: case 13:
			case 14: case 15: case 26: case 27: case 28: case 29: case 30: case 31: case 32: case 33: case 34: case 35: case 36:
			case 37: case 38: case 39: case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47: case 48: case 49:
			case 50: case 51: case 52: case 53: case 59: case 60: case 61: case 62: case 63: case 64: case 65: case 66: case 67:
			case 68: case 69: case 70: case 71: case 72: case 73: case 74: case 75: case 76: case 77: case 78: case 79: case 80:
			case 81: case 82: case 83: case 84: case 85: case 86: case 87: case 88: case 89: case 90: case 91: case 92: case 93:
			case 94: case 95: case 96: case 97: case 98: case 99: case 100: case 101: case 102: case 103: case 104: case 105:
			case 106: case 107: case 108: case 109: case 110: case 111: case 112: case 113: case 114: case 115: case 116:
			case 117: case 118: case 119: case 120: case 121: case 122: case 123: case 124: case 125: case 126: case 127:
			case 128: case 129: case 130: case 131: case 133: case 134: case 135: case 136: case 137: case 138: case 139:
			case 140: case 141: case 142: case 143: case 144: case 145: case 146: case 147: case 148: case 149: case 150:
			case 151: case 152: case 172: case 173: case 174: case 175: case 176: case 177: case 190: case 191: case 194:
			case 195:
				offset += 1;
				break;
			case 153: case 154: case 155: case 156: case 157: case 158: case 159: case 160: case 161: case 162: case 163:
			case 164: case 165: case 166: case 167: case 168: case 198: case 199:
				label(bytecodeOffset + s2(offset + 1));
				offset += 3;
				break;
			case 202: case 203: case 204: case 205: case 206: case 207: case 208: case 209: case 210: case 211: case 212:
			case 213: case 214: case 215: case 216: case 217: case 218: case 219:
				label(bytecodeOffset + u2(offset + 1));
				offset += 3;
				break;
			case 200: case 201: case 220:
				label(add32(bytecodeOffset, s4(offset + 1)));
				offset += 5;
				break;
			case 196:
				switch (u1(offset + 1)) {
					case 21: case 22: case 23: case 24: case 25: case 54: case 55: case 56: case 57: case 58: case 169:
						offset += 4;
						break;
					case 132:
						offset += 6;
						break;
					default:
						illegalArgument();
				}
				break;
			case 170: {
				offset += 4 - (bytecodeOffset & 3);
				label(add32(bytecodeOffset, s4(offset)));
				int32_t entries = static_cast<int32_t>(static_cast<uint32_t>(s4(offset + 8)) - static_cast<uint32_t>(s4(offset + 4)) + 1u);
				offset += 12;
				while (entries-- > 0) {
					label(add32(bytecodeOffset, s4(offset)));
					offset += 4;
				}
				break;
			}
			case 171: {
				offset += 4 - (bytecodeOffset & 3);
				label(add32(bytecodeOffset, s4(offset)));
				int32_t cases = s4(offset + 4);
				offset += 8;
				while (cases-- > 0) {
					label(add32(bytecodeOffset, s4(offset + 4)));
					offset += 8;
				}
				break;
			}
			case 21: case 22: case 23: case 24: case 25: case 54: case 55: case 56: case 57: case 58: case 169: case 16: case 188:
			case 18:
				offset += 2;
				break;
			case 17: case 19: case 20: case 178: case 179: case 180: case 181: case 182: case 183: case 184: case 187: case 189:
			case 192: case 193: case 132:
				offset += 3;
				break;
			case 185: case 186:
				offset += 5;
				break;
			case 197:
				offset += 4;
				break;
			default:
				illegalArgument();
		}
	}

	// Exception table.
	int exceptionTableLength = u2(offset);
	offset += 2;
	while (exceptionTableLength-- > 0) {
		TryCatchBlock block;
		block.start = u2(offset);
		label(block.start);
		block.end = u2(offset + 2);
		label(block.end);
		block.handler = u2(offset + 4);
		label(block.handler);
		block.type = utf8(cpOffset(u2(offset + 6)));
		offset += 8;
		method.tryCatchBlocks.push_back(std::move(block));
	}

	// Code attributes.
	int64_t localVariableTable = 0, localVariableTypeTable = 0;
	std::vector<int64_t> visibleOffsets, invisibleOffsets;
	bool hasVisible = false, hasInvisible = false;
	std::unordered_map<int, std::vector<int>> lines;
	std::vector<std::string> attributes;
	int attributeCount = u2(offset);
	offset += 2;
	while (attributeCount-- > 0) {
		std::string name = str(utf8(offset));
		int length = s4(offset + 2);
		offset += 6;
		if (name == "LocalVariableTable") {
			localVariableTable = offset;
			int64_t current = offset;
			int count = u2(current);
			current += 2;
			while (count-- > 0) {
				int startPc = u2(current);
				label(startPc);
				int length2 = u2(current + 2);
				label(startPc + length2);
				current += 10;
			}
		} else if (name == "LocalVariableTypeTable") {
			localVariableTypeTable = offset;
		} else if (name == "LineNumberTable") {
			int64_t current = offset + 2;
			int count = u2(offset);
			while (count-- > 0) {
				int startPc = u2(current);
				int line = u2(current + 2);
				current += 4;
				label(startPc);
				auto& list = lines[startPc];
				// Label.addLineNumber: the first non-zero line replaces a zero "first line".
				if (list.empty()) list.push_back(line);
				else if (list[0] == 0) list[0] = line;
				else list.push_back(line);
			}
		} else if (name == "RuntimeVisibleTypeAnnotations" || name == "RuntimeInvisibleTypeAnnotations") {
			bool visible = name == "RuntimeVisibleTypeAnnotations";
			std::vector<int64_t>& offsets = visible ? visibleOffsets : invisibleOffsets;
			(visible ? hasVisible : hasInvisible) = true;
			offsets.clear();
			int64_t current = offset;
			int count = u2(current);
			current += 2;
			for (int i = 0; i < count; ++i) {
				offsets.push_back(current);
				int targetType = s4(current);
				int sort = static_cast<uint32_t>(targetType) >> 24;
				switch (sort) {
					case 0x40: case 0x41: {
						int tableLength = u2(current + 1);
						current += 3;
						while (tableLength-- > 0) {
							int startPc = u2(current);
							int length2 = u2(current + 2);
							current += 6;
							label(startPc);
							label(startPc + length2);
						}
						break;
					}
					case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B:
						current += 4;
						break;
					case 0x10: case 0x11: case 0x12: case 0x17: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46:
						current += 3;
						break;
					default:
						illegalArgument();
				}
				int pathLength = u1(current);
				if (sort == 0x42) {
					std::string path = current + 1 + 2 * pathLength <= n_ ? typePathString(b_ + current + 1, pathLength) : "null";
					current += 1 + 2 * pathLength;
					TryCatchAnnotation annotation;
					annotation.block = (targetType & 0x00FFFF00) >> 8;
					annotation.annotation.typeRef = targetType & static_cast<int>(0xFFFFFF00);
					annotation.annotation.path = path;
					annotation.annotation.desc = str(utf8(current));
					annotation.annotation.visible = visible;
					current += 2;
					if (!options_.text && annotation.block >= static_cast<int>(method.tryCatchBlocks.size()))
						throw ParseError("java.lang.IndexOutOfBoundsException: Index " + std::to_string(annotation.block) + " out of bounds for length "
								+ std::to_string(method.tryCatchBlocks.size()));
					current = elementValues(true, (options_.text || options_.annotationValues) ? &annotation.annotation.values : nullptr, current, true);
					method.tryCatchAnnotations.push_back(std::move(annotation));
				} else {
					current += 3 + 2 * pathLength;
					current = elementValues(false, nullptr, current, true);
				}
			}
		} else if (name == "StackMapTable" || name == "StackMap") {
			// Frames are skipped (ClassReader.SKIP_FRAMES).
		} else {
			checkAttribute(offset, length);
			attributes.push_back(name);
		}
		offset += length;
	}

	auto annotationOffset = [&](const std::vector<int64_t>& offsets, size_t index) -> int {
		if (index >= offsets.size() || u1(offsets[index]) < 0x43) return -1;
		return u2(offsets[index] + 1);
	};
	size_t visibleIndex = 0, invisibleIndex = 0;
	int visibleTarget = annotationOffset(visibleOffsets, 0);
	int invisibleTarget = annotationOffset(invisibleOffsets, 0);

	auto& nodes = method.nodes;
	auto visitLabel = [&](int at, bool withLines) {
		Node node;
		node.kind = NodeKind::Label;
		node.label = at;
		nodes.push_back(node);
		if (!withLines) return;
		auto it = lines.find(at);
		if (it == lines.end() || it->second.empty() || it->second[0] == 0) return;
		for (int line : it->second) {
			Node lineNode;
			lineNode.kind = NodeKind::Line;
			lineNode.label = at;
			lineNode.value = line;
			nodes.push_back(lineNode);
		}
	};
	auto labelAt = [&](int64_t target) -> int {
		if (target < 0 || target > codeLength) outOfBounds(target, static_cast<size_t>(codeLength) + 1);
		return static_cast<int>(target);
	};
	auto simple = [&](NodeKind kind, int opcode) -> Node& {
		Node node;
		node.kind = kind;
		node.opcode = opcode;
		nodes.push_back(std::move(node));
		return nodes.back();
	};

	// Second pass: visit the instructions.
	offset = start;
	while (offset < end) {
		const int bytecodeOffset = static_cast<int>(offset - start);
		if (labels[bytecodeOffset]) visitLabel(bytecodeOffset, true);
		int opcode = u1(offset);
		switch (opcode) {
			case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7: case 8: case 9: case 10: case 11: case 12: case 13:
			case 14: case 15: case 46: case 47: case 48: case 49: case 50: case 51: case 52: case 53: case 79: case 80: case 81:
			case 82: case 83: case 84: case 85: case 86: case 87: case 88: case 89: case 90: case 91: case 92: case 93: case 94:
			case 95: case 96: case 97: case 98: case 99: case 100: case 101: case 102: case 103: case 104: case 105: case 106:
			case 107: case 108: case 109: case 110: case 111: case 112: case 113: case 114: case 115: case 116: case 117:
			case 118: case 119: case 120: case 121: case 122: case 123: case 124: case 125: case 126: case 127: case 128:
			case 129: case 130: case 131: case 133: case 134: case 135: case 136: case 137: case 138: case 139: case 140:
			case 141: case 142: case 143: case 144: case 145: case 146: case 147: case 148: case 149: case 150: case 151:
			case 152: case 172: case 173: case 174: case 175: case 176: case 177: case 190: case 191: case 194: case 195:
				simple(NodeKind::Insn, opcode);
				offset += 1;
				break;
			case 26: case 27: case 28: case 29: case 30: case 31: case 32: case 33: case 34: case 35: case 36: case 37: case 38:
			case 39: case 40: case 41: case 42: case 43: case 44: case 45: {
				int op = opcode - 26;
				simple(NodeKind::Var, 21 + (op >> 2)).value = op & 3;
				offset += 1;
				break;
			}
			case 59: case 60: case 61: case 62: case 63: case 64: case 65: case 66: case 67: case 68: case 69: case 70: case 71:
			case 72: case 73: case 74: case 75: case 76: case 77: case 78: {
				int op = opcode - 59;
				simple(NodeKind::Var, 54 + (op >> 2)).value = op & 3;
				offset += 1;
				break;
			}
			case 153: case 154: case 155: case 156: case 157: case 158: case 159: case 160: case 161: case 162: case 163:
			case 164: case 165: case 166: case 167: case 168: case 198: case 199:
				simple(NodeKind::Jump, opcode).label = labelAt(bytecodeOffset + s2(offset + 1));
				offset += 3;
				break;
			case 200: case 201:
				simple(NodeKind::Jump, opcode - 33).label = labelAt(add32(bytecodeOffset, s4(offset + 1)));
				offset += 5;
				break;
			case 202: case 203: case 204: case 205: case 206: case 207: case 208: case 209: case 210: case 211: case 212:
			case 213: case 214: case 215: case 216: case 217: case 218: case 219: {
				int op = opcode < 218 ? opcode - 49 : opcode - 20;
				int target = labelAt(bytecodeOffset + u2(offset + 1));
				if (op == 167 || op == 168) {
					simple(NodeKind::Jump, op + 33).label = target;
				} else {
					op = op < 167 ? ((op + 1) ^ 1) - 1 : op ^ 1;
					label(bytecodeOffset + 3);
					simple(NodeKind::Jump, op).label = bytecodeOffset + 3;
					simple(NodeKind::Jump, 200).label = target;
				}
				offset += 3;
				break;
			}
			case 220:
				simple(NodeKind::Jump, 200).label = labelAt(add32(bytecodeOffset, s4(offset + 1)));
				offset += 5;
				break;
			case 196: {
				int wide = u1(offset + 1);
				if (wide == 132) {
					Node& node = simple(NodeKind::Iinc, 132);
					node.value = u2(offset + 2);
					node.value2 = s2(offset + 4);
					offset += 6;
				} else {
					simple(NodeKind::Var, wide).value = u2(offset + 2);
					offset += 4;
				}
				break;
			}
			case 170: {
				offset += 4 - (bytecodeOffset & 3);
				Node node;
				node.kind = NodeKind::TableSwitch;
				node.opcode = 170;
				node.label = labelAt(add32(bytecodeOffset, s4(offset)));
				node.value = s4(offset + 4);
				node.value2 = s4(offset + 8);
				offset += 12;
				int32_t entries = static_cast<int32_t>(static_cast<uint32_t>(node.value2) - static_cast<uint32_t>(node.value) + 1u);
				if (entries < 0) throw ParseError("java.lang.NegativeArraySizeException: " + std::to_string(entries));
				if (offset + static_cast<int64_t>(entries) * 4 > n_) outOfBounds(n_, static_cast<size_t>(n_));
				for (int32_t i = 0; i < entries; ++i) {
					node.labels.push_back(labelAt(add32(bytecodeOffset, s4(offset))));
					offset += 4;
				}
				nodes.push_back(std::move(node));
				break;
			}
			case 171: {
				offset += 4 - (bytecodeOffset & 3);
				Node node;
				node.kind = NodeKind::LookupSwitch;
				node.opcode = 171;
				node.label = labelAt(add32(bytecodeOffset, s4(offset)));
				int pairs = s4(offset + 4);
				offset += 8;
				if (pairs < 0) throw ParseError("java.lang.NegativeArraySizeException: " + std::to_string(pairs));
				if (offset + static_cast<int64_t>(pairs) * 8 > n_) outOfBounds(n_, static_cast<size_t>(n_));
				for (int i = 0; i < pairs; ++i) {
					node.keys.push_back(s4(offset));
					node.labels.push_back(labelAt(add32(bytecodeOffset, s4(offset + 4))));
					offset += 8;
				}
				nodes.push_back(std::move(node));
				break;
			}
			case 21: case 22: case 23: case 24: case 25: case 54: case 55: case 56: case 57: case 58: case 169:
				simple(NodeKind::Var, opcode).value = u1(offset + 1);
				offset += 2;
				break;
			case 16: case 188:
				simple(NodeKind::Int, opcode).value = static_cast<int8_t>(u1(offset + 1));
				offset += 2;
				break;
			case 17:
				simple(NodeKind::Int, opcode).value = s2(offset + 1);
				offset += 3;
				break;
			case 18: {
				Constant c = constant(u1(offset + 1));
				simple(NodeKind::Ldc, opcode).cst = std::move(c);
				offset += 2;
				break;
			}
			case 19: case 20: {
				Constant c = constant(u2(offset + 1));
				simple(NodeKind::Ldc, 18).cst = std::move(c);
				offset += 3;
				break;
			}
			case 178: case 179: case 180: case 181: case 182: case 183: case 184: case 185: {
				int64_t cpInfo = cpOffset(u2(offset + 1));
				int64_t nameAndType = cpOffset(u2(cpInfo + 2));
				std::string owner = str(stringish(cpInfo));
				std::string name = str(utf8(nameAndType));
				std::string desc = str(utf8(nameAndType + 2));
				Node& node = simple(opcode < 182 ? NodeKind::Field : NodeKind::Method, opcode);
				node.owner = std::move(owner);
				node.name = std::move(name);
				node.desc = std::move(desc);
				if (opcode >= 182) node.itf = tagAt(cpInfo) == 11;
				offset += opcode == 185 ? 5 : 3;
				break;
			}
			case 186: {
				int64_t cpInfo = cpOffset(u2(offset + 1));
				int64_t nameAndType = cpOffset(u2(cpInfo + 2));
				std::string name = str(utf8(nameAndType));
				std::string desc = str(utf8(nameAndType + 2));
				int64_t bsmOffset = bootstrapMethod(u2(cpInfo));
				Handle handle = bootstrapHandle(u2(bsmOffset), 0);
				int argumentCount = u2(bsmOffset + 2);
				bsmOffset += 4;
				std::vector<Constant> args;
				for (int i = 0; i < argumentCount; i++) {
					args.push_back(constant(u2(bsmOffset)));
					bsmOffset += 2;
				}
				Node& node = simple(NodeKind::Indy, opcode);
				node.name = std::move(name);
				node.desc = std::move(desc);
				node.bsm = std::move(handle);
				node.args = std::move(args);
				offset += 5;
				break;
			}
			case 187: case 189: case 192: case 193: {
				std::string type = str(stringish(offset + 1));
				simple(NodeKind::TypeInsn, opcode).owner = std::move(type);
				offset += 3;
				break;
			}
			case 132: {
				Node& node = simple(NodeKind::Iinc, opcode);
				node.value = u1(offset + 1);
				node.value2 = static_cast<int8_t>(u1(offset + 2));
				offset += 3;
				break;
			}
			case 197: {
				std::string desc = str(stringish(offset + 1));
				Node& node = simple(NodeKind::MultiANewArray, opcode);
				node.owner = std::move(desc);
				node.value = u1(offset + 3);
				offset += 4;
				break;
			}
			default:
				throw ParseError("java.lang.AssertionError");
		}

		// Instruction annotations.
		for (int pass = 0; pass < 2; pass++) {
			bool visible = pass == 0;
			std::vector<int64_t>& offsets = visible ? visibleOffsets : invisibleOffsets;
			size_t& index = visible ? visibleIndex : invisibleIndex;
			int& target = visible ? visibleTarget : invisibleTarget;
			while (index < offsets.size() && target <= bytecodeOffset) {
				if (target == bytecodeOffset) {
					TypeAnnotation annotation = readTypeAnnotation(context, offsets[index], visible);
					for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
						if (it->opcode >= 0) {
							it->annotations.push_back(std::move(annotation));
							break;
						}
					}
				}
				target = annotationOffset(offsets, ++index);
			}
		}
	}
	if (labels[codeLength]) visitLabel(codeLength, false);

	// Local variables.
	if (localVariableTable) {
		std::vector<int64_t> typeTable;
		if (localVariableTypeTable) {
			int count = u2(localVariableTypeTable);
			typeTable.assign(static_cast<size_t>(count) * 3, 0);
			int64_t current = localVariableTypeTable + 2;
			size_t index = typeTable.size();
			while (index > 0) {
				typeTable[--index] = current + 6;
				typeTable[--index] = u2(current + 8);
				typeTable[--index] = u2(current);
				current += 10;
			}
		}
		method.hasLocalVariables = true;
		int count = u2(localVariableTable);
		int64_t current = localVariableTable + 2;
		while (count-- > 0) {
			LocalVariable variable;
			variable.start = u2(current);
			int length = u2(current + 2);
			variable.name = str(utf8(current + 4));
			variable.desc = str(utf8(current + 6));
			variable.index = u2(current + 8);
			variable.end = variable.start + length;
			current += 10;
			for (size_t i = 0; i < typeTable.size(); i += 3) {
				if (typeTable[i] == variable.start && typeTable[i + 1] == variable.index) {
					variable.signature = utf8(typeTable[i + 2]);
					break;
				}
			}
			method.localVariables.push_back(std::move(variable));
		}
	}

	// Local variable annotations.
	for (int pass = 0; pass < 2; pass++) {
		bool visible = pass == 0;
		if (!(visible ? hasVisible : hasInvisible)) continue;
		for (int64_t annotationStart : visible ? visibleOffsets : invisibleOffsets) {
			int targetType = u1(annotationStart);
			if (targetType != 0x40 && targetType != 0x41) continue;
			LocalVariableAnnotation annotation;
			annotation.annotation = readTypeAnnotation(context, annotationStart, visible);
			annotation.start = context.rangeStarts;
			annotation.end = context.rangeEnds;
			annotation.index = context.rangeIndices;
			method.localVariableAnnotations.push_back(std::move(annotation));
		}
	}
	method.codeAttributes.assign(attributes.rbegin(), attributes.rend());
}

} // namespace

bool isClassFile(const uint8_t* data, size_t size) {
	if (size < 8) return false;
	uint32_t magic = static_cast<uint32_t>(data[0]) << 24 | static_cast<uint32_t>(data[1]) << 16 | static_cast<uint32_t>(data[2]) << 8 | data[3];
	int major = classMajor(data);
	return magic == 0xCAFEBABE && major >= 45 && major < 0x100;
}

int classMajor(const uint8_t* data) {
	return data[6] << 8 | data[7];
}

std::string Constant::toString() const {
	switch (kind) {
		case Int:
		case Long: return std::to_string(i);
		case Float: return javaFloat(static_cast<float>(d));
		case Double: return javaDouble(d);
		case String: return s;
		case Type: return s[0] == '[' ? s : "L" + s + ";";
		case MethodType: return s;
		case MethodHandle:
			return handle->owner + "." + handle->name + handle->desc + " (" + std::to_string(handle->tag) + (handle->itf ? " itf" : "") + ")";
		case Dynamic: {
			std::string out = condy->name + " : " + condy->desc + " ";
			Constant bsm;
			bsm.kind = MethodHandle;
			bsm.handle = std::make_shared<Handle>(condy->bsm);
			out += bsm.toString() + " [";
			for (size_t k = 0; k < condy->args.size(); k++) {
				if (k) out += ", ";
				out += condy->args[k].toString();
			}
			return out + "]";
		}
		default: return "null";
	}
}

std::string Constant::textify() const {
	switch (kind) {
		case Int: return std::to_string(i);
		case Float: return javaFloat(static_cast<float>(d)) + "F";
		case Long: return std::to_string(i) + "L";
		case Double: return javaDouble(d) + "D";
		case Type: return toString() + ".class";
		case MethodType: return s + ".class";
		case String: {
			std::string out;
			appendQuoted(out, s);
			return out;
		}
		default: return toString();
	}
}

ClassModel parseClass(const uint8_t* data, size_t size, const ParseOptions& options) {
	Reader reader(data, size, options);
	ClassModel model = reader.accept();
	model.major = size >= 8 ? classMajor(data) : 0;
	return model;
}

} // namespace jsc
