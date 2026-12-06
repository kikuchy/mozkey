#include "engine/audio_context_reranker.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace mozc::engine {
namespace {

using std::chrono::seconds;

constexpr size_t kMaxResults = 128;
constexpr size_t kMaxTermsPerResult = 16;
constexpr size_t kMaxTermBytes = 96;
constexpr int kMaxCostDifference = 2500;
constexpr double kMaxEvidence = 2.0;
constexpr double kVolatileWeight = 0.25;
constexpr double kPromotionThreshold = 0.6;
constexpr double kRankPenalty = 0.02;
constexpr seconds kHomophoneCueWindow(20);
constexpr double kHomophoneCueBonus = 1.5;
constexpr double kConflictingMatchWeight = 0.25;

struct HomophoneCue {
  std::string_view preferred;
  std::string_view alternative;
};

// A single ambiguous word or an unfinished hypothesis is weak evidence.
// Each cue combines a domain term and a related activity from recent speech.
HomophoneCue GetHomophoneCue(std::string_view reading,
                             const AudioContextSnapshot& context,
                             AudioContextClock::time_point now) {
  if (reading != "こうせい") {
    return {};
  }
  const auto heard = [&](std::string_view word) {
    return context.HasFinalTermSince(word, now - kHomophoneCueWindow, now);
  };
  const bool proofreading =
      (heard("原稿") || heard("ゲラ")) &&
      (heard("誤字") || heard("脱字") || heard("誤字脱字") || heard("誤植") ||
       heard("校閲"));
  const bool design =
      heard("設計") &&
      (heard("システム") || heard("ネットワーク") || heard("サービス"));
  if (proofreading == design) {
    return {};
  }
  return proofreading ? HomophoneCue{"校正", "構成"}
                      : HomophoneCue{"構成", "校正"};
}

}  // namespace

double AudioContextSnapshot::EvidenceFor(
    std::string_view term, AudioContextClock::time_point now) const {
  const auto it = observations_.find(term);
  if (it == observations_.end()) {
    return 0.0;
  }

  double evidence = 0.0;
  for (const Observation& observation : it->second) {
    const auto age = now - observation.spoken_at;
    if (age >= AudioContextClock::duration::zero() && age < retention_) {
      const double remaining =
          1.0 - std::chrono::duration<double>(age) /
                    std::chrono::duration<double>(retention_);
      evidence += remaining * (observation.is_final ? 1.0 : kVolatileWeight);
    }
  }
  return std::min(evidence, kMaxEvidence);
}

bool AudioContextSnapshot::HasFinalTermSince(
    std::string_view term, AudioContextClock::time_point since,
    AudioContextClock::time_point now) const {
  const auto it = observations_.find(term);
  return it != observations_.end() &&
         std::any_of(it->second.begin(), it->second.end(),
                     [&](const Observation& observation) {
                       return observation.is_final &&
                              observation.spoken_at >= since &&
                              observation.spoken_at <= now &&
                              now - observation.spoken_at < retention_;
                     });
}

AudioContextBuffer::AudioContextBuffer(seconds retention)
    : retention_(std::clamp(retention, seconds(30), seconds(120))) {}

void AudioContextBuffer::DiscardExpired(AudioContextClock::time_point now) {
  std::erase_if(results_, [this, now](const auto& entry) {
    return now - entry.second.spoken_at >= retention_;
  });
}

bool AudioContextBuffer::Update(uint64_t id, uint64_t revision,
                                AudioContextClock::time_point spoken_at,
                                bool is_final,
                                std::span<const std::string_view> terms,
                                AudioContextClock::time_point now) {
  DiscardExpired(now);
  if (spoken_at > now || now - spoken_at >= retention_) {
    return false;
  }

  const auto existing = results_.find(id);
  if (existing != results_.end() &&
      (existing->second.is_final || existing->second.revision >= revision ||
       existing->second.spoken_at != spoken_at)) {
    return false;
  }

  if (existing == results_.end() && results_.size() == kMaxResults) {
    const auto oldest = std::min_element(
        results_.begin(), results_.end(), [](const auto& a, const auto& b) {
          return a.second.spoken_at < b.second.spoken_at;
        });
    if (spoken_at < oldest->second.spoken_at) {
      return false;
    }
    results_.erase(oldest);
  }

  Result result{revision, spoken_at, is_final, {}};
  for (std::string_view term : terms.first(
           std::min(terms.size(), kMaxTermsPerResult))) {
    if (!term.empty() && term.size() <= kMaxTermBytes &&
        std::find(result.terms.begin(), result.terms.end(), term) ==
            result.terms.end()) {
      result.terms.emplace_back(term);
    }
  }
  results_.insert_or_assign(id, std::move(result));
  return true;
}

AudioContextSnapshot AudioContextBuffer::Snapshot(
    AudioContextClock::time_point now) {
  DiscardExpired(now);
  AudioContextSnapshot snapshot;
  snapshot.retention_ = retention_;
  for (const auto& entry : results_) {
    const Result& result = entry.second;
    if (result.spoken_at > now) {
      continue;
    }
    for (const std::string& term : result.terms) {
      snapshot.observations_[term].push_back({result.spoken_at, result.is_final});
    }
  }
  return snapshot;
}

void AudioContextBuffer::Clear() { results_.clear(); }

std::optional<size_t> FindAudioContextPromotion(
    std::string_view reading, std::span<const AudioContextCandidate> candidates,
    const AudioContextSnapshot& context, AudioContextRankingOptions options,
    AudioContextClock::time_point now) {
  if (!options.enabled || options.private_input || reading.empty() ||
      !std::isfinite(options.influence) || options.influence <= 0.0 ||
      candidates.size() < 2 || candidates.front().protected_rank ||
      !candidates.front().eligible || candidates.front().reading != reading) {
    return std::nullopt;
  }

  const AudioContextCandidate& top = candidates.front();
  const double influence = std::min(options.influence, 1.0);
  const HomophoneCue cue = GetHomophoneCue(reading, context, now);
  const auto evidence_for_candidate = [&](std::string_view value) {
    const double direct = context.EvidenceFor(value, now);
    if (cue.preferred.empty()) {
      return direct;
    }
    if (value == cue.preferred) {
      return direct + kHomophoneCueBonus;
    }
    return value == cue.alternative ? direct * kConflictingMatchWeight : direct;
  };
  double best_score = influence * evidence_for_candidate(top.value) +
                      kPromotionThreshold;
  std::optional<size_t> promotion;
  const size_t limit = std::min(candidates.size(), kAudioContextCandidateLimit);
  for (size_t i = 1; i < limit; ++i) {
    const AudioContextCandidate& candidate = candidates[i];
    if (candidate.protected_rank) {
      break;
    }
    if (!candidate.eligible || candidate.reading != reading ||
        candidate.value.empty() || candidate.value == top.value ||
        static_cast<int64_t>(candidate.cost) - top.cost > kMaxCostDifference) {
      continue;
    }
    const double score = influence * evidence_for_candidate(candidate.value) -
                         kRankPenalty * (i - 1);
    if (score > best_score) {
      best_score = score;
      promotion = i;
    }
  }
  return promotion;
}

}  // namespace mozc::engine
