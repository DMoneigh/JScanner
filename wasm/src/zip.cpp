#include "zip.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <zlib.h>

namespace jsc {

namespace {

constexpr uint32_t LOCSIG = 0x04034b50;
constexpr uint32_t CENSIG = 0x02014b50;
[[maybe_unused]] constexpr uint32_t ENDSIG = 0x06054b50;
constexpr uint32_t EXTSIG = 0x08074b50;
constexpr uint32_t ZIP64_ENDSIG = 0x06064b50;
constexpr uint32_t ZIP64_LOCSIG = 0x07064b50;
constexpr size_t LOCHDR = 30;
constexpr size_t CENHDR = 46;
constexpr size_t ENDHDR = 22;
constexpr size_t ZIP64_LOCHDR = 20;
constexpr size_t ZIP64_ENDHDR = 56;
constexpr uint32_t ZIP64_MAGICVAL = 0xFFFFFFFF;
constexpr uint16_t ZIP64_MAGICCOUNT = 0xFFFF;
constexpr size_t INITIAL_CAPACITY = 64 * 1024;

[[noreturn]] void zerror(const std::string& message) {
	throw ParseError(message);
}

bool validUtf8(const uint8_t* p, size_t n) {
	size_t i = 0;
	while (i < n) {
		uint8_t b = p[i];
		if (b < 0x80) {
			i++;
			continue;
		}
		int length = b >= 0xF0 && b <= 0xF4 ? 4 : b >= 0xE0 && b < 0xF0 ? 3 : b >= 0xC2 && b < 0xE0 ? 2 : 0;
		if (length == 0 || i + length > n) return false;
		uint32_t cp = length == 2 ? b & 0x1F : length == 3 ? b & 0x0F : b & 0x07;
		for (int k = 1; k < length; k++) {
			if ((p[i + k] & 0xC0) != 0x80) return false;
			cp = cp << 6 | (p[i + k] & 0x3F);
		}
		if ((length == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (length == 4 && (cp < 0x10000 || cp > 0x10FFFF)))
			return false;
		i += length;
	}
	return true;
}

struct End {
	uint64_t cenlen = 0;
	uint64_t cenoff = 0;
	uint64_t centot = 0;
	uint64_t endpos = 0;
};

/** Finds the END header like ZipFile.Source.findEND. */
End findEnd(const uint8_t* data, size_t size) {
	if (size < ENDHDR) zerror("zip file is empty");
	size_t minHeader = size > ENDHDR + 0xFFFF ? size - (ENDHDR + 0xFFFF) : 0;
	for (size_t pos = size - ENDHDR + 1; pos-- > minHeader;) {
		const uint8_t* b = data + pos;
		if (b[0] != 'P' || b[1] != 'K' || b[2] != 5 || b[3] != 6) continue;
		End end;
		end.centot = le16(b, 10);
		end.cenlen = le32(b, 12);
		end.cenoff = le32(b, 16);
		end.endpos = pos;
		uint16_t comlen = le16(b, 20);
		if (end.endpos + ENDHDR + comlen != size) {
			// ENDSIG matched, but the comment length is wrong: check the CEN and LOC signatures instead.
			uint64_t cenpos = end.endpos - end.cenlen;
			uint64_t locpos = cenpos - end.cenoff;
			if (end.cenlen > end.endpos || cenpos < end.cenoff || cenpos + 4 > size || locpos + 4 > size
					|| le32(data, static_cast<size_t>(cenpos)) != CENSIG || le32(data, static_cast<size_t>(locpos)) != LOCSIG)
				continue;
		}
		if (end.cenlen == ZIP64_MAGICVAL || end.cenoff == ZIP64_MAGICVAL || end.centot == ZIP64_MAGICCOUNT) {
			if (end.endpos < ZIP64_LOCHDR || le32(data, static_cast<size_t>(end.endpos - ZIP64_LOCHDR)) != ZIP64_LOCSIG) return end;
			uint64_t end64pos = le64(data, static_cast<size_t>(end.endpos - ZIP64_LOCHDR + 8));
			if (end64pos > size || size - end64pos < ZIP64_ENDHDR || le32(data, static_cast<size_t>(end64pos)) != ZIP64_ENDSIG)
				return end;
			const uint8_t* e64 = data + end64pos;
			uint64_t cenlen64 = le64(e64, 40);
			uint64_t cenoff64 = le64(e64, 48);
			uint64_t centot64 = le64(e64, 32);
			if ((cenlen64 != end.cenlen && end.cenlen != ZIP64_MAGICVAL) || (cenoff64 != end.cenoff && end.cenoff != ZIP64_MAGICVAL)
					|| (centot64 != end.centot && end.centot != ZIP64_MAGICCOUNT))
				return end;
			end.cenlen = cenlen64;
			end.cenoff = cenoff64;
			end.centot = centot64;
			end.endpos = end64pos;
		}
		return end;
	}
	zerror("zip END header not found");
}

/** Applies the ZIP64 extended information extra field (0x0001) to the entry. */
void applyZip64(ZipEntry& entry, const uint8_t* extra, size_t length, bool sizeMagic, bool csizeMagic, bool offsetMagic) {
	size_t pos = 0;
	while (pos + 4 <= length) {
		uint16_t tag = le16(extra, pos);
		uint16_t size = le16(extra, pos + 2);
		pos += 4;
		if (pos + size > length) return;
		if (tag == 0x0001) {
			size_t off = pos;
			size_t end = pos + size;
			if (sizeMagic) {
				if (off + 8 > end) return;
				entry.size = le64(extra, off);
				off += 8;
			}
			if (csizeMagic) {
				if (off + 8 > end) return;
				entry.compressedSize = le64(extra, off);
				off += 8;
			}
			if (offsetMagic) {
				if (off + 8 > end) return;
				entry.offset = le64(extra, off);
			}
			return;
		}
		pos += size;
	}
}

/** Applies a LOC ZIP64 extra field like ZipEntry.setExtra0(extra, true, true): both sizes or nothing. */
void applyLocZip64(ZipEntry& entry, const uint8_t* extra, size_t length) {
	size_t off = 0;
	while (off + 4 < length) {
		uint16_t tag = le16(extra, off);
		uint16_t size = le16(extra, off + 2);
		off += 4;
		if (off + size > length) return;
		if (tag == 0x0001 && size >= 16) {
			entry.size = le64(extra, off);
			entry.compressedSize = le64(extra, off + 8);
		}
		off += size;
	}
}

/** Validates CEN extra fields like ZipFile.Source.checkExtraFields. */
void checkExtraFields(const uint8_t* h, size_t cenPos, const uint8_t* extra, size_t length) {
	uint64_t csize = le32(h, 20);
	uint64_t size = le32(h, 24);
	uint64_t locoff = le32(h, 42);
	uint16_t diskNo = le16(h, 34);
	size_t off = 0;
	while (off + 4 <= length) {
		uint16_t tag = le16(extra, off);
		size_t blockSize = le16(extra, off + 2);
		off += 4;
		if (off + blockSize > length) {
			char message[128];
			std::snprintf(message, sizeof(message), "Invalid CEN header (invalid extra data field size for tag: 0x%04x at %zu)", tag,
					cenPos);
			zerror(message);
		}
		if (tag == 0x0001) {
			if (blockSize == 0) {
				if (csize == ZIP64_MAGICVAL || size == ZIP64_MAGICVAL || locoff == ZIP64_MAGICVAL || diskNo == ZIP64_MAGICCOUNT)
					zerror("Invalid CEN header (invalid zip64 extra data field size)");
			} else {
				size_t expected = (csize == ZIP64_MAGICVAL ? 8 : 0) + (size == ZIP64_MAGICVAL ? 8 : 0) + (locoff == ZIP64_MAGICVAL ? 8 : 0)
						+ (diskNo == ZIP64_MAGICCOUNT ? 4 : 0);
				if (expected != blockSize) zerror("Invalid CEN header (invalid zip64 extra data field size)");
				size_t p = off;
				size_t left = blockSize;
				if (size == ZIP64_MAGICVAL) {
					if (left < 8) zerror("Invalid Zip64 extra block, missing size");
					if (static_cast<int64_t>(le64(extra, p)) < 0) zerror("Invalid zip64 extra block size value");
					p += 8;
					left -= 8;
				}
				if (csize == ZIP64_MAGICVAL) {
					if (left < 8) zerror("Invalid Zip64 extra block, missing compressed size");
					if (static_cast<int64_t>(le64(extra, p)) < 0) zerror("Invalid zip64 extra block compressed size value");
					p += 8;
					left -= 8;
				}
				if (locoff == ZIP64_MAGICVAL) {
					if (left < 8) zerror("Invalid Zip64 extra block, missing LOC offset value");
					if (static_cast<int64_t>(le64(extra, p)) < 0) zerror("Invalid zip64 extra block LOC OFFSET value");
				}
			}
		}
		off += blockSize;
	}
}

[[noreturn]] void eofError() {
	throw ParseError("EOFException");
}

} // namespace

bool isZip(const uint8_t* data, size_t size) {
	return size >= 4 && data[0] == 'P' && data[1] == 'K' && ((data[2] == 3 && data[3] == 4) || (data[2] == 5 && data[3] == 6));
}

int64_t zipPrefixLength(const uint8_t* tail, size_t tailSize, uint64_t length) {
	if (tailSize < 22) return -1;
	int64_t stop = std::max<int64_t>(0, static_cast<int64_t>(tailSize) - static_cast<int64_t>(ZIP_TAIL_BYTES));
	for (int64_t i = static_cast<int64_t>(tailSize) - 22; i >= stop; i--) {
		const uint8_t* b = tail + i;
		if (b[0] != 'P' || b[1] != 'K' || b[2] != 5 || b[3] != 6) continue;
		if (static_cast<uint64_t>(i) + 22 + le16(b, 20) > tailSize) continue;
		uint64_t directorySize = le32(b, 12);
		uint64_t directoryOffset = le32(b, 16);
		if (directorySize == 0xFFFFFFFF || directoryOffset == 0xFFFFFFFF) return -1;
		int64_t prefix = static_cast<int64_t>(length) - static_cast<int64_t>(tailSize) + i - static_cast<int64_t>(directorySize)
				- static_cast<int64_t>(directoryOffset);
		return prefix >= 0 ? prefix : -1;
	}
	return -1;
}

std::vector<ZipEntry> readCentralDirectory(const uint8_t* data, size_t size) {
	End end = findEnd(data, size);
	if (end.endpos == 0) return {};
	if (end.cenlen > end.endpos) zerror("invalid END header (bad central directory size)");
	uint64_t cenpos = end.endpos - end.cenlen;
	if (end.cenoff > cenpos) zerror("invalid END header (bad central directory offset)");
	uint64_t locpos = cenpos - end.cenoff;
	if (end.cenlen > 0x7FFFFFFFull - 2) zerror("invalid END header (central directory size too large)");
	if (end.centot > end.cenlen / CENHDR) zerror("invalid END header (total entries count too large)");
	if (cenpos + end.cenlen > size) zerror("read CEN tables failed");
	const uint8_t* cen = data + cenpos;
	size_t limit = static_cast<size_t>(end.cenlen);
	std::vector<ZipEntry> entries;
	entries.reserve(static_cast<size_t>(end.centot));
	size_t pos = 0;
	while (pos + CENHDR <= limit) {
		const uint8_t* h = cen + pos;
		if (le32(h, 0) != CENSIG) zerror("invalid CEN header (bad signature)");
		uint16_t method = le16(h, 10);
		uint16_t flags = le16(h, 8);
		if (flags & 1) zerror("invalid CEN header (encrypted entry)");
		if (method != 0 && method != 8) zerror("invalid CEN header (bad compression method: " + std::to_string(method) + ")");
		size_t nlen = le16(h, 28);
		size_t elen = le16(h, 30);
		size_t clen = le16(h, 32);
		size_t headerSize = CENHDR + nlen + clen + elen;
		if (headerSize > 0xFFFF || pos + headerSize > limit) zerror("invalid CEN header (bad header size)");
		if (elen > 0) {
			checkExtraFields(h, pos, h + CENHDR + nlen, elen);
		} else if (le32(h, 20) == ZIP64_MAGICVAL || le32(h, 24) == ZIP64_MAGICVAL || le32(h, 42) == ZIP64_MAGICVAL
				|| le16(h, 34) == ZIP64_MAGICCOUNT) {
			zerror("Invalid CEN header (invalid zip64 extra len size)");
		}
		if (!validUtf8(h + CENHDR, nlen) || (clen > 0 && !validUtf8(h + CENHDR + nlen + elen, clen)))
			zerror("invalid CEN header (bad entry name or comment)");
		ZipEntry entry;
		entry.name.assign(reinterpret_cast<const char*>(h + CENHDR), nlen);
		entry.flags = flags;
		entry.method = method;
		entry.crc = le32(h, 16);
		entry.compressedSize = le32(h, 20);
		entry.size = le32(h, 24);
		entry.offset = le32(h, 42);
		bool sizeMagic = entry.size == ZIP64_MAGICVAL;
		bool csizeMagic = entry.compressedSize == ZIP64_MAGICVAL;
		bool offsetMagic = entry.offset == ZIP64_MAGICVAL;
		if (sizeMagic || csizeMagic || offsetMagic) applyZip64(entry, h + CENHDR + nlen, elen, sizeMagic, csizeMagic, offsetMagic);
		entry.offset += locpos;
		entries.push_back(std::move(entry));
		pos += headerSize;
	}
	if (pos != limit) zerror("invalid CEN header (bad header size)");
	return entries;
}

Bytes EntryInput::readNBytes(size_t max) {
	Bytes out;
	while (out.size() < max) {
		size_t old = out.size();
		size_t chunk = std::min(max - old, std::max<size_t>(INITIAL_CAPACITY, old));
		out.resize(old + chunk);
		int64_t n = read(out.data() + old, chunk);
		if (n < 0) {
			out.resize(old);
			break;
		}
		out.resize(old + static_cast<size_t>(n));
	}
	return out;
}

Inflater::Inflater() {
	auto* zs = new z_stream{};
	if (inflateInit2(zs, -MAX_WBITS) != Z_OK) {
		delete zs;
		zerror("inflater initialization failed");
	}
	zs_ = zs;
}

Inflater::~Inflater() {
	auto* zs = static_cast<z_stream*>(zs_);
	inflateEnd(zs);
	delete zs;
}

void Inflater::reset(const uint8_t* input, size_t length) {
	auto* zs = static_cast<z_stream*>(zs_);
	inflateReset(zs);
	zs->next_in = nullptr;
	zs->avail_in = 0;
	input_ = input;
	length_ = length;
	fed_ = 0;
	read_ = 0;
	written_ = 0;
	finished_ = false;
	needDict_ = false;
}

void Inflater::addInput(const uint8_t* input, size_t length) {
	input_ = input;
	length_ = length;
	fed_ = 0;
}

bool Inflater::needsInput() const {
	return static_cast<z_stream*>(zs_)->avail_in == 0 && fed_ >= length_;
}

size_t Inflater::inflate(uint8_t* out, size_t room) {
	if (finished_ || needDict_ || room == 0) return 0;
	auto* zs = static_cast<z_stream*>(zs_);
	if (zs->avail_in == 0 && fed_ < length_) {
		size_t chunk = std::min<size_t>(length_ - fed_, 1u << 30);
		zs->next_in = const_cast<Bytef*>(input_ + fed_);
		zs->avail_in = static_cast<uInt>(chunk);
		fed_ += chunk;
	}
	zs->next_out = out;
	zs->avail_out = static_cast<uInt>(std::min<size_t>(room, 1u << 30));
	uInt availIn = zs->avail_in;
	uInt availOut = zs->avail_out;
	int status = ::inflate(zs, Z_PARTIAL_FLUSH);
	read_ += availIn - zs->avail_in;
	size_t produced = availOut - zs->avail_out;
	written_ += produced;
	switch (status) {
	case Z_STREAM_END:
		finished_ = true;
		break;
	case Z_NEED_DICT:
		needDict_ = true;
		break;
	case Z_DATA_ERROR:
		zerror(zs->msg ? zs->msg : "Invalid ZLIB data format");
	case Z_MEM_ERROR:
		zerror("out of memory");
	default:
		break;
	}
	return produced;
}

void ZipFileInput::init() {
	initialized_ = true;
	if (entry_.offset > size_ || size_ - entry_.offset < LOCHDR) zerror("ZipFile error reading zip file");
	const uint8_t* loc = data_ + entry_.offset;
	if (le32(loc, 0) != LOCSIG) zerror("ZipFile invalid LOC header (bad signature)");
	pos_ = entry_.offset + LOCHDR + le16(loc, 26) + le16(loc, 28);
	uint64_t available = pos_ <= size_ ? size_ - pos_ : 0;
	remaining_ = std::min(entry_.compressedSize, available);
	if (entry_.method == 8) inflater_.reset(data_ + std::min<uint64_t>(pos_, size_), static_cast<size_t>(remaining_));
}

int64_t ZipFileInput::read(uint8_t* buffer, size_t len) {
	if (!initialized_) init();
	if (entry_.method == 0) {
		if (remaining_ == 0) return -1;
		size_t n = static_cast<size_t>(std::min<uint64_t>(len, remaining_));
		std::memcpy(buffer, data_ + pos_, n);
		pos_ += n;
		remaining_ -= n;
		return static_cast<int64_t>(n);
	}
	while (true) {
		size_t n = inflater_.inflate(buffer, len);
		if (n > 0) return static_cast<int64_t>(n);
		if (inflater_.finished() || inflater_.needsDictionary()) return -1;
		if (inflater_.needsInput()) {
			// ZipFileInflaterInputStream feeds one dummy byte at the end of the data before giving up.
			if (eofFed_) zerror("Unexpected end of ZLIB input stream");
			eofFed_ = true;
			static const uint8_t zero = 0;
			inflater_.addInput(&zero, 1);
		}
	}
}

bool ZipStream::next(ZipEntry& entry) {
	if (hasCurrent_) {
		uint8_t scratch[512];
		while (read(scratch, sizeof(scratch)) != -1) {
		}
	}
	hasCurrent_ = false;
	if (pos_ + LOCHDR > size_ || le32(data_, pos_) != LOCSIG) return false;
	const uint8_t* h = data_ + pos_;
	ZipEntry e;
	e.flags = le16(h, 6);
	size_t nlen = le16(h, 26);
	size_t elen = le16(h, 28);
	if (pos_ + LOCHDR + nlen > size_) eofError();
	if (!validUtf8(h + LOCHDR, nlen)) zerror("invalid LOC header (bad entry name)");
	e.name.assign(reinterpret_cast<const char*>(h + LOCHDR), nlen);
	if (e.flags & 1) zerror("encrypted ZIP entry not supported");
	e.method = le16(h, 8);
	uint64_t csize = le32(h, 18);
	uint64_t size = le32(h, 22);
	if (e.flags & 8) {
		if (e.method != 8) zerror("only DEFLATED entries can have EXT descriptor");
	} else {
		e.crc = le32(h, 14);
		e.compressedSize = csize;
		e.size = size;
	}
	expect64_ = false;
	if (elen > 0) {
		if (pos_ + LOCHDR + nlen + elen > size_) eofError();
		const uint8_t* extra = h + LOCHDR + nlen;
		if (!(e.flags & 8) && (e.size == ZIP64_MAGICVAL || e.compressedSize == ZIP64_MAGICVAL)) applyLocZip64(e, extra, elen);
		if ((e.flags & 8) && (csize == ZIP64_MAGICVAL || size == ZIP64_MAGICVAL)) {
			for (size_t i = 0; i + 4 < elen;) {
				uint16_t id = le16(extra, i);
				size_t dsize = le16(extra, i + 2);
				if (i + 4 + dsize > elen) break;
				if (id == 0x0001) {
					expect64_ = true;
					break;
				}
				i += 4 + dsize;
			}
		}
	}
	e.offset = pos_ + LOCHDR + nlen + elen;
	pos_ = static_cast<size_t>(e.offset);
	dataStart_ = pos_;
	current_ = e;
	hasCurrent_ = true;
	remaining_ = e.method == 0 ? e.size : 0;
	crc_ = static_cast<uint32_t>(crc32(0L, Z_NULL, 0));
	if (e.method == 8) inflater_.reset(data_ + pos_, size_ - pos_);
	entry = e;
	return true;
}

int64_t ZipStream::read(uint8_t* buffer, size_t len) {
	if (!hasCurrent_) return -1;
	if (current_.method == 8) {
		while (true) {
			size_t n = inflater_.inflate(buffer, len);
			if (n > 0) {
				crc_ = static_cast<uint32_t>(crc32(crc_, buffer, static_cast<uInt>(n)));
				return static_cast<int64_t>(n);
			}
			if (inflater_.finished() || inflater_.needsDictionary()) {
				readEnd();
				hasCurrent_ = false;
				return -1;
			}
			if (inflater_.needsInput()) zerror("Unexpected end of ZLIB input stream");
		}
	}
	if (current_.method != 0) zerror("invalid compression method");
	if (remaining_ == 0) {
		hasCurrent_ = false;
		return -1;
	}
	size_t n = static_cast<size_t>(std::min<uint64_t>(len, remaining_));
	if (pos_ >= size_) zerror("unexpected EOF");
	n = std::min(n, size_ - pos_);
	crc_ = static_cast<uint32_t>(crc32(crc_, data_ + pos_, static_cast<uInt>(n)));
	std::memcpy(buffer, data_ + pos_, n);
	pos_ += n;
	remaining_ -= n;
	if (remaining_ == 0 && current_.crc != crc_)
		zerror("invalid entry CRC (expected 0x" + toHex(current_.crc) + " but got 0x" + toHex(crc_) + ")");
	return static_cast<int64_t>(n);
}

void ZipStream::readEnd() {
	pos_ = dataStart_ + static_cast<size_t>(inflater_.bytesRead());
	uint64_t written = inflater_.bytesWritten();
	uint64_t consumed = inflater_.bytesRead();
	if (current_.flags & 8) {
		if (written > ZIP64_MAGICVAL || consumed > ZIP64_MAGICVAL || expect64_) {
			if (pos_ + 24 > size_) eofError();
			uint32_t sig = le32(data_, pos_);
			if (sig != EXTSIG) {
				current_.crc = sig;
				current_.compressedSize = le64(data_, pos_ + 4);
				current_.size = le64(data_, pos_ + 12);
				pos_ += 20;
			} else {
				current_.crc = le32(data_, pos_ + 4);
				current_.compressedSize = le64(data_, pos_ + 8);
				current_.size = le64(data_, pos_ + 16);
				pos_ += 24;
			}
		} else {
			if (pos_ + 16 > size_) eofError();
			uint32_t sig = le32(data_, pos_);
			if (sig != EXTSIG) {
				current_.crc = sig;
				current_.compressedSize = le32(data_, pos_ + 4);
				current_.size = le32(data_, pos_ + 8);
				pos_ += 12;
			} else {
				current_.crc = le32(data_, pos_ + 4);
				current_.compressedSize = le32(data_, pos_ + 8);
				current_.size = le32(data_, pos_ + 12);
				pos_ += 16;
			}
		}
	}
	if (current_.size != written)
		zerror("invalid entry size (expected " + std::to_string(static_cast<int64_t>(current_.size)) + " but got " + std::to_string(written)
				+ " bytes)");
	if (current_.compressedSize != consumed)
		zerror("invalid entry compressed size (expected " + std::to_string(static_cast<int64_t>(current_.compressedSize)) + " but got "
				+ std::to_string(consumed) + " bytes)");
	if (current_.crc != crc_) zerror("invalid entry CRC (expected 0x" + toHex(current_.crc) + " but got 0x" + toHex(crc_) + ")");
}

} // namespace jsc