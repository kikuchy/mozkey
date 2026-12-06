#include "engine/audio_context_ipc.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(MOZKEY_MAC_AUDIO_CONTEXT_BUILD) && defined(__APPLE__) && TARGET_OS_OSX
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#endif

namespace mozc::engine {
#if defined(MOZKEY_MAC_AUDIO_CONTEXT_BUILD) && defined(__APPLE__) && TARGET_OS_OSX
namespace {

class AudioContextReceiver {
 public:
  AudioContextReceiver() : worker_([this] { Receive(); }) {}

  ~AudioContextReceiver() {
    stop_.store(true);
    worker_.join();
  }

  std::shared_ptr<const AudioContextSnapshot> Snapshot() const {
    return std::atomic_load(&snapshot_);
  }

 private:
  void Receive() {
    sockaddr_un address{};
    std::array<char, sizeof(address.sun_path)> temp{};
    const size_t size = confstr(_CS_DARWIN_USER_TEMP_DIR, temp.data(), temp.size());
    if (size == 0 || size > temp.size()) {
      return;
    }
    const std::string directory(temp.data());
    struct stat info {};
    if (stat(directory.c_str(), &info) != 0 || info.st_uid != getuid() ||
        !S_ISDIR(info.st_mode) || (info.st_mode & 0077) != 0) {
      return;
    }
    const std::string path = directory + kAudioContextSocketName;
    if (path.size() >= sizeof(address.sun_path)) {
      return;
    }
    const std::string lock_path = path + ".lock";
    const int lock =
        open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0) {
      return;
    }
    if (flock(lock, LOCK_EX | LOCK_NB) != 0) {
      close(lock);
      return;
    }
    const int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) {
      close(lock);
      return;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    address.sun_len = SUN_LEN(&address);
    unlink(path.c_str());
    if (bind(fd, reinterpret_cast<const sockaddr*>(&address), address.sun_len) ==
        0) {
      if (chmod(path.c_str(), 0600) == 0) {
        ReadMessages(fd);
      }
      unlink(path.c_str());
    }
    close(fd);
    close(lock);
  }

  void ReadMessages(int fd) {
    AudioContextBuffer context;
    uint64_t id = 0;
    uint64_t revision = 0;
    std::optional<AudioContextClock::time_point> partial;
    pollfd event{fd, POLLIN, 0};
    std::array<char, 2048> data{};
    std::optional<AudioContextClock::time_point> last_message;
    using namespace std::chrono_literals;
    while (!stop_.load()) {
      const int ready = poll(&event, 1, 200);
      const auto now = AudioContextClock::now();
      if (last_message.has_value() && now - *last_message >= 60s) {
        context.Clear();
        std::atomic_store(&snapshot_,
                          std::shared_ptr<const AudioContextSnapshot>());
        partial.reset();
        last_message.reset();
      }
      if (ready <= 0 || !(event.revents & POLLIN)) {
        continue;
      }
      const ssize_t length = recv(fd, data.data(), data.size(), MSG_DONTWAIT);
      if (length <= 0 || static_cast<size_t>(length) == data.size()) {
        continue;
      }
      std::string_view message(data.data(), length);
      if (message == "C") {
        context.Clear();
        std::atomic_store(&snapshot_,
                          std::shared_ptr<const AudioContextSnapshot>());
        partial.reset();
        last_message.reset();
        continue;
      }
      const bool is_final = message.starts_with("F\n");
      if (!is_final && !message.starts_with("V\n")) {
        continue;
      }
      message.remove_prefix(2);
      std::array<std::string_view, 16> terms;
      size_t count = 0;
      while (!message.empty() && count < terms.size()) {
        const size_t line = message.find('\n');
        terms[count++] = message.substr(0, line);
        if (line == std::string_view::npos) {
          break;
        }
        message.remove_prefix(line + 1);
      }
      if (!partial.has_value() || now - *partial >= 60s) {
        ++id;
        partial = now;
      }
      context.Update(id, ++revision, *partial, is_final,
                     std::span(terms).first(count), now);
      last_message = now;
      std::atomic_store(&snapshot_, std::make_shared<const AudioContextSnapshot>(
                                        context.Snapshot(now)));
      if (is_final) {
        partial.reset();
      }
    }
  }

  std::shared_ptr<const AudioContextSnapshot> snapshot_;
  std::atomic<bool> stop_ = false;
  std::thread worker_;
};

}  // namespace
#endif

std::shared_ptr<const AudioContextSnapshot> ReadAudioContext() {
#if defined(MOZKEY_MAC_AUDIO_CONTEXT_BUILD) && defined(__APPLE__) && TARGET_OS_OSX
  static AudioContextReceiver receiver;
  return receiver.Snapshot();
#else
  return nullptr;
#endif
}

}  // namespace mozc::engine
