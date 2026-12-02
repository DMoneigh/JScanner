// ZIP reading for jar/war/ear/zip archives, following java.util.zip.ZipFile (central directory)
// and java.util.zip.ZipInputStream (local headers, used to recover corrupt archives).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "util.h"

namespace jsc {

/** How many bytes from the end of a file must be read to find a ZIP end-of-central-directory record. */
constexpr size_t ZIP_TAIL_BYTES = 0xFFFF + 22;

struct ZipEntry {
	std::string name;
	uint16_t flags = 0;
	uint16_t method = 0;
	uint32_t crc = 0;
	uint64_t compressedSize = 0;
	uint64_t size = 0;
	/** Absolute offset of the local file header (central directory) or of the data (stream). */
	uint64_t offset = 0;

	bool isDirectory() const { return !name.empty() && name.back() == '/'; }
};

/** Checks whether the bytes start with a ZIP local file or empty archive header. */
bool isZip(const uint8_t* data, size_t size);

/** The number of bytes in front of the ZIP data (launch scripts, polyglots), or -1 if there is no ZIP directory. */
int64_t zipPrefixLength(const uint8_t* tail, size_t tailSize, uint64_t length);

/** Reads the central directory like java.util.zip.ZipFile. Throws ParseError if it is unusable. */
std::vector<ZipEntry> readCentralDirectory(const uint8_t* data, size_t size);

/** A byte source with InputStream.read semantics: read returns -1 at the end. */
class EntryInput {
public:
	virtual ~EntryInput() = default;

	/** Reads up to len bytes (len > 0). Returns -1 at the end of the entry. Throws ParseError on corrupt data. */
	virtual int64_t read(uint8_t* buffer, size_t len) = 0;

	/** Like InputStream.readNBytes: reads until max bytes were read or the end was reached. */
	Bytes readNBytes(size_t max);
};

/** Incremental raw-deflate decompressor with java.util.zip.Inflater semantics. */
class Inflater {
public:
	Inflater();
	~Inflater();
	Inflater(const Inflater&) = delete;
	Inflater& operator=(const Inflater&) = delete;

	void reset(const uint8_t* input, size_t length);
	void addInput(const uint8_t* input, size_t length);
	size_t inflate(uint8_t* out, size_t room);
	bool finished() const { return finished_; }
	bool needsDictionary() const { return needDict_; }
	bool needsInput() const;
	uint64_t bytesRead() const { return read_; }
	uint64_t bytesWritten() const { return written_; }

private:
	void* zs_;
	const uint8_t* input_ = nullptr;
	size_t length_ = 0;
	size_t fed_ = 0;
	uint64_t read_ = 0;
	uint64_t written_ = 0;
	bool finished_ = false;
	bool needDict_ = false;
};

/** Reads an entry found in the central directory like ZipFile.getInputStream (no CRC checks). */
class ZipFileInput : public EntryInput {
public:
	ZipFileInput(const uint8_t* data, size_t size, const ZipEntry& entry) : data_(data), size_(size), entry_(entry) {}
	int64_t read(uint8_t* buffer, size_t len) override;

private:
	void init();

	const uint8_t* data_;
	size_t size_;
	ZipEntry entry_;
	bool initialized_ = false;
	uint64_t pos_ = 0;
	uint64_t remaining_ = 0;
	bool eofFed_ = false;
	Inflater inflater_;
};

/** Walks local file headers like java.util.zip.ZipInputStream; read() reads the current entry. */
class ZipStream : public EntryInput {
public:
	ZipStream(const uint8_t* data, size_t size) : data_(data), size_(size) {}

	/** Advances to the next entry (closing the current one). Returns false at the end. Throws ParseError for corrupt data. */
	bool next(ZipEntry& entry);

	int64_t read(uint8_t* buffer, size_t len) override;

private:
	void readEnd();

	const uint8_t* data_;
	size_t size_;
	size_t pos_ = 0;
	bool hasCurrent_ = false;
	ZipEntry current_;
	size_t dataStart_ = 0;
	uint64_t remaining_ = 0;
	uint32_t crc_ = 0;
	bool expect64_ = false;
	Inflater inflater_;
};

} // namespace jsc