#ifndef MOZC_ENGINE_AUDIO_CONTEXT_RERANKER_H_
#define MOZC_ENGINE_AUDIO_CONTEXT_RERANKER_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mozc::engine {

using AudioContextClock = std::chrono::steady_clock;
inline constexpr size_t kAudioContextCandidateLimit = 20;

class AudioContextSnapshot {
 public:
  double EvidenceFor(std::string_view term,
                     AudioContextClock::time_point now) const;
  bool HasFinalTermSince(std::string_view term,
                         AudioContextClock::time_point since,
                         AudioContextClock::time_point now) const;

 private:
  friend class AudioContextBuffer;

  struct Observation {
    AudioContextClock::time_point spoken_at;
    bool is_final;
  };

  std::chrono::seconds retention_{};
  std::map<std::string, std::vector<Observation>, std::less<>> observations_;
};

// Owned by the recognition session. Build snapshots off the conversion thread.
class AudioContextBuffer {
 public:
  explicit AudioContextBuffer(
      std::chrono::seconds retention = std::chrono::seconds(60));

  // All revisions of a result share an ID and audio timestamp. IDs are unique
  // across sources within a session. A finalized result ends the revisions.
  bool Update(uint64_t id, uint64_t revision,
              AudioContextClock::time_point spoken_at, bool is_final,
              std::span<const std::string_view> terms,
              AudioContextClock::time_point now);
  AudioContextSnapshot Snapshot(AudioContextClock::time_point now);
  // The owner must also discard any snapshot it has already published.
  void Clear();

 private:
  struct Result {
    uint64_t revision;
    AudioContextClock::time_point spoken_at;
    bool is_final;
    std::vector<std::string> terms;
  };

  void DiscardExpired(AudioContextClock::time_point now);

  std::chrono::seconds retention_;
  std::map<uint64_t, Result> results_;
};

struct AudioContextCandidate {
  std::string_view reading;
  std::string_view value;
  int cost;
  bool protected_rank = false;
  bool eligible = true;
};

struct AudioContextRankingOptions {
  bool enabled = false;
  bool private_input = false;
  double influence = 1.0;
};

// Returns the existing candidate to consider for promotion. Indices refer to
// the original order. The caller owns candidate movement and commit behavior.
std::optional<size_t> FindAudioContextPromotion(
    std::string_view reading, std::span<const AudioContextCandidate> candidates,
    const AudioContextSnapshot& context, AudioContextRankingOptions options,
    AudioContextClock::time_point now);

}  // namespace mozc::engine

#endif  // MOZC_ENGINE_AUDIO_CONTEXT_RERANKER_H_
