#include "clawbrowser/proxy/personal_proxy_usage.h"

#include <atomic>
#include <bit>
#include <memory>
#include <utility>

#include "base/command_line.h"
#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/process/process_handle.h"
#include "base/strings/string_number_conversions.h"
#include "base/time/time.h"
#include "base/uuid.h"

namespace clawbrowser {
namespace {

// The Windows and macOS desktop reads these two aligned little-endian words.
struct Counters {
  uint64_t received = 0;
  uint64_t sent = 0;
};
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(Counters) == 16);
static_assert(std::atomic_ref<uint64_t>::is_always_lock_free);

int64_t UtcDay() {
  return base::Time::Now().InMillisecondsSinceUnixEpoch() / 86400000;
}

}  // namespace

std::shared_ptr<PersonalProxyUsage> PersonalProxyUsage::OpenForLaunch() {
  if (!base::CommandLine::InitializedForCurrentProcess()) {
    return nullptr;
  }
  const auto token =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          "personal-proxy-counter");
  base::FilePath temp;
  if (!base::Uuid::ParseLowercase(token).is_valid() ||
      !base::GetTempDir(&temp)) {
    return nullptr;
  }
  const auto dir = temp.AppendASCII("nb-proxy-count-" + token);
  if (!base::DirectoryExists(dir) || base::IsLink(dir)) {
    return nullptr;
  }
  auto usage = std::shared_ptr<PersonalProxyUsage>(new PersonalProxyUsage(dir));
  // Keep an idle live browser distinguishable from older versions that ignore
  // the switch. Empty buckets are never emitted as traffic observations.
  usage->Bucket(UtcDay());
  return usage;
}

PersonalProxyUsage::PersonalProxyUsage(base::FilePath directory)
    : directory_(std::move(directory)),
      prefix_(base::Uuid::GenerateRandomV4().AsLowercaseString() + "." +
              base::NumberToString(base::GetCurrentProcId()) + ".") {}

PersonalProxyUsage::~PersonalProxyUsage() = default;

base::MemoryMappedFile* PersonalProxyUsage::Bucket(int64_t day) {
  auto found = buckets_.find(day);
  if (found != buckets_.end()) {
    return found->second.get();
  }
  const auto path =
      directory_.AppendASCII(prefix_ + base::NumberToString(day) + ".counts");
  base::File file(path, base::File::FLAG_CREATE | base::File::FLAG_READ |
                            base::File::FLAG_WRITE);
  if (!file.IsValid()) {
    return nullptr;
  }
  if (!file.SetLength(sizeof(Counters))) {
    file.Close();
    base::DeleteFile(path);
    return nullptr;
  }
  auto mapping = std::make_unique<base::MemoryMappedFile>();
  if (!mapping->Initialize(std::move(file),
                           base::MemoryMappedFile::READ_WRITE)) {
    mapping.reset();
    base::DeleteFile(path);
    return nullptr;
  }
  std::construct_at(reinterpret_cast<Counters*>(mapping->data()));
  return buckets_.emplace(day, std::move(mapping)).first->second.get();
}

void PersonalProxyUsage::Record(uint64_t received, uint64_t sent) {
  std::lock_guard lock(mutex_);
  if (auto* bucket = Bucket(UtcDay())) {
    auto* value = reinterpret_cast<Counters*>(bucket->data());
    if (received) {
      std::atomic_ref(value->received)
          .fetch_add(received, std::memory_order_relaxed);
    }
    if (sent) {
      std::atomic_ref(value->sent).fetch_add(sent, std::memory_order_relaxed);
    }
  }
}

}  // namespace clawbrowser
