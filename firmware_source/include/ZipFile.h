#pragma once
#include <vector>
#include <string>
#include <functional>
#include <memory>
class ByteSource;
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz_custom.h"

class ZipFile
{
private:
  std::string m_filename;
  // The archive, opened here rather than by miniz, which on Windows opens files by its own
  // wide-character path, past the simulator's card mapping; closed with the reader.
  FILE *m_file = nullptr;
  mz_zip_archive m_zip_archive = {};

public:
  ZipFile(const char *filename);
  ~ZipFile();
  ZipFile(const ZipFile &) = delete;              // it owns its file
  ZipFile &operator=(const ZipFile &) = delete;
  // read a file from the zip file allocating the required memory for the data
  uint8_t *read_file_to_memory(const char *filename, size_t *size = nullptr);
  bool read_file_to_file(const char *filename, const char *dest);
  std::vector<std::string> get_file_list();
  // Whether the zip file holds a file of this name.
  bool has_file(const char *filename);
  // Find a file's CRC-32 and uncompressed size, from the zip directory.
  bool file_info(const char *filename, uint32_t &crc, size_t &size);
  // Decompress a file in pieces, handing write each piece and its offset in the file.
  // This returns false when the file is not found or write returns false.
  bool extract_to(const char *filename, const std::function<bool(size_t, const uint8_t *, size_t)> &write);
  // A file of the zip, inflated in pieces as it is read (ByteSource); null if it is not found.
  std::unique_ptr<ByteSource> open_stream(const char *filename);
  // Return the uncompressed sizes of files in the zip file, with 0 for any not found.
  std::vector<size_t> file_sizes(const std::vector<std::string> &filenames);
};