// SHA-256 (FIPS 180-4), used for the archive fingerprint shown in reports.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace jsc {

std::string sha256Hex(const uint8_t* data, size_t size);

} // namespace jsc
