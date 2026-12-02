#include "textify.h"

#include <cstdlib>

#include <charconv>
#include <cmath>
#include <cstring>
#include <memory>
#include <iterator>
#include <type_traits>

#include "util.h"

namespace jsc {

const char* const OPCODE_NAMES[202] = {
	"NOP", "ACONST_NULL", "ICONST_M1", "ICONST_0", "ICONST_1", "ICONST_2", "ICONST_3", "ICONST_4", "ICONST_5", "LCONST_0",
	"LCONST_1", "FCONST_0", "FCONST_1", "FCONST_2", "DCONST_0", "DCONST_1", "BIPUSH", "SIPUSH", "LDC", "LDC_W", "LDC2_W",
	"ILOAD", "LLOAD", "FLOAD", "DLOAD", "ALOAD", "ILOAD_0", "ILOAD_1", "ILOAD_2", "ILOAD_3", "LLOAD_0", "LLOAD_1", "LLOAD_2",
	"LLOAD_3", "FLOAD_0", "FLOAD_1", "FLOAD_2", "FLOAD_3", "DLOAD_0", "DLOAD_1", "DLOAD_2", "DLOAD_3", "ALOAD_0", "ALOAD_1",
	"ALOAD_2", "ALOAD_3", "IALOAD", "LALOAD", "FALOAD", "DALOAD", "AALOAD", "BALOAD", "CALOAD", "SALOAD", "ISTORE", "LSTORE",
	"FSTORE", "DSTORE", "ASTORE", "ISTORE_0", "ISTORE_1", "ISTORE_2", "ISTORE_3", "LSTORE_0", "LSTORE_1", "LSTORE_2",
	"LSTORE_3", "FSTORE_0", "FSTORE_1", "FSTORE_2", "FSTORE_3", "DSTORE_0", "DSTORE_1", "DSTORE_2", "DSTORE_3", "ASTORE_0",
	"ASTORE_1", "ASTORE_2", "ASTORE_3", "IASTORE", "LASTORE", "FASTORE", "DASTORE", "AASTORE", "BASTORE", "CASTORE",
	"SASTORE", "POP", "POP2", "DUP", "DUP_X1", "DUP_X2", "DUP2", "DUP2_X1", "DUP2_X2", "SWAP", "IADD", "LADD", "FADD", "DADD",
	"ISUB", "LSUB", "FSUB", "DSUB", "IMUL", "LMUL", "FMUL", "DMUL", "IDIV", "LDIV", "FDIV", "DDIV", "IREM", "LREM", "FREM",
	"DREM", "INEG", "LNEG", "FNEG", "DNEG", "ISHL", "LSHL", "ISHR", "LSHR", "IUSHR", "LUSHR", "IAND", "LAND", "IOR", "LOR",
	"IXOR", "LXOR", "IINC", "I2L", "I2F", "I2D", "L2I", "L2F", "L2D", "F2I", "F2L", "F2D", "D2I", "D2L", "D2F", "I2B", "I2C",
	"I2S", "LCMP", "FCMPL", "FCMPG", "DCMPL", "DCMPG", "IFEQ", "IFNE", "IFLT", "IFGE", "IFGT", "IFLE", "IF_ICMPEQ",
	"IF_ICMPNE", "IF_ICMPLT", "IF_ICMPGE", "IF_ICMPGT", "IF_ICMPLE", "IF_ACMPEQ", "IF_ACMPNE", "GOTO", "JSR", "RET",
	"TABLESWITCH", "LOOKUPSWITCH", "IRETURN", "LRETURN", "FRETURN", "DRETURN", "ARETURN", "RETURN", "GETSTATIC",
	"PUTSTATIC", "GETFIELD", "PUTFIELD", "INVOKEVIRTUAL", "INVOKESPECIAL", "INVOKESTATIC", "INVOKEINTERFACE",
	"INVOKEDYNAMIC", "NEW", "NEWARRAY", "ANEWARRAY", "ARRAYLENGTH", "ATHROW", "CHECKCAST", "INSTANCEOF", "MONITORENTER",
	"MONITOREXIT", "WIDE", "MULTIANEWARRAY", "IFNULL", "IFNONNULL", "GOTO_W", "JSR_W",
};

namespace {

#include "case_table.inc"

bool isCased(uint32_t c) {
	size_t low = 0, high = std::size(CASED_RANGES);
	while (low < high) {
		size_t middle = (low + high) / 2;
		if (static_cast<uint32_t>(CASED_RANGES[middle][1]) < c) low = middle + 1;
		else high = middle;
	}
	return low < std::size(CASED_RANGES) && static_cast<uint32_t>(CASED_RANGES[low][0]) <= c;
}

} // namespace

uint32_t lowerCodePoint(uint32_t c) {
	if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
	size_t low = 0, high = std::size(LOWER_CASE_RANGES);
	while (low < high) {
		size_t middle = (low + high) / 2;
		if (static_cast<uint32_t>(LOWER_CASE_RANGES[middle][1]) < c) low = middle + 1;
		else high = middle;
	}
	if (low == std::size(LOWER_CASE_RANGES)) return c;
	const int32_t* range = LOWER_CASE_RANGES[low];
	if (c < static_cast<uint32_t>(range[0]) || (c - range[0]) % range[3] != 0) return c;
	return static_cast<uint32_t>(static_cast<int32_t>(c) + range[2]);
}

std::string javaLower(std::string_view s) {
	std::string out;
	out.reserve(s.size());
	uint32_t previous = 0;
	for (size_t i = 0; i < s.size();) {
		auto b = static_cast<uint8_t>(s[i]);
		if (b < 0x80) {
			out += static_cast<char>(b >= 'A' && b <= 'Z' ? b + 32 : b);
			previous = b;
			i++;
			continue;
		}
		if (isLoneSurrogate(s, i)) {
			out.append(s.substr(i, 3));
			previous = loneSurrogate(s, i);
			i += 3;
			continue;
		}
		uint32_t c = nextCodePoint(s, i);
		if (c == 0x130) {
			out += "i\xCC\x87"; // U+0069 U+0307, as String.toLowerCase does outside tr/az locales
		} else if (c == 0x3A3) {
			// ConditionalSpecialCasing's FINAL_SIGMA (approximated with the neighbouring code points).
			size_t next = i;
			bool followedByCased = next < s.size() && isCased(nextCodePoint(s, next));
			appendUtf8(out, isCased(previous) && !followedByCased ? 0x3C2 : 0x3C3);
		} else {
			appendUtf8(out, lowerCodePoint(c));
		}
		previous = c;
	}
	return out;
}

namespace {

/** Formats shortest round-trip digits like Java's Double/Float.toString. */
std::string javaDecimal(const char* text, size_t length) {
	// text is std::to_chars scientific output, e.g. "-1.2345e+04".
	std::string_view s(text, length);
	bool negative = !s.empty() && s[0] == '-';
	if (negative) s.remove_prefix(1);
	size_t e = s.find('e');
	std::string digits;
	for (char c : s.substr(0, e))
		if (c != '.') digits += c;
	int exponent = std::atoi(std::string(s.substr(e + 1)).c_str());
	while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
	std::string out = negative ? "-" : "";
	if (exponent >= -3 && exponent < 7) {
		if (exponent >= 0) {
			std::string integer = digits.substr(0, std::min<size_t>(digits.size(), exponent + 1));
			while (static_cast<int>(integer.size()) < exponent + 1) integer += '0';
			std::string fraction = digits.size() > static_cast<size_t>(exponent + 1) ? digits.substr(exponent + 1) : "0";
			out += integer + "." + fraction;
		} else {
			out += "0." + std::string(-exponent - 1, '0') + digits;
		}
	} else {
		out += digits.substr(0, 1) + "." + (digits.size() > 1 ? digits.substr(1) : "0") + "E" + std::to_string(exponent);
	}
	return out;
}

template <typename T>
std::string javaFloating(T value) {
	if (std::isnan(value)) return "NaN";
	if (std::isinf(value)) return value > 0 ? "Infinity" : "-Infinity";
	if (value == 0) return std::signbit(value) ? "-0.0" : "0.0";
	char buffer[64];
	auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::scientific);
	std::string_view shortest(buffer, static_cast<size_t>(result.ptr - buffer));
	if (shortest.find('.') == std::string_view::npos) {
		// A single significant digit: Java picks the closest decimal of length 1 or 2 (e.g. 4.9E-324, not 5.0E-324).
		char two[64];
		auto twoResult = std::to_chars(two, two + sizeof(two) - 1, value, std::chars_format::scientific, 1);
		*twoResult.ptr = '\0';
		T parsed = std::is_same_v<T, float> ? static_cast<T>(std::strtof(two, nullptr)) : static_cast<T>(std::strtod(two, nullptr));
		if (parsed == value) return javaDecimal(two, static_cast<size_t>(twoResult.ptr - two));
	}
	return javaDecimal(buffer, static_cast<size_t>(result.ptr - buffer));
}

[[noreturn]] void malformed(std::string_view what) {
	throw ParseError(what.empty() ? std::string("java.lang.IllegalArgumentException") : "java.lang.IllegalArgumentException: " + std::string(what));
}

[[noreturn]] void stringIndexOutOfBounds(int64_t index, int64_t length) {
	throw ParseError("java.lang.StringIndexOutOfBoundsException: Index " + std::to_string(index) + " out of bounds for length "
			+ std::to_string(length));
}

[[noreturn]] void stringRangeOutOfBounds(int64_t begin, int64_t end, int64_t length) {
	throw ParseError("java.lang.StringIndexOutOfBoundsException: Range [" + std::to_string(begin) + ", " + std::to_string(end)
			+ ") out of bounds for length " + std::to_string(length));
}

/** The Java (UTF-16) index of a byte offset in s; offsets past the end count one unit per byte. */
int64_t javaIndex(std::string_view s, size_t i) {
	size_t end = std::min(i, s.size());
	return static_cast<int64_t>(utf16Length(s.substr(0, end)) + (i - end));
}

/** String.charAt for a byte offset (errors report UTF-16 indexes like Java). */
char at(std::string_view s, size_t i) {
	if (i >= s.size()) stringIndexOutOfBounds(javaIndex(s, i), static_cast<int64_t>(utf16Length(s)));
	return s[i];
}

/** A Java String as UTF-16 units, for index-exact ports of ASM's Type. Lone surrogates come back as WTF-8. */
class JavaString {
public:
	explicit JavaString(std::string_view s) : text_(s) {
		for (size_t i = 0; i < s.size();) {
			auto b = static_cast<uint8_t>(s[i]);
			int width = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
			if (i + width > s.size()) width = 1;
			uint32_t c = width == 1 ? b : width == 2 ? b & 0x1F : width == 3 ? b & 0x0F : b & 0x07;
			for (int k = 1; k < width; k++) c = c << 6 | (static_cast<uint8_t>(s[i + k]) & 0x3F);
			if (c >= 0x10000) {
				units_ += static_cast<char16_t>(0xD800 + ((c - 0x10000) >> 10));
				units_ += static_cast<char16_t>(0xDC00 + ((c - 0x10000) & 0x3FF));
			} else {
				units_ += static_cast<char16_t>(c);
			}
			i += width;
		}
	}

	int64_t length() const { return static_cast<int64_t>(units_.size()); }
	const std::string& text() const { return text_; }

	char16_t charAt(int64_t i) const {
		if (i < 0 || i >= length()) stringIndexOutOfBounds(i, length());
		return units_[static_cast<size_t>(i)];
	}

	int64_t indexOf(char16_t c, int64_t from) const {
		size_t i = units_.find(c, static_cast<size_t>(std::max<int64_t>(from, 0)));
		return i == std::u16string::npos ? -1 : static_cast<int64_t>(i);
	}

	std::string substring(int64_t begin, int64_t end) const {
		if (begin < 0 || begin > end || end > length()) stringRangeOutOfBounds(begin, end, length());
		std::string out;
		for (auto i = static_cast<size_t>(begin); i < static_cast<size_t>(end); i++) {
			char16_t unit = units_[i];
			if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < static_cast<size_t>(end) && units_[i + 1] >= 0xDC00 && units_[i + 1] <= 0xDFFF) {
				appendUtf8(out, 0x10000 + ((unit - 0xD800) << 10) + (units_[i + 1] - 0xDC00));
				i++;
			} else {
				appendUnit(out, unit);
			}
		}
		return out;
	}

private:
	std::string text_;
	std::u16string units_;
};

/** ASM's TraceSignatureVisitor. */
class TraceSignature {
public:
	explicit TraceSignature(int access) : isInterface_((access & 0x0200) != 0), declaration_(&own_) {}
	explicit TraceSignature(std::string* target) : declaration_(target) {}

	std::string& declaration() { return *declaration_; }
	std::unique_ptr<std::string> returnType;
	std::unique_ptr<std::string> exceptions;

	void visitFormalTypeParameter(std::string_view name) {
		declaration().append(formalTypeParameterVisited_ ? ", " : "<").append(name);
		formalTypeParameterVisited_ = true;
		interfaceBoundVisited_ = false;
	}

	TraceSignature* visitClassBound() {
		separator_ = " extends ";
		return this;
	}

	TraceSignature* visitInterfaceBound() {
		separator_ = interfaceBoundVisited_ ? ", " : " extends ";
		interfaceBoundVisited_ = true;
		return this;
	}

	TraceSignature* visitSuperclass() {
		endFormals();
		separator_ = " extends ";
		return this;
	}

	TraceSignature* visitInterface() {
		if (interfaceVisited_) {
			separator_ = ", ";
		} else {
			separator_ = isInterface_ ? " extends " : " implements ";
			interfaceVisited_ = true;
		}
		return this;
	}

	TraceSignature* visitParameterType() {
		endFormals();
		if (parameterTypeVisited_) {
			declaration().append(", ");
		} else {
			declaration().append("(");
			parameterTypeVisited_ = true;
		}
		return this;
	}

	TraceSignature* visitReturnType() {
		endFormals();
		if (parameterTypeVisited_) parameterTypeVisited_ = false;
		else declaration().append("(");
		declaration().append(")");
		returnType = std::make_unique<std::string>();
		children_.push_back(std::make_unique<TraceSignature>(returnType.get()));
		return children_.back().get();
	}

	TraceSignature* visitExceptionType() {
		if (!exceptions) exceptions = std::make_unique<std::string>();
		else exceptions->append(", ");
		children_.push_back(std::make_unique<TraceSignature>(exceptions.get()));
		return children_.back().get();
	}

	void visitBaseType(char descriptor) {
		const char* name = nullptr;
		switch (descriptor) {
			case 'Z': name = "boolean"; break;
			case 'B': name = "byte"; break;
			case 'C': name = "char"; break;
			case 'S': name = "short"; break;
			case 'I': name = "int"; break;
			case 'J': name = "long"; break;
			case 'F': name = "float"; break;
			case 'D': name = "double"; break;
			case 'V': name = "void"; break;
			default: malformed("");
		}
		declaration().append(name);
		endType();
	}

	void visitTypeVariable(std::string_view name) {
		declaration().append(separator_).append(name);
		separator_.clear();
		endType();
	}

	TraceSignature* visitArrayType() {
		pendingTasks_.push_back(Task::EndArrayType);
		return this;
	}

	void visitClassType(std::string_view name) {
		if (name == "java/lang/Object") {
			// Only printed as a type argument or method parameter (ASM 9.11's TraceSignatureVisitor).
			bool needObjectClass = (!pendingTasks_.empty() && pendingTasks_.back() == Task::EndNonEmptyTypeArguments) || parameterTypeVisited_;
			if (needObjectClass) declaration().append(separator_).append(dottedName(name));
		} else {
			declaration().append(separator_).append(dottedName(name));
		}
		separator_.clear();
		pendingTasks_.push_back(Task::EndEmptyTypeArguments);
	}

	void visitInnerClassType(std::string_view name) {
		endTypeArguments();
		declaration().append(".");
		declaration().append(separator_).append(dottedName(name));
		pendingTasks_.push_back(Task::EndEmptyTypeArguments);
		separator_.clear();
	}

	void visitTypeArgument() {
		startTypeArgument();
		declaration().append("?");
	}

	TraceSignature* visitTypeArgument(char tag) {
		startTypeArgument();
		if (tag == '+') declaration().append("? extends ");
		else if (tag == '-') declaration().append("? super ");
		return this;
	}

	void visitEnd() {
		endTypeArguments();
		endType();
	}

private:
	enum class Task { EndArrayType, EndEmptyTypeArguments, EndNonEmptyTypeArguments };

	Task& lastTask() {
		if (pendingTasks_.empty()) throw ParseError("java.lang.IndexOutOfBoundsException: Index -1 out of bounds for length 0");
		return pendingTasks_.back();
	}

	void startTypeArgument() {
		Task& last = lastTask();
		if (last == Task::EndEmptyTypeArguments) {
			last = Task::EndNonEmptyTypeArguments;
			declaration().append("<");
		} else {
			declaration().append(", ");
		}
	}

	void endFormals() {
		if (formalTypeParameterVisited_) {
			declaration().append(">");
			formalTypeParameterVisited_ = false;
		}
	}

	void endTypeArguments() {
		Task last = lastTask();
		pendingTasks_.pop_back();
		if (last == Task::EndNonEmptyTypeArguments) declaration().append(">");
	}

	void endType() {
		while (!pendingTasks_.empty() && pendingTasks_.back() == Task::EndArrayType) {
			declaration().append("[]");
			pendingTasks_.pop_back();
		}
	}

	bool isInterface_ = false;
	std::string own_;
	std::string* declaration_;
	bool formalTypeParameterVisited_ = false;
	bool interfaceBoundVisited_ = false;
	bool parameterTypeVisited_ = false;
	bool interfaceVisited_ = false;
	std::vector<Task> pendingTasks_;
	std::string separator_;
	std::vector<std::unique_ptr<TraceSignature>> children_;
};

size_t indexOf(std::string_view s, char c, size_t from) {
	size_t i = s.find(c, from);
	return i;
}

std::string_view substring(std::string_view s, size_t begin, size_t end) {
	if (end == std::string_view::npos || begin > end || end > s.size())
		stringRangeOutOfBounds(javaIndex(s, begin), end == std::string_view::npos ? -1 : javaIndex(s, end),
				static_cast<int64_t>(utf16Length(s)));
	return s.substr(begin, end - begin);
}

constexpr int MAX_SIGNATURE_DEPTH = 256;

/** ASM's SignatureReader.parseType. */
size_t parseType(std::string_view signature, size_t startOffset, TraceSignature* visitor, int depthLimit = MAX_SIGNATURE_DEPTH) {
	if (depthLimit == 0) throw ParseError("org.objectweb.asm.LimitExceededException: Too many nested type arguments");
	size_t offset = startOffset;
	while (true) {
		char currentChar = at(signature, offset++);
		switch (currentChar) {
			case 'Z': case 'C': case 'B': case 'S': case 'I': case 'F': case 'J': case 'D': case 'V':
				visitor->visitBaseType(currentChar);
				return offset;
			case '[':
				visitor = visitor->visitArrayType();
				break;
			case 'T': {
				size_t endOffset = indexOf(signature, ';', offset);
				visitor->visitTypeVariable(substring(signature, offset, endOffset));
				return endOffset + 1;
			}
			case 'L': {
				size_t start = offset;
				bool visited = false;
				bool inner = false;
				while (true) {
					currentChar = at(signature, offset++);
					if (currentChar == '.' || currentChar == ';') {
						if (!visited) {
							std::string_view name = substring(signature, start, offset - 1);
							if (inner) visitor->visitInnerClassType(name);
							else visitor->visitClassType(name);
						}
						if (currentChar == ';') {
							visitor->visitEnd();
							break;
						}
						start = offset;
						visited = false;
						inner = true;
					} else if (currentChar == '<') {
						std::string_view name = substring(signature, start, offset - 1);
						if (inner) visitor->visitInnerClassType(name);
						else visitor->visitClassType(name);
						visited = true;
						while ((currentChar = at(signature, offset)) != '>') {
							switch (currentChar) {
								case '*':
									++offset;
									visitor->visitTypeArgument();
									break;
								case '+':
								case '-':
									offset = parseType(signature, offset + 1, visitor->visitTypeArgument(currentChar), depthLimit - 1);
									break;
								default:
									offset = parseType(signature, offset, visitor->visitTypeArgument('='), depthLimit - 1);
									break;
							}
						}
					}
				}
				return offset;
			}
			default:
				malformed("");
		}
	}
}

/** ASM's SignatureReader.accept. */
void acceptSignature(std::string_view signature, TraceSignature& visitor) {
	size_t length = signature.size();
	size_t offset;
	char currentChar;
	if (at(signature, 0) == '<') {
		offset = 2;
		do {
			size_t classBoundStartOffset = indexOf(signature, ':', offset);
			visitor.visitFormalTypeParameter(substring(signature, offset - 1, classBoundStartOffset));
			offset = classBoundStartOffset + 1;
			currentChar = at(signature, offset);
			if (currentChar == 'L' || currentChar == '[' || currentChar == 'T')
				offset = parseType(signature, offset, visitor.visitClassBound());
			while ((currentChar = at(signature, offset++)) == ':')
				offset = parseType(signature, offset, visitor.visitInterfaceBound());
		} while (currentChar != '>');
	} else {
		offset = 0;
	}
	if (at(signature, offset) == '(') {
		offset++;
		while (at(signature, offset) != ')')
			offset = parseType(signature, offset, visitor.visitParameterType());
		offset = parseType(signature, offset + 1, visitor.visitReturnType());
		while (offset < length)
			offset = parseType(signature, offset + 1, visitor.visitExceptionType());
	} else {
		offset = parseType(signature, offset, visitor.visitSuperclass());
		while (offset < length)
			offset = parseType(signature, offset, visitor.visitInterface());
	}
}

/** ASM's Type (sort and value range within its descriptor buffer). */
struct JavaType {
	enum Sort { Void, Boolean, Char, Byte, Short, Int, Float, Long, Double, Array, Object, Method, Internal };
	Sort sort;
	int64_t begin = 0;
	int64_t end = 0;
};

/** Type.getTypeInternal. */
JavaType typeInternal(const JavaString& buffer, int64_t begin, int64_t end) {
	switch (buffer.charAt(begin)) {
		case 'V': return {JavaType::Void};
		case 'Z': return {JavaType::Boolean};
		case 'C': return {JavaType::Char};
		case 'B': return {JavaType::Byte};
		case 'S': return {JavaType::Short};
		case 'I': return {JavaType::Int};
		case 'F': return {JavaType::Float};
		case 'J': return {JavaType::Long};
		case 'D': return {JavaType::Double};
		case '[': return {JavaType::Array, begin, end};
		case 'L': return {JavaType::Object, begin + 1, end - 1};
		case '(': return {JavaType::Method, begin, end};
		default: malformed("Invalid descriptor: " + buffer.text());
	}
}

/** Type.getClassName. */
std::string className(const JavaString& buffer, const JavaType& type) {
	switch (type.sort) {
		case JavaType::Void: return "void";
		case JavaType::Boolean: return "boolean";
		case JavaType::Char: return "char";
		case JavaType::Byte: return "byte";
		case JavaType::Short: return "short";
		case JavaType::Int: return "int";
		case JavaType::Float: return "float";
		case JavaType::Long: return "long";
		case JavaType::Double: return "double";
		case JavaType::Array: {
			int64_t dimensions = 1;
			while (buffer.charAt(type.begin + dimensions) == '[') dimensions++;
			std::string name = className(buffer, typeInternal(buffer, type.begin + dimensions, type.end));
			for (int64_t i = 0; i < dimensions; i++) name += "[]";
			return name;
		}
		case JavaType::Object:
		case JavaType::Internal: return dottedName(buffer.substring(type.begin, type.end));
		default: throw JavaError("java.lang.AssertionError");
	}
}

/** The offset after the argument type starting at offset (the loop body of Type.getArgumentCount and friends). */
int64_t skipArgument(const JavaString& descriptor, int64_t offset) {
	while (descriptor.charAt(offset) == '[') offset++;
	if (descriptor.charAt(offset++) == 'L') offset = std::max(offset, descriptor.indexOf(';', offset) + 1);
	return offset;
}

/** Type.getArgumentTypes. */
std::vector<JavaType> argumentTypes(const JavaString& descriptor) {
	int64_t offset = 1;
	while (descriptor.charAt(offset) != ')') offset = skipArgument(descriptor, offset); // getArgumentCount
	std::vector<JavaType> types;
	offset = 1;
	while (descriptor.charAt(offset) != ')') {
		int64_t start = offset;
		offset = skipArgument(descriptor, offset);
		if (descriptor.charAt(start) == '(') malformed("Invalid descriptor: " + descriptor.text());
		types.push_back(typeInternal(descriptor, start, offset));
	}
	return types;
}

} // namespace

std::string javaDouble(double value) {
	return javaFloating(value);
}

std::string javaFloat(float value) {
	return javaFloating(value);
}

void appendQuoted(std::string& out, std::string_view text) {
	static const char* hex = "0123456789abcdef";
	out += '"';
	auto escape = [&](uint32_t unit) {
		out += "\\u";
		std::string digits;
		for (int shift = 12; shift >= 0; shift -= 4)
			digits += hex[(unit >> shift) & 15];
		out += digits;
	};
	for (size_t i = 0; i < text.size();) {
		auto b = static_cast<uint8_t>(text[i]);
		if (b < 0x80) {
			i++;
			if (b == '\n') out += "\\n";
			else if (b == '\r') out += "\\r";
			else if (b == '\\') out += "\\\\";
			else if (b == '"') out += "\\\"";
			else if (b < 0x20 || b == 0x7f) {
				if (b < 0x20) escape(b);
				else out += static_cast<char>(b);
			} else out += static_cast<char>(b);
			continue;
		}
		if (isLoneSurrogate(text, i)) {
			escape(loneSurrogate(text, i));
			i += 3;
			continue;
		}
		uint32_t cp = nextCodePoint(text, i);
		if (cp >= 0x10000) {
			cp -= 0x10000;
			escape(0xD800 + (cp >> 10));
			escape(0xDC00 + (cp & 0x3FF));
		} else {
			escape(cp);
		}
	}
	out += '"';
}

std::string descriptorClassName(std::string_view descriptor) {
	JavaString buffer(descriptor);
	return className(buffer, typeInternal(buffer, 0, buffer.length()));
}

std::vector<std::string> argumentClassNames(std::string_view descriptor) {
	JavaString buffer(descriptor);
	std::vector<std::string> names;
	for (const JavaType& type : argumentTypes(buffer)) names.push_back(className(buffer, type));
	return names;
}

std::string returnClassName(std::string_view descriptor) {
	JavaString buffer(descriptor);
	int64_t offset = 1;
	while (buffer.charAt(offset) != ')') offset = skipArgument(buffer, offset);
	if (buffer.charAt(offset + 1) == '(') malformed("Invalid descriptor: " + buffer.text());
	return className(buffer, typeInternal(buffer, offset + 1, buffer.length()));
}

int argumentCount(std::string_view descriptor) {
	JavaString buffer(descriptor);
	int count = 0;
	int64_t offset = 1;
	while (buffer.charAt(offset) != ')') {
		offset = skipArgument(buffer, offset);
		count++;
	}
	return count;
}

std::string javaDeclaration(std::string_view name, std::string_view signature, int classAccess) {
	TraceSignature visitor(classAccess);
	acceptSignature(signature, visitor);
	std::string out;
	if (visitor.returnType) out += *visitor.returnType + " ";
	out += name;
	out += visitor.declaration();
	if (visitor.exceptions) out += " throws " + *visitor.exceptions;
	return out;
}

std::string typeDeclaration(std::string_view signature) {
	TraceSignature visitor(0);
	parseType(signature, 0, &visitor);
	return visitor.declaration();
}

std::string typePathString(const uint8_t* path, int length) {
	if (length == 0 || path == nullptr) return "null";
	std::string out;
	for (int i = 0; i < length; i++) {
		int kind = path[i * 2];
		int argument = path[i * 2 + 1];
		switch (kind) {
			case 0: out += '['; break;
			case 1: out += '.'; break;
			case 2: out += '*'; break;
			case 3: out += std::to_string(argument) + ";"; break;
			default: throw ParseError("java.lang.AssertionError");
		}
	}
	return out;
}

std::string typeReferenceString(int typeRef) {
	int sort = static_cast<uint32_t>(typeRef) >> 24;
	int typeParameter = (typeRef & 0x00FF0000) >> 16;
	int bound = (typeRef & 0x0000FF00) >> 8;
	int exceptionIndex = (typeRef & 0x00FFFF00) >> 8;
	int argument = typeRef & 0xFF;
	switch (sort) {
		case 0x00: return "CLASS_TYPE_PARAMETER " + std::to_string(typeParameter);
		case 0x01: return "METHOD_TYPE_PARAMETER " + std::to_string(typeParameter);
		case 0x10: return "CLASS_EXTENDS " + std::to_string(static_cast<int16_t>((typeRef & 0x00FFFF00) >> 8));
		case 0x11: return "CLASS_TYPE_PARAMETER_BOUND " + std::to_string(typeParameter) + ", " + std::to_string(bound);
		case 0x12: return "METHOD_TYPE_PARAMETER_BOUND " + std::to_string(typeParameter) + ", " + std::to_string(bound);
		case 0x13: return "FIELD";
		case 0x14: return "METHOD_RETURN";
		case 0x15: return "METHOD_RECEIVER";
		case 0x16: return "METHOD_FORMAL_PARAMETER " + std::to_string(typeParameter);
		case 0x17: return "THROWS " + std::to_string(exceptionIndex);
		case 0x40: return "LOCAL_VARIABLE";
		case 0x41: return "RESOURCE_VARIABLE";
		case 0x42: return "EXCEPTION_PARAMETER " + std::to_string(exceptionIndex);
		case 0x43: return "INSTANCEOF";
		case 0x44: return "NEW";
		case 0x45: return "CONSTRUCTOR_REFERENCE";
		case 0x46: return "METHOD_REFERENCE";
		case 0x47: return "CAST " + std::to_string(argument);
		case 0x48: return "CONSTRUCTOR_INVOCATION_TYPE_ARGUMENT " + std::to_string(argument);
		case 0x49: return "METHOD_INVOCATION_TYPE_ARGUMENT " + std::to_string(argument);
		case 0x4A: return "CONSTRUCTOR_REFERENCE_TYPE_ARGUMENT " + std::to_string(argument);
		case 0x4B: return "METHOD_REFERENCE_TYPE_ARGUMENT " + std::to_string(argument);
		default: malformed("");
	}
}

} // namespace jsc
