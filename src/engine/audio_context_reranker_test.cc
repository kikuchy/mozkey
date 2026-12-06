#include "engine/audio_context_reranker.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#include "gtest/gtest.h"

namespace mozc::engine {
namespace {

using namespace std::chrono_literals;

constexpr AudioContextClock::time_point kNow(300s);
constexpr AudioContextRankingOptions kEnabled{.enabled = true};
constexpr std::array<AudioContextCandidate, 3> kKousei{{
    {"こうせい", "構成", 1100},
    {"こうせい", "校正", 1300},
    {"こうせい", "公正", 1400},
}};

TEST(AudioContextRerankerTest, RanksExistingHomophonesUsingRelevantTerms) {
  struct Example {
    std::string_view reading;
    std::string_view first_candidate;
    std::string_view other_candidate;
    std::string_view expected;
  };
  constexpr Example kExamples[] = {
      {"こうせい", "校正", "構成", "構成"},
      {"こうせい", "構成", "校正", "校正"},
      {"ていこう", "対抗", "抵抗", "抵抗"},
      {"かいちょう", "会長", "階調", "階調"},
      {"すいろん", "水論", "推論", "推論"},
      {"しこう", "思考", "試行", "試行"},
      {"しこう", "試行", "思考", "思考"},
  };
  for (const Example& example : kExamples) {
    SCOPED_TRACE(example.reading);
    const std::array<AudioContextCandidate, 2> candidates{{
        {example.reading, example.first_candidate, 1100},
        {example.reading, example.other_candidate, 1300},
    }};
    AudioContextBuffer buffer;
    EXPECT_FALSE(FindAudioContextPromotion(
        example.reading, candidates, buffer.Snapshot(kNow), kEnabled, kNow));
    ASSERT_TRUE(buffer.Update(1, 1, kNow, true,
                              std::array<std::string_view, 1>{"交通"}, kNow));
    EXPECT_FALSE(FindAudioContextPromotion(
        example.reading, candidates, buffer.Snapshot(kNow), kEnabled, kNow));

    ASSERT_TRUE(buffer.Update(2, 1, kNow, true,
                              std::array{example.expected}, kNow));
    const auto index = FindAudioContextPromotion(
        example.reading, candidates, buffer.Snapshot(kNow), kEnabled, kNow);
    ASSERT_TRUE(index.has_value());
    EXPECT_EQ(candidates[*index].value, example.expected);
  }
}

TEST(AudioContextRerankerTest, ReplacesVolatileResultsAndIgnoresLateRevisions) {
  AudioContextBuffer buffer;
  const std::array<std::string_view, 3> partial{"公正", "公正", "公正"};
  const std::array<std::string_view, 1> final{"校正"};
  ASSERT_TRUE(buffer.Update(1, 1, kNow, false, partial, kNow));
  const auto first = buffer.Snapshot(kNow);
  EXPECT_DOUBLE_EQ(first.EvidenceFor("公正", kNow), 0.25);
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", kKousei, first, kEnabled,
                                         kNow));

  ASSERT_TRUE(buffer.Update(1, 3, kNow, false, final, kNow));
  EXPECT_FALSE(buffer.Update(1, 2, kNow, false, partial, kNow));
  EXPECT_DOUBLE_EQ(buffer.Snapshot(kNow).EvidenceFor("公正", kNow), 0.0);
  ASSERT_TRUE(buffer.Update(1, 4, kNow, true, final, kNow));
  EXPECT_FALSE(buffer.Update(1, 5, kNow, false, partial, kNow));
  const auto latest = buffer.Snapshot(kNow);
  EXPECT_EQ(FindAudioContextPromotion("こうせい", kKousei, latest, kEnabled,
                                      kNow),
            1);
  EXPECT_DOUBLE_EQ(first.EvidenceFor("公正", kNow), 0.25);
}

TEST(AudioContextRerankerTest, CombinesDistinctVolatileObservations) {
  AudioContextBuffer buffer;
  const std::array<std::string_view, 1> term{"校正"};
  for (uint64_t id = 1; id <= 3; ++id) {
    ASSERT_TRUE(buffer.Update(id, 1, kNow, false, term, kNow));
  }
  EXPECT_EQ(FindAudioContextPromotion("こうせい", kKousei,
                                      buffer.Snapshot(kNow), kEnabled, kNow),
            1);
  ASSERT_TRUE(buffer.Update(3, 2, kNow, true, {}, kNow));
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", kKousei,
                                         buffer.Snapshot(kNow), kEnabled,
                                         kNow));
}

TEST(AudioContextRerankerTest, FavorsRecentTermsAndExpiresPublishedSnapshots) {
  AudioContextBuffer buffer(60s);
  const std::array<std::string_view, 1> old_terms{"構成"};
  const std::array<std::string_view, 1> new_terms{"校正"};
  ASSERT_TRUE(buffer.Update(1, 1, kNow - 48s, true, old_terms, kNow));
  ASSERT_TRUE(buffer.Update(2, 1, kNow, true, new_terms, kNow));
  EXPECT_FALSE(buffer.Update(3, 1, kNow - 60s, true, old_terms, kNow));
  EXPECT_FALSE(buffer.Update(4, 1, kNow + 1s, true, old_terms, kNow));
  const auto snapshot = buffer.Snapshot(kNow);
  EXPECT_NEAR(snapshot.EvidenceFor("構成", kNow), 0.2, 1e-12);
  EXPECT_EQ(FindAudioContextPromotion("こうせい", kKousei, snapshot, kEnabled,
                                      kNow),
            1);
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", kKousei, snapshot,
                                         kEnabled, kNow + 60s));
  EXPECT_DOUBLE_EQ(buffer.Snapshot(kNow + 60s).EvidenceFor("校正", kNow + 60s),
                   0.0);
  buffer.Clear();
  EXPECT_DOUBLE_EQ(buffer.Snapshot(kNow).EvidenceFor("校正", kNow), 0.0);
}

TEST(AudioContextRerankerTest, PreservesDisabledPrivateAndProtectedRanking) {
  AudioContextBuffer buffer;
  ASSERT_TRUE(buffer.Update(1, 1, kNow, true,
                            std::array<std::string_view, 1>{"公正"}, kNow));
  const auto snapshot = buffer.Snapshot(kNow);
  EXPECT_EQ(FindAudioContextPromotion("こうせい", kKousei, snapshot, kEnabled,
                                      kNow),
            2);
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", kKousei, snapshot, {},
                                         kNow));
  EXPECT_FALSE(FindAudioContextPromotion(
      "こうせい", kKousei, snapshot, {.enabled = true, .private_input = true},
      kNow));
  EXPECT_FALSE(FindAudioContextPromotion(
      "こうせい", kKousei, snapshot, {.enabled = true, .influence = 0.25},
      kNow));

  auto candidates = kKousei;
  candidates[0].protected_rank = true;
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", candidates, snapshot,
                                         kEnabled, kNow));
  candidates[0].protected_rank = false;
  candidates[1].protected_rank = true;
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", candidates, snapshot,
                                         kEnabled, kNow));
}

TEST(AudioContextRerankerTest, RequiresAnEligibleSameReadingCandidateNearTop) {
  AudioContextBuffer buffer;
  ASSERT_TRUE(buffer.Update(1, 1, kNow, true,
                            std::array<std::string_view, 1>{"公正"}, kNow));
  const auto snapshot = buffer.Snapshot(kNow);
  auto candidates = kKousei;
  candidates[2].reading = "こうせいな";
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", candidates, snapshot,
                                         kEnabled, kNow));
  candidates[2].reading = "こうせい";
  candidates[2].eligible = false;
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", candidates, snapshot,
                                         kEnabled, kNow));
  candidates[2].eligible = true;
  candidates[0].cost = std::numeric_limits<int>::min();
  candidates[2].cost = std::numeric_limits<int>::max();
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", candidates, snapshot,
                                         kEnabled, kNow));

  std::array<AudioContextCandidate, kAudioContextCandidateLimit + 1> ranked;
  ranked.fill(kKousei[0]);
  ranked.back() = kKousei[2];
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", ranked, snapshot,
                                         kEnabled, kNow));
}

TEST(AudioContextRerankerTest, FindsKouseiHomophoneBelowTheFirstFive) {
  // Costs are from the checked-in Japanese dictionary for this reading.
  constexpr std::array<AudioContextCandidate, 9> candidates{{
      {"こうせい", "厚生", 3172}, {"こうせい", "構成", 3392},
      {"こうせい", "公正", 3717}, {"こうせい", "こうせい", 4084},
      {"こうせい", "後世", 4131}, {"こうせい", "江青", 4658},
      {"こうせい", "康成", 4904}, {"こうせい", "校正", 5033},
      {"こうせい", "更生", 5126},
  }};
  AudioContextBuffer buffer;
  ASSERT_TRUE(buffer.Update(1, 1, kNow, true,
                            std::array<std::string_view, 1>{"校正"}, kNow));
  EXPECT_EQ(FindAudioContextPromotion("こうせい", candidates,
                                      buffer.Snapshot(kNow), kEnabled, kNow),
            7);
}

TEST(AudioContextRerankerTest, UsesProofreadingCuesDespiteRepeatedMisrecognition) {
  AudioContextBuffer buffer;
  const std::array<std::string_view, 2> first{"原稿", "構成"};
  const std::array<std::string_view, 2> second{"誤字", "構成"};
  ASSERT_TRUE(buffer.Update(1, 1, kNow - 1s, true, first, kNow));
  ASSERT_TRUE(buffer.Update(2, 1, kNow, true, second, kNow));
  EXPECT_EQ(FindAudioContextPromotion("こうせい", kKousei,
                                      buffer.Snapshot(kNow), kEnabled, kNow),
            1);
}

TEST(AudioContextRerankerTest, UsesDesignCuesDespiteMisrecognition) {
  AudioContextBuffer buffer;
  const std::array<std::string_view, 3> words{"システム", "設計", "校正"};
  ASSERT_TRUE(buffer.Update(1, 1, kNow, true, words, kNow));
  const std::array candidates{kKousei[1], kKousei[0], kKousei[2]};
  EXPECT_EQ(FindAudioContextPromotion("こうせい", candidates,
                                      buffer.Snapshot(kNow), kEnabled, kNow),
            1);
}

TEST(AudioContextRerankerTest, RequiresRecentFinalCuesWithoutAConflictingTopic) {
  AudioContextBuffer buffer;
  const std::array<std::string_view, 2> manuscript{"原稿", "構成"};
  const std::array<std::string_view, 1> typo{"誤字"};
  ASSERT_TRUE(buffer.Update(1, 1, kNow - 25s, true, typo, kNow));
  ASSERT_TRUE(buffer.Update(2, 1, kNow, true, manuscript, kNow));
  ASSERT_TRUE(buffer.Update(3, 1, kNow, false, typo, kNow));
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", kKousei,
                                         buffer.Snapshot(kNow), kEnabled,
                                         kNow));

  const std::array<std::string_view, 2> design{"システム", "設計"};
  ASSERT_TRUE(buffer.Update(3, 2, kNow, true, typo, kNow));
  ASSERT_TRUE(buffer.Update(4, 1, kNow, true, design, kNow));
  EXPECT_FALSE(FindAudioContextPromotion("こうせい", kKousei,
                                         buffer.Snapshot(kNow), kEnabled,
                                         kNow));
}

TEST(AudioContextRerankerTest, BoundsHistoryAndInputSize) {
  AudioContextBuffer buffer;
  const std::string oversized(97, 'x');
  std::array<std::string_view, 17> terms{};
  terms[0] = oversized;
  terms[1] = "校正";
  terms[16] = "校長";
  ASSERT_TRUE(buffer.Update(1, 1, kNow - 1s, true, terms, kNow));
  const auto snapshot = buffer.Snapshot(kNow);
  EXPECT_GT(snapshot.EvidenceFor("校正", kNow), 0.0);
  EXPECT_DOUBLE_EQ(snapshot.EvidenceFor(oversized, kNow), 0.0);
  EXPECT_DOUBLE_EQ(snapshot.EvidenceFor("校長", kNow), 0.0);

  for (uint64_t id = 2; id <= 129; ++id) {
    ASSERT_TRUE(buffer.Update(id, 1, kNow, true,
                              std::array<std::string_view, 1>{"構成"}, kNow));
  }
  const auto bounded = buffer.Snapshot(kNow);
  EXPECT_DOUBLE_EQ(bounded.EvidenceFor("校正", kNow), 0.0);
  EXPECT_DOUBLE_EQ(bounded.EvidenceFor("構成", kNow), 2.0);
  EXPECT_FALSE(buffer.Update(130, 1, kNow - 1s, true, terms, kNow));
}

}  // namespace
}  // namespace mozc::engine
