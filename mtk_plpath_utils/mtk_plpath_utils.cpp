#include <cerrno>
#include <chrono>
#include <cstdint>
#include <fcntl.h>
#include <memory>
#include <string>
#include <string.h>
#include <unistd.h>

#include <android-base/file.h>
#include <libdm/dm.h>
#include <log/log.h>

using namespace android::dm;

#define NAME_PL_A "pl_a"
#define NAME_PL_B "pl_b"

#define UFS_PL_A "/dev/block/sda"
#define UFS_PL_B "/dev/block/sdb"
#define LINK_PL_A "/dev/block/by-name/preloader_raw_a"
#define LINK_PL_B "/dev/block/by-name/preloader_raw_b"
#define LINK1_PL_A "/dev/block/platform/bootdevice/by-name/preloader_raw_a"
#define LINK1_PL_B "/dev/block/platform/bootdevice/by-name/preloader_raw_b"

#define UFSHEAD "UFS"
#define EMMCHEAD "EMMC"
#define COMBOHEAD "COMB"
#define EMMCHSZ 0x800
#define UFSHSZ 0x1000
#define BLK_SIZE 512

static int create_dm(const char* device, const char* name, std::string* path,
                     uint64_t start_blk, uint64_t blk_cnt) {
  DmTable table;
  std::unique_ptr<DmTarget> target;

  if (!device || !name || !path || blk_cnt == 0) {
    ALOGE("%s received invalid arguments", __func__);
    return 1;
  }

  ALOGD("create_dm dev: %s, name %s, start %llu, blks %llu", device, name,
        static_cast<unsigned long long>(start_blk),
        static_cast<unsigned long long>(blk_cnt));
  target = std::make_unique<DmTargetLinear>(0, blk_cnt, device, start_blk);
  if (!table.AddTarget(std::move(target))) {
    ALOGE("Add target fail(%s)", strerror(errno));
    return 1;
  }
  DeviceMapper& dm = DeviceMapper::Instance();
  if (!dm.CreateDevice(name, table, path, std::chrono::milliseconds(500))) {
    ALOGE("Create %s on %s fail(%s)", name, device, strerror(errno));
    return 1;
  }
  ALOGI("Create %s done", (*path).c_str());
  return 0;
}

static bool create_pl_link(const std::string& link, const std::string& devpath) {
  std::string link_path;

  if (android::base::Readlink(link, &link_path)) {
    if (link_path == devpath) return true;

    ALOGE("Remove symlink %s links to: %s", link.c_str(), link_path.c_str());
    if (!android::base::RemoveFileIfExists(link)) {
      ALOGE("Cannot remove symlink %s", strerror(errno));
      return false;
    }
  }

  if (symlink(devpath.c_str(), link.c_str())) {
    ALOGE("Failed to symlink %s to %s (%s)", devpath.c_str(), link.c_str(), strerror(errno));
    return false;
  }
  return true;
}

static bool get_pl_info(const char* device, uint64_t* start_blk, uint64_t* blk_cnt) {
  int fd = open(device, O_RDONLY);
  if (fd < 0) {
    ALOGE("Cannot open %s (%s)", device, strerror(errno));
    return false;
  }

  const off_t pl_size = lseek(fd, 0, SEEK_END);
  if (pl_size < 0) {
    ALOGE("Cannot get size of %s (%s)", device, strerror(errno));
    close(fd);
    return false;
  }

  char header[sizeof(EMMCHEAD) - 1];
  const ssize_t header_size = pread(fd, header, sizeof(header), 0);
  close(fd);
  if (header_size != static_cast<ssize_t>(sizeof(header))) {
    ALOGE("Cannot read preloader header from %s", device);
    return false;
  }

  uint64_t header_size_bytes;
  if (!strncmp(header, EMMCHEAD, strlen(EMMCHEAD))) {
    header_size_bytes = EMMCHSZ;
  } else if (!strncmp(header, UFSHEAD, strlen(UFSHEAD)) ||
             !strncmp(header, COMBOHEAD, strlen(COMBOHEAD))) {
    header_size_bytes = UFSHSZ;
  } else {
    ALOGE("Invalid preloader header on %s", device);
    return false;
  }

  if (static_cast<uint64_t>(pl_size) <= header_size_bytes) {
    ALOGE("Preloader partition %s is too small", device);
    return false;
  }

  *start_blk = header_size_bytes / BLK_SIZE;
  *blk_cnt = static_cast<uint64_t>(pl_size) / BLK_SIZE - *start_blk;
  if (*blk_cnt == 0) {
    ALOGE("Preloader partition %s has no usable blocks", device);
    return false;
  }

  return true;
}

static void remove_pl_link(const std::string& link, const std::string& devpath) {
  std::string link_path;
  if (android::base::Readlink(link, &link_path) && link_path == devpath &&
      !android::base::RemoveFileIfExists(link)) {
    ALOGE("Cannot remove symlink %s (%s)", link.c_str(), strerror(errno));
  }
}

static void delete_dm(DeviceMapper& dm, const char* name) {
  if (!dm.DeleteDevice(name))
    ALOGE("Cannot delete device %s (%s)", name, strerror(errno));
}

int create_pl_path(void) {
  uint64_t start_blk_a, blk_cnt_a, start_blk_b, blk_cnt_b;
  std::string path_a, path_b;
  DeviceMapper& dm = DeviceMapper::Instance();

  if (!get_pl_info(UFS_PL_A, &start_blk_a, &blk_cnt_a) ||
      !get_pl_info(UFS_PL_B, &start_blk_b, &blk_cnt_b)) {
    return 1;
  }

  if (create_dm(UFS_PL_A, NAME_PL_A, &path_a, start_blk_a, blk_cnt_a) != 0) {
    return 1;
  }
  if (create_dm(UFS_PL_B, NAME_PL_B, &path_b, start_blk_b, blk_cnt_b) != 0) {
    delete_dm(dm, NAME_PL_A);
    return 1;
  }

  if (!create_pl_link(LINK_PL_A, path_a) || !create_pl_link(LINK_PL_B, path_b) ||
      !create_pl_link(LINK1_PL_A, path_a) || !create_pl_link(LINK1_PL_B, path_b)) {
    remove_pl_link(LINK_PL_A, path_a);
    remove_pl_link(LINK_PL_B, path_b);
    remove_pl_link(LINK1_PL_A, path_a);
    remove_pl_link(LINK1_PL_B, path_b);
    delete_dm(dm, NAME_PL_B);
    delete_dm(dm, NAME_PL_A);
    return 1;
  }

  return 0;
}

int main(void) {
  return create_pl_path();
}
