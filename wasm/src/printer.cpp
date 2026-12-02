#include "printer.h"

#include <algorithm>
#include <unordered_map>

#include "classfile.h"
#include "json.h"
#include "textify.h"

namespace jsc {

namespace {

constexpr const char* TAB = "  ";
constexpr const char* TAB2 = "    ";
constexpr const char* TAB3 = "      ";
constexpr const char* LTAB = "   ";
constexpr const char* INVISIBLE = " // invisible\n";
constexpr size_t MAX_CLASS_TEXT = 4 * 1024 * 1024;

constexpr int ACC_PUBLIC = 0x0001;
constexpr int ACC_PRIVATE = 0x0002;
constexpr int ACC_PROTECTED = 0x0004;
constexpr int ACC_STATIC = 0x0008;
constexpr int ACC_FINAL = 0x0010;
constexpr int ACC_SYNCHRONIZED = 0x0020;
constexpr int ACC_VOLATILE = 0x0040;
constexpr int ACC_BRIDGE = 0x0040;
constexpr int ACC_TRANSIENT = 0x0080;
constexpr int ACC_NATIVE = 0x0100;
constexpr int ACC_INTERFACE = 0x0200;
constexpr int ACC_ABSTRACT = 0x0400;
constexpr int ACC_STRICT = 0x0800;
constexpr int ACC_SYNTHETIC = 0x1000;
constexpr int ACC_ANNOTATION = 0x2000;
constexpr int ACC_ENUM = 0x4000;
constexpr int ACC_MODULE = 0x8000;
constexpr int ACC_RECORD = 0x10000;

const char* const NEWARRAY_TYPES[] = {"", "", "", "", "T_BOOLEAN", "T_CHAR", "T_FLOAT", "T_DOUBLE", "T_BYTE", "T_SHORT", "T_INT", "T_LONG"};

/** Textifier's per-method label names, assigned in order of first mention. */
class LabelNames {
public:
	std::string operator()(int offset) {
		auto [it, added] = names_.emplace(offset, static_cast<int>(names_.size()));
		(void) added;
		return "L" + std::to_string(it->second);
	}

	/** The length of the Textifier's string builder after the previous instruction. */
	size_t builderLength = 0;

private:
	std::unordered_map<int, int> names_;
};

std::string join(const std::vector<std::string>& parts, const char* separator) {
	std::string out;
	for (size_t i = 0; i < parts.size(); i++) {
		if (i) out += separator;
		out += parts[i];
	}
	return out;
}

std::string classAccess(int access) {
	std::vector<std::string> parts;
	if (access & ACC_PUBLIC) parts.push_back("public");
	if (access & ACC_FINAL) parts.push_back("final");
	if ((access & ACC_ABSTRACT) && !(access & ACC_INTERFACE)) parts.push_back("abstract");
	if (access & ACC_SYNTHETIC) parts.push_back("synthetic");
	if (access & ACC_ANNOTATION) parts.push_back("@interface");
	else if (access & ACC_INTERFACE) parts.push_back("interface");
	else if (access & ACC_ENUM) parts.push_back("enum");
	else if (access & ACC_MODULE) parts.push_back("module");
	else if (access & ACC_RECORD) parts.push_back("record");
	else parts.push_back("class");
	return join(parts, " ");
}

std::string memberAccess(int access, bool method) {
	std::vector<std::string> parts;
	if (access & ACC_PUBLIC) parts.push_back("public");
	if (access & ACC_PRIVATE) parts.push_back("private");
	if (access & ACC_PROTECTED) parts.push_back("protected");
	if (access & ACC_STATIC) parts.push_back("static");
	if (access & ACC_FINAL) parts.push_back("final");
	if (method) {
		if (access & ACC_SYNCHRONIZED) parts.push_back("synchronized");
		if (access & ACC_NATIVE) parts.push_back("native");
		if (access & ACC_ABSTRACT) parts.push_back("abstract");
		if (access & ACC_STRICT) parts.push_back("strictfp");
		if (access & ACC_BRIDGE) parts.push_back("/* bridge */");
	} else {
		if (access & ACC_VOLATILE) parts.push_back("volatile");
		if (access & ACC_TRANSIENT) parts.push_back("transient");
	}
	if (access & ACC_SYNTHETIC) parts.push_back("/* synthetic */");
	return join(parts, " ");
}

/** BytecodePrinter.typeName: Type.getClassName without "java.lang." for classes of that package. */
std::string shortClassName(const std::string& name) {
	if (startsWith(name, "java.lang.") && name.find('.', 10) == std::string::npos) return name.substr(10);
	return name;
}

std::string typeName(const std::string& descriptor) {
	return shortClassName(descriptorClassName(descriptor));
}

std::string simpleName(const std::string& internal) {
	size_t slash = internal.rfind('/');
	std::string name = slash == std::string::npos ? internal : internal.substr(slash + 1);
	size_t dollar = name.rfind('$');
	return dollar == std::string::npos ? name : name.substr(dollar + 1);
}

std::string signature(const std::string& owner, const Method& method) {
	std::string out;
	std::string access = memberAccess(method.access, true);
	if (!access.empty()) out += access + " ";
	std::string name = method.name;
	// Like BytecodePrinter.signature: text appended before a malformed descriptor throws is kept, and only
	// RuntimeExceptions are caught (Type.getClassName's AssertionError is not).
	try {
		if (name == "<init>") name = simpleName(owner);
		else if (name != "<clinit>") out += shortClassName(returnClassName(method.desc)) + " ";
		std::vector<std::string> arguments = argumentClassNames(method.desc);
		std::string list = "(";
		for (size_t i = 0; i < arguments.size(); i++) {
			if (i) list += ", ";
			list += shortClassName(arguments[i]);
		}
		list += ")";
		out += name;
		if (name != "<clinit>") out += list;
		return out;
	} catch (const JavaError&) {
		throw;
	} catch (const ParseError&) {
		return out + name + method.desc;
	}
}

int firstLine(const Method& method) {
	for (const Node& node : method.nodes)
		if (node.kind == NodeKind::Line) return node.value;
	return -1;
}

bool isJavaWhitespace(uint32_t c) {
	if (c == ' ' || (c >= 9 && c <= 13) || (c >= 0x1C && c <= 0x1F)) return true;
	return c == 0x1680 || (c >= 0x2000 && c <= 0x2006) || (c >= 0x2008 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x205F
			|| c == 0x3000;
}

/** Removes trailing whitespace like BytecodePrinter.flatten (Character.isWhitespace). */
std::string trimTrailing(const std::string& text) {
	size_t end = text.size();
	while (end > 0) {
		size_t start = end - 1;
		while (start > 0 && (static_cast<uint8_t>(text[start]) & 0xC0) == 0x80) start--;
		size_t i = start;
		uint32_t c = nextCodePoint(text, i);
		if (!isJavaWhitespace(c)) break;
		end = start;
	}
	return text.substr(0, end);
}

std::string typeDescriptor(const Constant& type) {
	return !type.s.empty() && type.s[0] == '[' ? type.s : "L" + type.s + ";";
}

void appendHandle(std::string& out, const Handle& handle, const std::string& afterComment) {
	out += "// handle kind 0x" + toHex(static_cast<uint32_t>(handle.tag)) + " : ";
	bool methodHandle = false;
	switch (handle.tag) {
		case 1: out += "GETFIELD"; break;
		case 2: out += "GETSTATIC"; break;
		case 3: out += "PUTFIELD"; break;
		case 4: out += "PUTSTATIC"; break;
		case 9: out += "INVOKEINTERFACE"; methodHandle = true; break;
		case 7: out += "INVOKESPECIAL"; methodHandle = true; break;
		case 6: out += "INVOKESTATIC"; methodHandle = true; break;
		case 5: out += "INVOKEVIRTUAL"; methodHandle = true; break;
		case 8: out += "NEWINVOKESPECIAL"; methodHandle = true; break;
		default: throw ParseError("java.lang.IllegalArgumentException");
	}
	out += "\n";
	out += afterComment;
	out += handle.owner + "." + handle.name;
	if (!methodHandle) out += "(";
	out += handle.desc;
	if (!methodHandle) out += ")";
	if (handle.itf) out += " itf";
}

/** Textifier.appendConstant. */
void appendConstant(std::string& out, const Constant& value) {
	out += value.textify();
}

constexpr size_t CONSTANT_DYNAMIC_STOP_LENGTH = 16384;

bool appendConstantDynamic(std::string& out, size_t start, const ConstantDynamic& condy, const std::string& indent, size_t stopLength);

/** Textifier.appendBoostrapMethodArgs. Lengths are relative to start (the Textifier's string builder). */
bool appendBootstrapArguments(std::string& out, size_t start, const std::vector<Constant>& arguments, const std::string& indent,
		size_t stopLength) {
	out += "// arguments:";
	if (arguments.empty()) {
		out += " none";
		return true;
	}
	for (size_t i = 0; i < arguments.size(); i++) {
		const Constant& argument = arguments[i];
		if (i != 0) out += ", ";
		out += "\n" + indent;
		switch (argument.kind) {
			case Constant::MethodType: out += argument.s; break;
			case Constant::Type: out += descriptorClassName(typeDescriptor(argument)) + ".class"; break;
			case Constant::MethodHandle: appendHandle(out, *argument.handle, indent); break;
			case Constant::Dynamic:
				out += "// constant dynamic: \n" + indent;
				if (!appendConstantDynamic(out, start, *argument.condy, indent, stopLength)) return false;
				break;
			default: appendConstant(out, argument); break;
		}
	}
	return true;
}

bool appendConstantDynamic(std::string& out, size_t start, const ConstantDynamic& condy, const std::string& indent, size_t stopLength) {
	if (out.size() - start >= stopLength) return false;
	out += condy.name + " : " + condy.desc + " [\n" + indent + TAB;
	appendHandle(out, condy.bsm, indent + TAB);
	out += "\n" + indent + TAB;
	if (!appendBootstrapArguments(out, start, condy.args, indent + TAB, stopLength)) return false;
	out += "\n" + indent + "]";
	return true;
}

void appendTypeAnnotation(std::string& out, const char* prefix, const TypeAnnotation& annotation) {
	out += prefix;
	out += annotation.desc + "(" + annotation.values + ") : " + typeReferenceString(annotation.typeRef) + ", " + annotation.path;
}

/** The Textifier output of one tree node (label, line number or instruction with its annotations). */
void appendNode(std::string& out, const Node& node, LabelNames& labels) {
	size_t start = out.size();
	if (node.kind == NodeKind::Label) {
		out += std::string(LTAB) + labels(node.label) + "\n";
		labels.builderLength = out.size() - start;
		return;
	}
	if (node.kind == NodeKind::Line) {
		out += std::string(TAB2) + "LINENUMBER " + std::to_string(node.value) + " " + labels(node.label) + "\n";
		labels.builderLength = out.size() - start;
		return;
	}
	const char* opcode = node.opcode >= 0 && node.opcode < 202 ? OPCODE_NAMES[node.opcode] : "";
	out += TAB2;
	switch (node.kind) {
		case NodeKind::Insn:
			out += opcode;
			break;
		case NodeKind::Int:
			out += std::string(opcode) + " ";
			if (node.opcode == 188) {
				if (node.value < 0 || node.value >= 12) outOfBounds(node.value, 12);
				out += NEWARRAY_TYPES[node.value];
			} else {
				out += std::to_string(node.value);
			}
			break;
		case NodeKind::Var:
			out += std::string(opcode) + " " + std::to_string(node.value);
			break;
		case NodeKind::TypeInsn:
			out += std::string(opcode) + " " + node.owner;
			break;
		case NodeKind::Field:
			out += std::string(opcode) + " " + node.owner + "." + node.name + " : " + node.desc;
			break;
		case NodeKind::Method:
			out += std::string(opcode) + " " + node.owner + "." + node.name + " " + node.desc;
			if (node.itf) out += " (itf)";
			break;
		case NodeKind::Indy: {
			size_t stopLength = labels.builderLength + CONSTANT_DYNAMIC_STOP_LENGTH;
			out += "INVOKEDYNAMIC " + node.name + node.desc + " [\n" + TAB3;
			appendHandle(out, node.bsm, TAB3);
			out += "\n";
			out += TAB3;
			if (!appendBootstrapArguments(out, start, node.args, TAB3, stopLength)) out += "...";
			out += "\n" + std::string(TAB2) + "]";
			break;
		}
		case NodeKind::Jump:
			out += std::string(opcode) + " " + labels(node.label);
			break;
		case NodeKind::Ldc:
			if (node.cst.kind == Constant::Dynamic) {
				out += "LDC ";
				if (!appendConstantDynamic(out, start, *node.cst.condy, TAB2, out.size() - start + CONSTANT_DYNAMIC_STOP_LENGTH)) out += "...";
			} else if (node.cst.kind == Constant::MethodHandle) {
				appendHandle(out, *node.cst.handle, std::string(TAB2) + "LDC ");
			} else {
				out += "LDC ";
				appendConstant(out, node.cst);
			}
			break;
		case NodeKind::Iinc:
			out += "IINC " + std::to_string(node.value) + " " + std::to_string(node.value2);
			break;
		case NodeKind::TableSwitch:
			out += "TABLESWITCH\n";
			for (size_t i = 0; i < node.labels.size(); i++) {
				int32_t key = static_cast<int32_t>(static_cast<uint32_t>(node.value) + static_cast<uint32_t>(i));
				out += std::string(TAB3) + std::to_string(key) + ": " + labels(node.labels[i]) + "\n";
			}
			out += std::string(TAB3) + "default: " + labels(node.label);
			break;
		case NodeKind::LookupSwitch:
			out += "LOOKUPSWITCH\n";
			for (size_t i = 0; i < node.labels.size(); i++)
				out += std::string(TAB3) + std::to_string(node.keys[i]) + ": " + labels(node.labels[i]) + "\n";
			out += std::string(TAB3) + "default: " + labels(node.label);
			break;
		case NodeKind::MultiANewArray:
			out += "MULTIANEWARRAY " + node.owner + " " + std::to_string(node.value);
			break;
		default:
			break;
	}
	out += "\n";
	labels.builderLength = out.size() - start;
	for (int pass = 0; pass < 2; pass++) {
		for (const TypeAnnotation& annotation : node.annotations) {
			if (annotation.visible != (pass == 0)) continue;
			appendTypeAnnotation(out, "  @", annotation);
			out += annotation.visible ? "\n" : INVISIBLE;
		}
	}
}

void appendLocalVariable(std::string& out, const LocalVariable& local, LabelNames& labels) {
	out += std::string(TAB2) + "LOCALVARIABLE " + local.name + " " + local.desc + " " + labels(local.start) + " ";
	out += labels(local.end) + " " + std::to_string(local.index) + "\n";
	if (local.signature) {
		out += std::string(TAB2) + "// signature " + *local.signature + "\n";
		out += std::string(TAB2) + "// declaration: " + javaDeclaration(local.name, *local.signature, 0) + "\n";
	}
}

void appendMaxs(std::string& out, const Method& method) {
	out += std::string(TAB2) + "MAXSTACK = " + std::to_string(method.maxStack) + "\n";
	out += std::string(TAB2) + "MAXLOCALS = " + std::to_string(method.maxLocals) + "\n";
}

void appendTryCatchBlock(std::string& out, const TryCatchBlock& block, LabelNames& labels) {
	out += std::string(TAB2) + "TRYCATCHBLOCK " + labels(block.start) + " ";
	out += labels(block.end) + " ";
	out += labels(block.handler) + " " + (block.type ? *block.type : std::string("null")) + "\n";
}

void appendTryCatchAnnotation(std::string& out, const TypeAnnotation& annotation) {
	appendTypeAnnotation(out, "    TRYCATCHBLOCK @", annotation);
	out += annotation.visible ? "\n" : INVISIBLE;
}

/** The code of a method in ClassReader visiting order (TraceClassVisitor). */
void appendCodeText(std::string& out, const Method& method) {
	LabelNames labels;
	for (const TryCatchBlock& block : method.tryCatchBlocks)
		appendTryCatchBlock(out, block, labels);
	for (const TryCatchAnnotation& annotation : method.tryCatchAnnotations)
		appendTryCatchAnnotation(out, annotation.annotation);
	for (const Node& node : method.nodes)
		appendNode(out, node, labels);
	for (const LocalVariable& local : method.localVariables)
		appendLocalVariable(out, local, labels);
	for (const LocalVariableAnnotation& local : method.localVariableAnnotations) {
		appendTypeAnnotation(out, "    LOCALVARIABLE @", local.annotation);
		for (size_t i = 0; i < local.start.size(); i++) {
			out += " [ " + labels(local.start[i]) + " - ";
			out += labels(local.end[i]) + " - " + std::to_string(local.index[i]) + " ]";
		}
		out += local.annotation.visible ? "\n" : INVISIBLE;
	}
	for (const std::string& attribute : method.codeAttributes)
		out += std::string(TAB) + "ATTRIBUTE " + attribute + " : unknown\n";
	appendMaxs(out, method);
}

ClassModel readNode(const ClassEntry& entry, bool annotationValues) {
	ParseOptions options;
	options.code = true;
	options.annotationValues = annotationValues;
	return parseClass(entry.bytes.data(), entry.bytes.size(), options);
}

void writeOptional(JsonWriter& json, const char* name, const std::optional<std::string>& value) {
	if (value) json.field(name, *value);
}

} // namespace

std::string describeClass(const ClassEntry& entry) {
	ClassModel node = readNode(entry, false);
	JsonWriter json;
	json.beginObject();
	json.field("path", entry.path);
	json.field("name", node.name);
	json.field("javaVersion", javaVersion(entry.major));
	json.field("access", classAccess(node.access));
	writeOptional(json, "superName", node.superName);
	json.stringArray("interfaces", node.interfaces);
	writeOptional(json, "sourceFile", node.sourceFile);
	json.key("fields").beginArray();
	for (const Field& field : node.fields) {
		std::string type = typeName(field.desc);
		json.beginObject();
		json.field("name", field.name);
		json.field("desc", field.desc);
		json.field("access", memberAccess(field.access, false));
		json.field("signature", type + " " + field.name);
		json.field("instructions", 0);
		json.field("line", -1);
		json.endObject();
	}
	json.endArray();
	json.key("methods").beginArray();
	for (const Method& method : node.methods) {
		json.beginObject();
		json.field("name", method.name);
		json.field("desc", method.desc);
		json.field("access", memberAccess(method.access, true));
		json.field("signature", signature(node.name, method));
		json.field("instructions", static_cast<int64_t>(method.nodes.size()));
		json.field("line", firstLine(method));
		json.endObject();
	}
	json.endArray();
	json.endObject();
	return std::move(json.str());
}

bool methodListing(const ClassEntry& entry, const std::string& name, const std::string* desc, int highlight, std::string& result) {
	ClassModel node = readNode(entry, true);
	const Method* method = nullptr;
	for (const Method& candidate : node.methods) {
		if (candidate.name == name && (desc == nullptr || desc->empty() || candidate.desc == *desc)) {
			method = &candidate;
			break;
		}
	}
	if (!method) return false;

	LabelNames labels;
	std::vector<std::pair<int, std::string>> lines;
	for (size_t index = 0; index < method->nodes.size(); index++) {
		std::string text;
		appendNode(text, method->nodes[index], labels);
		text = trimTrailing(text);
		if (!text.empty()) lines.emplace_back(static_cast<int>(index), std::move(text));
	}
	std::string trailer;
	for (size_t i = 0; i < method->tryCatchBlocks.size(); i++) {
		appendTryCatchBlock(trailer, method->tryCatchBlocks[i], labels);
		for (int pass = 0; pass < 2; pass++)
			for (const TryCatchAnnotation& annotation : method->tryCatchAnnotations)
				if (annotation.block == static_cast<int>(i) && annotation.annotation.visible == (pass == 0))
					appendTryCatchAnnotation(trailer, annotation.annotation);
	}
	for (const LocalVariable& local : method->localVariables)
		appendLocalVariable(trailer, local, labels);
	if ((method->access & (ACC_ABSTRACT | ACC_NATIVE)) == 0) appendMaxs(trailer, *method);
	trailer = trimTrailing(trailer);
	if (!trailer.empty()) {
		lines.emplace_back(-1, "");
		size_t start = 0;
		while (true) {
			size_t newline = trailer.find('\n', start);
			lines.emplace_back(-1, trailer.substr(start, newline == std::string::npos ? std::string::npos : newline - start));
			if (newline == std::string::npos) break;
			start = newline + 1;
		}
	}
	if (lines.empty()) lines.emplace_back(-1, "// no code (abstract or native method)");

	JsonWriter json;
	json.beginObject();
	json.field("className", node.name);
	json.field("name", method->name);
	json.field("desc", method->desc);
	json.field("header", signature(node.name, *method));
	json.key("lines").beginArray();
	for (const auto& [insn, text] : lines) {
		json.beginObject();
		json.field("insn", insn);
		json.field("text", text);
		json.endObject();
	}
	json.endArray();
	json.field("highlight", highlight);
	json.endObject();
	result = std::move(json.str());
	return true;
}

std::string classText(const ClassEntry& entry) {
	ParseOptions options;
	options.code = true;
	options.text = true;
	ClassModel model = parseClass(entry.bytes.data(), entry.bytes.size(), options);
	std::string out = std::move(model.text);
	for (const Field& field : model.fields)
		out += field.text;
	for (const Method& method : model.methods) {
		out += method.text;
		if (method.hasCode) appendCodeText(out, method);
	}
	out += "}\n";
	// Fast path: UTF-8 bytes >= UTF-16 units, so short output never needs the exact count.
	if (out.size() > MAX_CLASS_TEXT && javaLength(out) > MAX_CLASS_TEXT) out = javaPrefix(out, MAX_CLASS_TEXT) + "\n// output truncated\n";
	return out;
}

} // namespace jsc
