#pragma once

#include <hal/gpio_types.h>
#include <driver/sdmmc_types.h>
#include <driver/sdspi_host.h>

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
  bool mountedSuccesfully = false;
  static const int MAX_MOUNT_ATTEMPTS = 5;
  int attempts = 0;            //mount attempts made, including the successful one
  esp_err_t firstError = ESP_OK;
  esp_err_t lastError = ESP_OK;
};