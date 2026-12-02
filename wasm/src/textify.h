// Text helpers shared by the class file reader and the bytecode printer. They reproduce the output of
// Java's Float/Double.toString and of ASM's Printer/Textifier/TraceSignatureVisitor.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace jsc {

extern const char* const OPCODE_NAMES[202];

/** Java's Double.toString. */
std::string javaDouble(double value);

/** Java's Float.toString. */
std::string javaFloat(float value);

/** ASM's Printer.appendString: a quoted string with \\uXXXX escapes for non-ASCII characters. */
void appendQuoted(std::string& out, std::string_view text);

/** ASM's Type.getType(descriptor).getClassName() (e.g. "[Ljava/lang/String;" -> "java.lang.String[]"). Throws ParseError. */
std::string descriptorClassName(std::string_view descriptor);

/** Type.getArgumentTypes(descriptor), then getClassName() of each. Throws ParseError (JavaError for AssertionError). */
std::vector<std::string> argumentClassNames(std::string_view descriptor);

/** Type.getReturnType(descriptor).getClassName(). Throws ParseError for malformed descriptors. */
std::string returnClassName(std::string_view descriptor);

/** ASM's Type.getArgumentCount. Throws ParseError (StringIndexOutOfBoundsException) for malformed descriptors. */
int argumentCount(std::string_view descriptor);

/** Textifier's "// declaration: ..." text for a generic signature (without prefix and newline). */
std::string javaDeclaration(std::string_view name, std::string_view signature, int classAccess);

/** TraceSignatureVisitor(0).getDeclaration() after SignatureReader.acceptType (local variable signatures). */
std::string typeDeclaration(std::string_view signature);

/** ASM's TypePath.toString for the raw target_path bytes, or "null" when there is no path. */
std::string typePathString(const uint8_t* path, int length);

/** Textifier.appendTypeReference. */
std::string typeReferenceString(int typeRef);

} // namespace jsc
