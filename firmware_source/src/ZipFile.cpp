#include <new>
#include "byteSource.h"
#include "board.h"
#include "frame.h"
#include "allocation.h"
#include "profile.h"

#include <esp_log.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "ZipFile.h"
#include "inflater.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "ZIP"

// Return a name with its percent escapes decoded ("%20" becomes a space).
static std::string decoded(const char *name)
{
  std::string out;
  for (const char *p = name; *p; p++)
  {
    if (p[0] == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2]))
    {
      char hex[3] = {p[1], p[2], 0};
      out += (char)strtol(hex, nullptr, 16);
      p += 2;
    }
    else
      out += *p;
  }
  return out;
}

// Find a file in the archive by its name, or else by its name with percent escapes
// decoded on both sides. Some books refer to "a%20b.jpg" stored as "a b.jpg". Others
// store "a %26 b.htm", which their manifest's decoded name, "a & b.htm", must find.
static bool locate(mz_zip_archive &zip, const char *filename, mz_uint32 &index)
{
  if (mz_zip_reader_locate_file_v2(&zip, filename, nullptr, 0, &index)) return true;
  std::string wanted = decoded(filename);
  // The name read into the heap: this is called deep in a chapter's layout, where the X3's
  // main task has little stack to spare.
  std::string name(512, '\0');
  for (mz_uint32 i = 0; i < mz_zip_reader_get_num_files(&zip); i++)
  {
    mz_zip_reader_get_filename(&zip, i, &name[0], name.size());
    if (decoded(name.c_str()) == wanted)
    {
      index = i;
      return true;
    }
  }
  return false;
}


// miniz's allocations: its large ones (an inflate window, the extraction's state and tables,
// a read buffer) from the frame while it is lent (FrameLoan), the rest from the heap, through
// the firmware's allocator, so the caches give way to them.
static void *zipAlloc(void *, size_t items, size_t size)
{
  size_t bytes = items * size;
  // The inflate window's pieces, from the frame while it is lent (not from the pools').
  if (bytes >= INFLATER_PIECE)
    if (void *lent = FrameLoan::take(bytes)) return lent;
  return memoryAllocate(bytes);
}

// A file that cannot be read for want of memory is not a file that is not there: the
// shortage is thrown, to its recovery, so nothing is laid out without it (Dead Trees Give No
// Shelter's first page, measured with its style sheet and drawn without it, as inflating
// the sheet ran short in between).
static void shortage(const mz_zip_archive &archive)
{
  if (archive.m_last_error == MZ_ZIP_ALLOC_FAILED) throw std::bad_alloc();
}

static void zipFree(void *, void *address)
{
  if (!FrameLoan::give(address)) memoryFree(address);
}

static void *zipRealloc(void *, void *address, size_t items, size_t size)
{
  // miniz grows only the archive's own arrays, made as it opens, before any loan; a block of
  // the loan, whose size is not known here, is refused, which miniz takes as out of memory.
  if (FrameLoan::holds(address)) return nullptr;
  return memoryReallocate(address, items * size);
}

ZipFile::ZipFile(const char *filename)
{
  m_filename = filename;
    memset(&m_zip_archive, 0, sizeof(m_zip_archive));
    m_zip_archive.m_pAlloc = zipAlloc;
    m_zip_archive.m_pFree = zipFree;
    m_zip_archive.m_pRealloc = zipRealloc;
   // vTaskDelay(5);
//ESP_LOGE(TAG, "OPENING A NEW ZIP FILE");
    m_file = fopen(m_filename.c_str(), "rb");
    // Without PSRAM, the central directory is read from the card an entry at a time, as
    // files are looked up, rather than kept whole while the book is open.
    bool status = m_file && mz_zip_reader_init_cfile(&m_zip_archive, m_file, 0, BOARD_PSRAM ? 0 : MZ_ZIP_FLAG_DIRECTORY_ON_DEMAND);
    if (!status)
    {
      ESP_LOGE(TAG, "cannot read %s as a zip: %s", m_filename.c_str(),
               m_file ? mz_zip_get_error_string(m_zip_archive.m_last_error) : "cannot open it");
    }

}

ZipFile::~ZipFile()
{
  mz_zip_reader_end(&m_zip_archive);
  if (m_file) fclose(m_file);
  //ESP_LOGE(TAG, "CLOSING A NEW ZIP FILE");
  //vTaskDelay(5);
}

// read a file from the zip file allocating the required memory for the data
#ifdef DIPTYX_PROFILE
int64_t profileUs[PROFILE_COUNT];
int64_t profileSelfUs[PROFILE_COUNT];
uint32_t profileCalls[PROFILE_COUNT];
int64_t *profileInner;
int profileCurrent = -1;
const char *const profileNames[PROFILE_COUNT] = {"card", "zip", "font reads", "glyphs", "text", "styles",
                                                 "pictures", "picture sizes", "visits", "measuring", "hyphens",
                                                 "lines", "chapter reads", "parse", "engravings", "shaping", "bidi"};

// Each component's own time (less the spans within it) and calls since the last report, in
// microseconds, with the time since then: "PHASE: wall US; NAME US/CALLS ...".
void profileReport(const char *phase)
{
  static int64_t lastSelf[PROFILE_COUNT], lastWall;
  static uint32_t lastCalls[PROFILE_COUNT];
  int64_t now = esp_timer_get_time();
  char line[700];
  int length = snprintf(line, sizeof line, "%s: wall %lld;", phase, (long long)(lastWall ? now - lastWall : 0));
  for (int i = 0; i < PROFILE_COUNT && length < (int)sizeof line; i++)
  {
    length += snprintf(line + length, sizeof line - length, " %s %lld/%u", profileNames[i],
                       (long long)(profileSelfUs[i] - lastSelf[i]), (unsigned)(profileCalls[i] - lastCalls[i]));
    lastSelf[i] = profileSelfUs[i];
    lastCalls[i] = profileCalls[i];
  }
  lastWall = now;
  ESP_LOGI("profile", "%s", line);
}
#endif

uint8_t *ZipFile::read_file_to_memory(const char *filename, size_t *size)
{
  ProfileSpan span(PROFILE_ZIP);
  // From the current pool, as its caller's work is (allocation.h); freed with memoryFree.
  // open up the epub file using miniz
  uint64_t t0 = esp_timer_get_time();
  // find the file
  mz_uint32 file_index = 0;
  if (!locate(m_zip_archive, filename, file_index))
  {
    ESP_LOGE(TAG, "Could not find file %s", filename);
    return nullptr;
  }
  uint64_t t1 = esp_timer_get_time();
  uint64_t t2 = esp_timer_get_time();
  // get the file size - we do this all manually so we can add a null terminator to any strings
  mz_zip_archive_file_stat file_stat;
  if (!mz_zip_reader_file_stat(&m_zip_archive, file_index, &file_stat))
  {
    ESP_LOGE(TAG, "mz_zip_reader_file_stat() failed!\n");
    ESP_LOGE(TAG, "Error %s\n", mz_zip_get_error_string(m_zip_archive.m_last_error));
    return nullptr;
  }
  uint64_t t3 = esp_timer_get_time();
  // allocate memory for the file
  size_t file_size = file_stat.m_uncomp_size;
  uint8_t *file_data = (uint8_t *)memoryCallocate(file_size + 1, 1);   // the caches give way to it
  if (!file_data)
  {
    ESP_LOGE(TAG, "Failed to allocate memory for %s\n", file_stat.m_filename);
    return nullptr;
  }
  uint64_t t4 = esp_timer_get_time();
  // read the file
  bool status = mz_zip_reader_extract_to_mem(&m_zip_archive, file_index, file_data, file_size, 0);
  if (!status)
  {
    ESP_LOGE(TAG, "mz_zip_reader_extract_to_mem() failed!\n");
    ESP_LOGE(TAG, "Error %s\n", mz_zip_get_error_string(m_zip_archive.m_last_error));
    memoryFree(file_data);
    return nullptr;
  }
  uint64_t t5 = esp_timer_get_time();
  // Close the archive, freeing any resources it was using
  // return the size if required
  if (size)
  {
    *size = file_size;
  }
  ESP_LOGD(TAG,
         "ZIP timings (ms): init=%.2f, locate=%.2f, stat=%.2f, alloc=%.2f, extract=%.2f",
         (t1 - t0) / 1000.0,
         (t2 - t1) / 1000.0,
         (t3 - t2) / 1000.0,
         (t4 - t3) / 1000.0,
         (t5 - t4) / 1000.0);
  return file_data;
}
bool ZipFile::read_file_to_file(const char *filename, const char *dest)
{
  // Run through the archive and find the requiested file
  for (int i = 0; i < (int)mz_zip_reader_get_num_files(&m_zip_archive); i++)
  {
    mz_zip_archive_file_stat file_stat;
    if (!mz_zip_reader_file_stat(&m_zip_archive, i, &file_stat))
    {
      ESP_LOGE(TAG, "mz_zip_reader_file_stat() failed!\n");
      ESP_LOGE(TAG, "Error %s\n", mz_zip_get_error_string(m_zip_archive.m_last_error));
      return false;
    }
    // is this the file we're looking for?
    if (strcmp(filename, file_stat.m_filename) == 0 || decoded(filename) == decoded(file_stat.m_filename))
    {
      ESP_LOGI(TAG, "Extracting %s\n", file_stat.m_filename);
      mz_zip_reader_extract_file_to_file(&m_zip_archive, file_stat.m_filename, dest, 0);
      return true;
    }
  }
  return false;
}


std::vector<std::string> ZipFile::get_file_list()
{
  std::vector<std::string> fileList;
  // Run through the archive and find the requested file
  for (int i = 0; i < (int)mz_zip_reader_get_num_files(&m_zip_archive); i++)
  {
    mz_zip_archive_file_stat file_stat;
    if (!mz_zip_reader_file_stat(&m_zip_archive, i, &file_stat))
    {
      ESP_LOGE(TAG, "mz_zip_reader_file_stat() failed!\n");
      ESP_LOGE(TAG, "Error %s\n", mz_zip_get_error_string(m_zip_archive.m_last_error));
      return {};
    }
    if (!file_stat.m_is_directory)
    {
        fileList.emplace_back(file_stat.m_filename);
    }
  }
  return fileList;
}

bool ZipFile::has_file(const char *filename)
{
  mz_uint32 index;
  return locate(m_zip_archive, filename, index);
}

bool ZipFile::file_info(const char *filename, uint32_t &crc, size_t &size)
{
  mz_uint32 index;
  mz_zip_archive_file_stat file_stat;
  if (!locate(m_zip_archive, filename, index) || !mz_zip_reader_file_stat(&m_zip_archive, index, &file_stat))
    return false;
  crc = file_stat.m_crc32;
  size = file_stat.m_uncomp_size;
  return true;
}

bool ZipFile::extract_to(const char *filename, const std::function<bool(size_t, const uint8_t *, size_t)> &write)
{
  ProfileSpan span(PROFILE_ZIP);
  mz_uint32 index;
  if (!locate(m_zip_archive, filename, index)) return false;
  // Called from miniz, so nothing may be thrown back into it: a failure stops the extraction.
  auto callback = [](void *opaque, mz_uint64 offset, const void *data, size_t n) noexcept -> size_t {
    auto &write = *static_cast<const std::function<bool(size_t, const uint8_t *, size_t)> *>(opaque);
    return Memory::guarded("zip", (size_t)0, [&] { return write(offset, static_cast<const uint8_t *>(data), n) ? n : (size_t)0; });
  };
  return mz_zip_reader_extract_to_callback(&m_zip_archive, index, callback, (void *)&write, 0);
}

// A file of the zip, inflated as it is read by miniz's extraction iterator (through the
// firmware's inflater, inflater.h): about 4 KB of inflate state, the window in 4 KB pieces up
// to 32 KB as the output reaches them, and miniz's read buffer. Seeking back starts the
// inflation again from the file's beginning.
class ZipSource : public ByteSource {
public:
  ZipSource(mz_zip_archive *archive, mz_uint32 index, size_t size) : archive(archive), index(index)
  {
    length = size;
  }
  ~ZipSource() override { if (iter) mz_zip_reader_extract_iter_free(iter); }
  bool start()
  {
    if (iter) mz_zip_reader_extract_iter_free(iter);
    iter = mz_zip_reader_extract_iter_new(archive, index, 0);
    position = 0;
    return iter != nullptr;
  }
  size_t read(uint8_t *buffer, size_t n) override
  {
    // miniz may hand back less than asked before the end; the decoders take a short read
    // as the end, so read until n or the end.
    size_t got = 0;
    while (iter && got < n && position < length) {
      size_t piece = mz_zip_reader_extract_iter_read(iter, buffer + got, n - got);
      if (!piece) break;
      got += piece;
      position += piece;
    }
    return got;
  }
  bool seek(size_t to) override
  {
    if (to > length) return false;
    if (to < position && !start()) return false;
    uint8_t skip[512];
    while (position < to) {
      size_t n = to - position < sizeof skip ? to - position : sizeof skip;
      if (read(skip, n) != n) return false;
    }
    return true;
  }
private:
  mz_zip_archive *archive;
  mz_uint32 index;
  mz_zip_reader_extract_iter_state *iter = nullptr;
};

// A file of the zip inflated whole into memory of its own size, from the lent frame when
// there is a loan (FrameLoan), which it gives back.
class InflatedSource : public ByteSource {
public:
  InflatedSource(uint8_t *data, size_t size) : data(data) { length = size; }
  ~InflatedSource() override
  {
    if (!FrameLoan::give(data)) memoryFree(data);
  }
  size_t read(uint8_t *buffer, size_t n) override
  {
    size_t got = n < length - position ? n : length - position;
    memcpy(buffer, data + position, got);
    position += got;
    return got;
  }
  bool seek(size_t to) override
  {
    if (to > length) return false;
    position = to;
    return true;
  }
private:
  uint8_t *data;
};

// Without PSRAM, a file this small is inflated whole: the stream's window and tables (up to
// 36 KB, besides its read buffer) cost more than the file. Inflating it whole needs no window, as
// the file is its own, and only its compressed bytes to read from; into the frame while it is
// lent (FrameLoan). Otherwise it is read from the card's copy of it, inflated there once as the
// book opened (cache_item), whatever its size: inflated in the heap, even a 2 KB dedication
// page asked 3.7 KB of the decompressor's state of a book pool already broken up, and the book
// was closed (In the Garden of Beasts, Magic for Beginners). The heap serves only a file the
// card has no copy of.
static const size_t INFLATE_WHOLE = BOARD_PSRAM ? 0 : 24 * 1024;

// A file the zip stores without compressing it, read in place from the zip's file through a
// handle of its own: no inflate state or window at all.
class StoredSource : public ByteSource {
public:
  StoredSource(FILE *file, long base, size_t size) : file(file), base(base) { length = size; }
  ~StoredSource() override { fclose(file); }
  size_t read(uint8_t *buffer, size_t n) override
  {
    if (n > length - position) n = length - position;
    size_t got = n ? fread(buffer, 1, n, file) : 0;
    position += got;
    return got;
  }
  bool seek(size_t to) override
  {
    if (to > length || fseek(file, base + (long)to, SEEK_SET) != 0) return false;
    position = to;
    return true;
  }
private:
  FILE *file;
  long base;
};

// The card's cache of inflated items, for a board without PSRAM (cache_item): each named by
// its CRC-32 and size, so a book's chapters, once inflated, are read from the card as files.
static const char ITEM_CACHE[] = "/sdcard/book_data/items";

// An item's stat, as cache_item and open_stream make it.
static std::unique_ptr<mz_zip_archive_file_stat> madeStat()
{
  Memory::Region::Use region(Memory::modePool());
  return std::make_unique<mz_zip_archive_file_stat>();
}

static std::string itemCachePath(const mz_zip_archive_file_stat &stat)
{
  char name[40];
  snprintf(name, sizeof name, "/%08lx-%lu", (unsigned long)stat.m_crc32, (unsigned long)stat.m_uncomp_size);
  return std::string(ITEM_CACHE) + name;
}

bool ZipFile::cache_item(const char *filename)
{
  if (BOARD_PSRAM) return false;
  mz_uint32 index;
  // Not on the stack, as locate's name: its name and comment fields take 1 KB. In the mode's
  // pool, the book's, whatever pool is current: in kept (a linked style sheet opened as a
  // chapter's sheet is made), a block of 1 KB that comes and goes is one kept's caches, at
  // their cap, may have no room for.
  std::unique_ptr<mz_zip_archive_file_stat> statHeld = madeStat();
  mz_zip_archive_file_stat &stat = *statHeld;
  if (!locate(m_zip_archive, filename, index) || !mz_zip_reader_file_stat(&m_zip_archive, index, &stat)) return false;
  if (stat.m_method == 0) return false;   // stored: read in place
  std::string path = itemCachePath(stat);
  struct stat st;
  if (::stat(path.c_str(), &st) == 0 && (uint64_t)st.st_size == stat.m_uncomp_size) return true;
  mkdir(ITEM_CACHE, 0755);
  std::string part = path + ".part";
  FILE *out = fopen(part.c_str(), "wb");
  if (!out) return false;
  auto write = [](void *opaque, mz_uint64, const void *data, size_t n) noexcept -> size_t {
    return fwrite(data, 1, n, static_cast<FILE *>(opaque));
  };
  bool ok = mz_zip_reader_extract_to_callback(&m_zip_archive, index, write, out, 0);
  ok = fclose(out) == 0 && ok;
  if (ok) {
    remove(path.c_str());
    ok = rename(part.c_str(), path.c_str()) == 0;
  }
  if (!ok) {
    remove(part.c_str());
    ESP_LOGW(TAG, "cannot cache %s inflated", filename);
  }
  return ok;
}

std::unique_ptr<ByteSource> ZipFile::open_stream(const char *filename)
{
  mz_uint32 index;
  std::unique_ptr<mz_zip_archive_file_stat> statHeld = madeStat();   // as cache_item's
  mz_zip_archive_file_stat &stat = *statHeld;
  if (!locate(m_zip_archive, filename, index) || !mz_zip_reader_file_stat(&m_zip_archive, index, &stat))
    return nullptr;
  if (!BOARD_PSRAM && stat.m_method == 0 && !(stat.m_bit_flag & 1)) {
    // Stored: read in place, past its local header (a signature, 26 bytes, the name's and
    // extra field's lengths, then those fields).
    FILE *file = fopen(m_filename.c_str(), "rb");
    uint8_t header[30];
    if (file && fseek(file, (long)stat.m_local_header_ofs, SEEK_SET) == 0 && fread(header, 1, 30, file) == 30 &&
        header[0] == 'P' && header[1] == 'K' && header[2] == 3 && header[3] == 4) {
      long base = (long)stat.m_local_header_ofs + 30 + (header[26] | header[27] << 8) + (header[28] | header[29] << 8);
      if (fseek(file, base, SEEK_SET) == 0) return std::unique_ptr<ByteSource>(new StoredSource(file, base, (size_t)stat.m_uncomp_size));
    }
    if (file) fclose(file);
    ESP_LOGW(TAG, "cannot read %s in place", filename);
  }
  size_t size = (size_t)stat.m_uncomp_size;
  uint8_t *data = size <= INFLATE_WHOLE ? static_cast<uint8_t *>(FrameLoan::take(size + 1)) : nullptr;
  // Without PSRAM, a file not inflated into the frame is read from the card, inflated there
  // once (INFLATE_WHOLE).
  if (!BOARD_PSRAM && !data && cache_item(filename)) {
    if (FILE *file = fopen(itemCachePath(stat).c_str(), "rb")) return std::unique_ptr<ByteSource>(new FileSource(file));
  }
  if (size <= INFLATE_WHOLE) {
    if (!data) data = static_cast<uint8_t *>(memoryAllocate(size + 1));
    if (!data) throw std::bad_alloc();
    std::unique_ptr<ByteSource> source(new InflatedSource(data, size));
    if (!mz_zip_reader_extract_to_mem(&m_zip_archive, index, data, size, 0)) {
      ESP_LOGE(TAG, "cannot inflate %s: %s", filename, mz_zip_get_error_string(m_zip_archive.m_last_error));
      shortage(m_zip_archive);
      return nullptr;
    }
    data[size] = 0;
    return source;
  }
  std::unique_ptr<ZipSource> source(new ZipSource(&m_zip_archive, index, (size_t)stat.m_uncomp_size));
  if (!source->start()) {
    shortage(m_zip_archive);
    return nullptr;
  }
  return source;
}
