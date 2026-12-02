// Loads class files and archives (jar, war, ear, zip), including nested archives, mirroring
// com.jscanner.scan.ArchiveLoader.
#pragma once

#include <cstdint>
#include <string>

#include "archive.h"

namespace jsc {

struct LoadLimits {
	uint64_t maxBytes = 768ull * 1024 * 1024;
	int maxEntries = 250000;
	int maxDepth = 4;
};

/**
 * Loads an uploaded file like ArchiveLoader.load(Path, displayName, limits). The bytes must stay valid during the call;
 * the archive keeps copies of the class files only. Throws ParseError with the IOException message (the text
 * "EOFException" stands for an exception without a message). The id and loadedAt fields are left for the caller.
 */
LoadedArchive loadArchive(const uint8_t* data, size_t size, const std::string& displayName, const LoadLimits& limits = {});

} // namespace jsc
