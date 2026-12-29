// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_PLAYMODE_SELF_PLAY_REPLAY_HPP
#define ROSETTASTONE_PLAYMODE_SELF_PLAY_REPLAY_HPP

#include <Rosetta/PlayMode/Agents/SelfPlayEpisode.hpp>

#include <deque>
#include <vector>

namespace RosettaStone::PlayMode
{
//! Single-threaded FIFO replay, bounded by samples. Episode insertion is
//! atomic; an oversized episode retains its newest capacity samples.
class SelfPlayReplay
{
 public:
    static constexpr std::string_view EPISODE_MAGIC = "RSEP";
    static constexpr std::string_view BATCH_MAGIC = "RSBT";
    static constexpr std::uint32_t VERSION = 1;
    static constexpr std::uint32_t EPISODE_VERSION = 3;
    static constexpr std::uint32_t SUITE_EPISODE_VERSION = 4;
    static constexpr std::size_t HEADER_SIZE = 12;

    //! The optional check may throw to reject verified provenance before
    //! inserting or evicting any samples.
    using ProvenanceCheck = void (*)(const EpisodeProvenance&);
    explicit SelfPlayReplay(std::size_t capacity,
                            ProvenanceCheck check = nullptr);

    std::size_t GetCapacity() const;
    std::size_t GetSize() const;

    //! Frames finalized samples from a nonempty, completed training episode.
    //! Rejects cutoffs, inconsistent outcomes, invalid seats/actions and
    //! samples. RSEP v4 requires the training suite in the checksummed
    //! provenance. Standalone episodes retain RSEP v3.
    static std::string SerializeEpisode(const SelfPlayEpisodeResult& episode);

    //! Validates the entire episode before changing replay, including records
    //! that capacity would evict. Truncation, extra bytes and unknown versions
    //! throw std::invalid_argument and leave replay unchanged. Returns the
    //! verified provenance even if the buffer evicts part of the episode.
    void AppendEpisode(const SelfPlayEpisodeResult& episode);
    EpisodeProvenance AppendEpisode(std::string_view bytes);

    //! Uniform sampling with replacement. Requires nonempty replay and a
    //! positive batch size. The seed is local; the ambient RNG is untouched.
    //! Returns a framed batch accepted by both trainer loaders.
    std::string SampleBatch(std::size_t batchSize, std::uint32_t seed) const;
    static std::vector<SelfPlaySample> DeserializeBatch(std::string_view bytes);

 private:
    std::size_t m_capacity;
    ProvenanceCheck m_check;
    std::deque<SelfPlaySample> m_samples;
};
}  // namespace RosettaStone::PlayMode

#endif  // ROSETTASTONE_PLAYMODE_SELF_PLAY_REPLAY_HPP
