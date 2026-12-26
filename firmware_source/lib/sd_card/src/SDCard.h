#pragma once

#include <hal/gpio_types.h>
#include <driver/sdmmc_types.h>
#include <driver/sdspi_host.h>

#include <algorithm>   // Diptyx: keepInWindow
#include <ctime>
#include <string>
#include <vector>

class SDCard
{
private:
  std::string m_mount_point;
  sdmmc_card_t *m_card;
  sdmmc_host_t m_host = SDSPI_HOST_DEFAULT();

public:
  SDCard(const char *mount_point,gpio_num_t clk, gpio_num_t cmd, gpio_num_t d0);
  ~SDCard();
  const std::string &get_mount_point() { return m_mount_point; }
  // One entry of a directory: its name, whether it is a directory, and its size and
  // modification time as stat gives them.
  struct DirectoryEntry {
    std::string name;
    bool directory;
    uint64_t size;
    time_t modified;
  };
  // Read a directory under the mount point through FatFS, in one pass: its entries, with
  // the size and time the VFS layer's readdir drops (a stat after it would search the
  // directory again), and its first cluster (0 for the root). FAT has no inode numbers and
  // the VFS layer reports st_ino as 0, so the cluster is the only way to tell whether two
  // paths name the same directory. False if it cannot be opened. It reads a FatFS internal
  // and lives in SDCardFatfs.cpp for that reason.
  bool readDirectory(const std::string &path, uint32_t &cluster, std::vector<DirectoryEntry> &entries);
  // Diptyx: a window of a directory, so a folder of any size is read in bounded memory: of the
  // entries whose names come after after (byte order), the first most, in that order. Read
  // whole each time, keeping only the window.
  bool readDirectory(const std::string &path, uint32_t &cluster, const std::string &after, size_t most,
                     std::vector<DirectoryEntry> &entries);
  // Diptyx: the entry in its place in a window kept sorted and at most most long, a name met
  // already (in the computer's folders the simulator joins) kept once.
  static void keepInWindow(std::vector<DirectoryEntry> &window, size_t most, DirectoryEntry &&entry)
  {
    if (window.size() >= most && !(entry.name < window.back().name)) return;
    auto at = std::lower_bound(window.begin(), window.end(), entry.name,
                               [](const DirectoryEntry &e, const std::string &name) { return e.name < name; });
    if (at != window.end() && at->name == entry.name) return;
    window.insert(at, std::move(entry));
    if (window.size() > most) window.pop_back();
  }
  bool mountedSuccesfully = false;
  static const int MAX_MOUNT_ATTEMPTS = 5;
  int attempts = 0;            //mount attempts made, including the successful one
  esp_err_t firstError = ESP_OK;
  esp_err_t lastError = ESP_OK;
};