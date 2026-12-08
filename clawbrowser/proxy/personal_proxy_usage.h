#ifndef CLAWBROWSER_PROXY_PERSONAL_PROXY_USAGE_H_
#define CLAWBROWSER_PROXY_PERSONAL_PROXY_USAGE_H_

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "base/files/file_path.h"
#include "base/files/memory_mapped_file.h"

namespace clawbrowser {

// Counts completed I/O on one authenticated upstream. Each UTC day has its
// own file-backed counters, which the desktop can read after the browser exits.
class PersonalProxyUsage {
 public:
  static std::shared_ptr<PersonalProxyUsage> OpenForLaunch();
  ~PersonalProxyUsage();
  void Record(uint64_t received, uint64_t sent);

 private:
  explicit PersonalProxyUsage(base::FilePath directory);
  base::MemoryMappedFile* Bucket(int64_t day);

  const base::FilePath directory_;
  const std::string prefix_;
  std::mutex mutex_;
  std::map<int64_t, std::unique_ptr<base::MemoryMappedFile>> buckets_;
};

}  // namespace clawbrowser

#endif  // CLAWBROWSER_PROXY_PERSONAL_PROXY_USAGE_H_
