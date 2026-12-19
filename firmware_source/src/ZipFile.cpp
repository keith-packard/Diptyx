#include "byteSource.h"
#include "allocation.h"
#include "profile.h"

#include <esp_log.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "ZipFile.h"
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
  for (mz_uint32 i = 0; i < mz_zip_reader_get_num_files(&zip); i++)
  {
    char name[512];
    mz_zip_reader_get_filename(&zip, i, name, sizeof(name));
    if (decoded(name) == wanted)
    {
      index = i;
      return true;
    }
  }
  return false;
}


ZipFile::ZipFile(const char *filename)
{
  m_filename = filename;
    memset(&m_zip_archive, 0, sizeof(m_zip_archive));
   // vTaskDelay(5);
//ESP_LOGE(TAG, "OPENING A NEW ZIP FILE");
    m_file = fopen(m_filename.c_str(), "rb");
    bool status = m_file && mz_zip_reader_init_cfile(&m_zip_archive, m_file, 0, 0);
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
  uint8_t *file_data = (uint8_t *)calloc(file_size + 1, 1);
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
    free(file_data);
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

std::vector<size_t> ZipFile::file_sizes(const std::vector<std::string> &filenames)
{
  std::vector<size_t> sizes(filenames.size(), 0);
  for (size_t i = 0; i < filenames.size(); i++)
  {
    mz_uint32 file_index = 0;
    mz_zip_archive_file_stat file_stat;
    if (locate(m_zip_archive, filenames[i].c_str(), file_index) &&
        mz_zip_reader_file_stat(&m_zip_archive, file_index, &file_stat))
      sizes[i] = file_stat.m_uncomp_size;
  }
  return sizes;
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

// A file of the zip, inflated as it is read by miniz's extraction iterator: about 40 KB of
// inflate state and window, and miniz's read buffer, whatever the file's size. Seeking back
// starts the inflation again from the file's beginning.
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

std::unique_ptr<ByteSource> ZipFile::open_stream(const char *filename)
{
  mz_uint32 index;
  mz_zip_archive_file_stat stat;
  if (!locate(m_zip_archive, filename, index) || !mz_zip_reader_file_stat(&m_zip_archive, index, &stat))
    return nullptr;
  std::unique_ptr<ZipSource> source(new ZipSource(&m_zip_archive, index, (size_t)stat.m_uncomp_size));
  if (!source->start()) return nullptr;
  return source;
}
