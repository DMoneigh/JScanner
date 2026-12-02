// Human-readable bytecode, mirroring com.jscanner.scan.BytecodePrinter (ASM Textifier output).
#pragma once

#include <string>

#include "archive.h"

namespace jsc {

/** BytecodePrinter.describe as ClassView JSON. Throws ParseError for unparsable classes. */
std::string describeClass(const ClassEntry& entry);

/**
 * BytecodePrinter.method as MethodListing JSON. desc may be null or empty to use the first method with the name.
 * Returns false if there is no such method. Throws ParseError for unparsable classes.
 */
bool methodListing(const ClassEntry& entry, const std::string& name, const std::string* desc, int highlight, std::string& json);

/** BytecodePrinter.classText. Throws ParseError for unparsable classes. */
std::string classText(const ClassEntry& entry);

} // namespace jsc
