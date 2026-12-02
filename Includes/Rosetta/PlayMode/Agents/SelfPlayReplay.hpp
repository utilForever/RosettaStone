// Copyright (c) 2026 Chris Ohk

#ifndef ROSETTASTONE_PLAYMODE_SELF_PLAY_REPLAY_HPP
#define ROSETTASTONE_PLAYMODE_SELF_PLAY_REPLAY_HPP

#include <Rosetta/PlayMode/Agents/SelfPlaySample.hpp>

#include <deque>
#include <vector>

namespace RosettaStone::PlayMode
{
struct SelfPlayEpisodeResult;

//! Single-threaded FIFO replay, bounded by samples. Episode insertion is
//! atomic; an oversized episode retains its newest capacity samples.
class SelfPlayReplay
{
 public:
    static constexpr std::string_view EPISODE_MAGIC = "RSEP";
    static constexpr std::string_view BATCH_MAGIC = "RSBT";
    static constexpr std::uint32_t VERSION = 1;
    static constexpr std::size_t HEADER_SIZE = 12;

    explicit SelfPlayReplay(std::size_t capacity);

    std::size_t GetCapacity() const;
    std::size_t GetSize() const;

    //! Frames all finalized samples from a nonempty, completed episode.
    //! Rejects cutoffs, inconsistent outcomes, invalid seats/actions and
    //! samples.
    static std::string SerializeEpisode(const SelfPlayEpisodeResult& episode);

    //! Validates the entire episode before changing replay, including records
    //! that capacity would evict. Truncation, extra bytes and unknown versions
    //! throw std::invalid_argument and leave replay unchanged.
    void AppendEpisode(const SelfPlayEpisodeResult& episode);
    void AppendEpisode(std::string_view bytes);

    //! Uniform sampling with replacement. Requires nonempty replay and a
    //! positive batch size. The seed is local; the ambient RNG is untouched.
    //! Returns a framed batch accepted by both trainer loaders.
    std::string SampleBatch(std::size_t batchSize, std::uint32_t seed) const;
    static std::vector<SelfPlaySample> DeserializeBatch(std::string_view bytes);

 private:
    std::size_t m_capacity;
    std::deque<SelfPlaySample> m_samples;
};
}  // namespace RosettaStone::PlayMode

#endif  // ROSETTASTONE_PLAYMODE_SELF_PLAY_REPLAY_HPP
