// Java class file reader. It follows ObjectWeb ASM's ClassReader closely (including its lenient, structural
// constant pool access) so that instruction lists, indexes and disassembly match the Java implementation.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "util.h"

namespace jsc {

/** The newest class file major version understood by the bundled ASM release (Java 28). */
constexpr int MAX_SUPPORTED_MAJOR = 72;

bool isClassFile(const uint8_t* data, size_t size);
int classMajor(const uint8_t* data);

struct Handle {
	int tag = 0;
	std::string owner;
	std::string name;
	std::string desc;
	bool itf = false;
};

struct ConstantDynamic;

struct Constant {
	enum Kind { None, Int, Float, Long, Double, String, Type, MethodType, MethodHandle, Dynamic } kind = None;
	int64_t i = 0;
	double d = 0;
	std::string s; // String value, Type internal name, MethodType descriptor
	std::shared_ptr<const Handle> handle;
	std::shared_ptr<const ConstantDynamic> condy;

	/** Java's toString() of the corresponding ASM object. */
	std::string toString() const;

	/** Textifier.appendConstant (numbers with type suffixes, quoted strings, types as descriptor + ".class"). */
	std::string textify() const;
};

struct ConstantDynamic {
	std::string name;
	std::string desc;
	Handle bsm;
	std::vector<Constant> args;
};

struct TypeAnnotation {
	int typeRef = 0;
	std::string path;   // TypePath.toString()
	std::string desc;
	std::string values; // rendered element values (only with ParseOptions::text)
	bool visible = true;
};

enum class NodeKind : uint8_t {
	Label, Line, Insn, Int, Var, TypeInsn, Field, Method, Indy, Jump, Ldc, Iinc, TableSwitch, LookupSwitch, MultiANewArray
};

/** An ASM tree node (AbstractInsnNode). Labels are identified by their bytecode offset. */
struct Node {
	NodeKind kind = NodeKind::Insn;
	int opcode = -1;
	int label = -1;  // Label, Line: the label; Jump: target; switches: default
	int value = 0;   // Line: line; Int: operand; Var/Iinc: variable; MultiANewArray: dimensions; TableSwitch: min
	int value2 = 0;  // Iinc: increment; TableSwitch: max
	std::string owner; // Type/Field/Method owner, TypeInsn and MultiANewArray descriptor
	std::string name;
	std::string desc;
	bool itf = false;
	Constant cst;                 // Ldc
	Handle bsm;                   // Indy
	std::vector<Constant> args;   // Indy
	std::vector<int> keys;        // LookupSwitch
	std::vector<int> labels;      // switches
	std::vector<TypeAnnotation> annotations;
};

struct TryCatchBlock {
	int start = 0;
	int end = 0;
	int handler = 0;
	std::optional<std::string> type;
};

struct TryCatchAnnotation {
	int block = 0;
	TypeAnnotation annotation;
};

struct LocalVariable {
	std::string name;
	std::string desc;
	std::optional<std::string> signature;
	int start = 0;
	int end = 0;
	int index = 0;
};

struct LocalVariableAnnotation {
	TypeAnnotation annotation;
	std::vector<int> start;
	std::vector<int> end;
	std::vector<int> index;
};

struct Method {
	int access = 0;
	std::string name;
	std::string desc;
	std::optional<std::string> signature;
	std::vector<std::string> exceptions;
	bool hasCode = false;
	int maxStack = 0;
	int maxLocals = 0;
	std::vector<Node> nodes;
	std::vector<TryCatchBlock> tryCatchBlocks;
	std::vector<TryCatchAnnotation> tryCatchAnnotations; // in reading order
	std::vector<LocalVariable> localVariables;
	bool hasLocalVariables = false;
	std::vector<LocalVariableAnnotation> localVariableAnnotations;
	std::vector<std::string> codeAttributes; // non-standard Code attributes, in visiting order
	std::string text;                        // Textifier output before the code (only with ParseOptions::text)
};

struct Field {
	int access = 0;
	std::string name;
	std::string desc;
	std::optional<std::string> signature;
	std::string text; // Textifier output (only with ParseOptions::text)
};

struct ParseOptions {
	/** Read method bodies (false = ClassReader.SKIP_CODE | SKIP_DEBUG with null member visitors). */
	bool code = true;
	/** Render the Textifier text for the class, fields and method headers. */
	bool text = false;
	/** Render the element values of code type annotations (for method listings) without class text. */
	bool annotationValues = false;
};

struct ClassModel {
	int major = 0;
	int32_t version = 0;
	int rawAccess = 0;  // access_flags as stored in the class file
	int access = 0;     // with ASM's pseudo flags (deprecated, synthetic, record)
	std::string name;
	std::optional<std::string> superName;
	std::vector<std::string> interfaces;
	std::optional<std::string> signature;
	std::optional<std::string> sourceFile;
	std::vector<Field> fields;
	std::vector<Method> methods;
	std::string text; // Textifier output before the fields (only with ParseOptions::text)
};

/** Parses a class file. Class files newer than ASM supports are read as the newest supported version. Throws ParseError. */
ClassModel parseClass(const uint8_t* data, size_t size, const ParseOptions& options);

} // namespace jsc
