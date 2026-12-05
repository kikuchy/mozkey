#include "engine/audio_context_ipc.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include "gtest/gtest.h"

namespace mozc::engine {
namespace {

using namespace std::chrono_literals;

TEST(AudioContextIpcTest, UsesAndClearsTermsThroughTheMacSocket) {
  sockaddr_un address{};
  std::array<char, sizeof(address.sun_path)> temp{};
  const size_t size = confstr(_CS_DARWIN_USER_TEMP_DIR, temp.data(), temp.size());
  ASSERT_GT(size, 0);
  ASSERT_LE(size, temp.size());
  const std::string path =
      std::string(temp.data()) + "mozkey-audio-context-v1.sock";
  ASSERT_LT(path.size(), sizeof(address.sun_path));
  if (access(path.c_str(), F_OK) == 0) {
    GTEST_SKIP() << "An existing Mozkey instance owns the socket";
  }
  std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
  address.sun_family = AF_UNIX;
  address.sun_len = SUN_LEN(&address);

  const int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
  ASSERT_GE(fd, 0);
  const auto send_message = [&](std::string_view message) {
    return sendto(fd, message.data(), message.size(), MSG_DONTWAIT,
                  reinterpret_cast<const sockaddr*>(&address), address.sun_len) ==
           static_cast<ssize_t>(message.size());
  };
  ReadAudioContext();
  bool delivered = false;
  for (int attempt = 0; attempt < 100 && !delivered; ++attempt) {
    delivered = send_message("F\n校正");
    if (!delivered) {
      std::this_thread::sleep_for(20ms);
    }
  }
  EXPECT_TRUE(delivered);
  std::shared_ptr<const AudioContextSnapshot> context;
  for (int attempt = 0; attempt < 100 && !context; ++attempt) {
    context = ReadAudioContext();
    if (!context) {
      std::this_thread::sleep_for(20ms);
    }
  }
  if (context) {
    const std::array<AudioContextCandidate, 2> candidates{{
        {"こうせい", "構成", 3392}, {"こうせい", "校正", 5033},
    }};
    EXPECT_EQ(FindAudioContextPromotion(
                  "こうせい", candidates, *context, {.enabled = true},
                  AudioContextClock::now()),
              1);
  } else {
    ADD_FAILURE() << "The receiver did not publish the audio snapshot";
  }
  EXPECT_TRUE(send_message("C"));
  close(fd);
  for (int attempt = 0; attempt < 100 && ReadAudioContext(); ++attempt) {
    std::this_thread::sleep_for(20ms);
  }
  EXPECT_FALSE(ReadAudioContext());
}

}  // namespace
}  // namespace mozc::engine
