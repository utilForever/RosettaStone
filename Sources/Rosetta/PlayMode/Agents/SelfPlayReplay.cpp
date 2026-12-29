// Copyright (c) 2026 Chris Ohk

#include <Rosetta/Common/Fnv1a64.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayReplay.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>
#include <random>
#include <stdexcept>

namespace RosettaStone::PlayMode
{
namespace
{
template <typename UInt>
void WriteWord(std::string& bytes, UInt value)
{
    for (unsigned int shift = 0; shift < sizeof(UInt) * 8; shift += 8)
    {
        bytes.push_back(static_cast<char>((value >> shift) & 0xff));
    }
}

template <typename UInt = std::uint32_t>
UInt ReadWord(std::string_view& bytes)
{
    UInt value = 0;

    for (unsigned int i = 0; i < sizeof(UInt); ++i)
    {
        value |= static_cast<UInt>(static_cast<unsigned char>(bytes[i]))
                 << (8 * i);
    }

    bytes.remove_prefix(sizeof(UInt));
    return value;
}

std::uint32_t Version(std::string_view magic)
{
    return magic == SelfPlayReplay::EPISODE_MAGIC
               ? SelfPlayReplay::EPISODE_VERSION
               : SelfPlayReplay::VERSION;
}

std::string Header(std::string_view magic, std::size_t count,
                   std::size_t trailerSize = 0)
{
    const auto available =
        std::string().max_size() - SelfPlayReplay::HEADER_SIZE;

    if (count == 0 || count > std::numeric_limits<std::uint32_t>::max() ||
        trailerSize > available ||
        count > (available - trailerSize) / SelfPlaySample::BYTE_SIZE)
    {
        throw std::invalid_argument("Invalid self-play record count");
    }

    std::string bytes(magic);
    bytes.reserve(SelfPlayReplay::HEADER_SIZE +
                  count * SelfPlaySample::BYTE_SIZE + trailerSize);

    WriteWord(bytes, Version(magic));
    WriteWord(bytes, static_cast<std::uint32_t>(count));

    return bytes;
}

std::vector<SelfPlaySample> ReadSamples(std::string_view& bytes,
                                        std::string_view magic)
{
    if (bytes.size() < SelfPlayReplay::HEADER_SIZE || !bytes.starts_with(magic))
    {
        throw std::invalid_argument("Invalid self-play envelope");
    }

    bytes.remove_prefix(magic.size());

    if (ReadWord(bytes) != Version(magic))
    {
        throw std::invalid_argument("Unsupported self-play envelope version");
    }

    const auto count = ReadWord(bytes);

    if (count == 0 || count > bytes.size() / SelfPlaySample::BYTE_SIZE)
    {
        throw std::invalid_argument("Incomplete self-play records");
    }

    std::vector<SelfPlaySample> samples;
    samples.reserve(count);

    for (std::uint32_t i = 0; i < count; ++i)
    {
        samples.push_back(SelfPlaySample::Deserialize(
            bytes.substr(0, SelfPlaySample::BYTE_SIZE)));
        bytes.remove_prefix(SelfPlaySample::BYTE_SIZE);
    }

    return samples;
}
}  // namespace

SelfPlayReplay::SelfPlayReplay(std::size_t capacity) : m_capacity(capacity)
{
    if (capacity == 0)
    {
        throw std::invalid_argument("Replay capacity must be positive");
    }
}

std::size_t SelfPlayReplay::GetCapacity() const
{
    return m_capacity;
}

std::size_t SelfPlayReplay::GetSize() const
{
    return m_samples.size();
}

std::string SelfPlayReplay::SerializeEpisode(
    const SelfPlayEpisodeResult& episode)
{
    if (episode.evaluation)
    {
        throw std::invalid_argument(
            "Evaluation games cannot enter training replay");
    }

    const auto& outcomes = episode.outcomes;

    if (episode.truncated ||
        !((outcomes[0] == PlayState::WON && outcomes[1] == PlayState::LOST) ||
          (outcomes[0] == PlayState::LOST && outcomes[1] == PlayState::WON) ||
          (outcomes[0] == PlayState::TIED && outcomes[1] == PlayState::TIED)))
    {
        throw std::invalid_argument("Replay requires a completed episode");
    }

    const auto provenance = episode.provenance.ToJson();

    EpisodeProvenance::FromJson(provenance);

    const auto trailer = provenance.dump();
    auto bytes = Header(EPISODE_MAGIC, episode.decisions.size(),
                        trailer.size() + sizeof(std::uint64_t));

    for (const auto& decision : episode.decisions)
    {
        if ((decision.player != PlayerType::PLAYER1 &&
             decision.player != PlayerType::PLAYER2) ||
            decision.actionIndex >= PolicySchema::NUM_ACTIONS ||
            !decision.sample.legalMask[decision.actionIndex])
        {
            throw std::invalid_argument("Invalid self-play decision");
        }

        const auto outcome =
            outcomes[decision.player == PlayerType::PLAYER1 ? 0 : 1];
        const float reward = outcome == PlayState::WON    ? 1.0f
                             : outcome == PlayState::LOST ? -1.0f
                                                          : 0.0f;

        if (decision.sample.outcome != reward)
        {
            throw std::invalid_argument("Inconsistent self-play outcome");
        }

        bytes += decision.sample.Serialize();
    }

    bytes += trailer;
    WriteWord(bytes, Fnv1a64(bytes));

    return bytes;
}

void SelfPlayReplay::AppendEpisode(const SelfPlayEpisodeResult& episode)
{
    AppendEpisode(SerializeEpisode(episode));
}

EpisodeProvenance SelfPlayReplay::AppendEpisode(std::string_view bytes)
{
    const auto episode = bytes;
    const auto samples = ReadSamples(bytes, EPISODE_MAGIC);
    constexpr auto checksumSize = sizeof(std::uint64_t);

    if (bytes.size() < checksumSize)
    {
        throw std::invalid_argument("Missing episode checksum");
    }

    bytes.remove_suffix(checksumSize);

    const auto checksumOffset = episode.size() - checksumSize;
    auto checksum = episode.substr(checksumOffset);

    if (ReadWord<std::uint64_t>(checksum) !=
        Fnv1a64(episode.substr(0, checksumOffset)))
    {
        throw std::invalid_argument("Invalid episode checksum");
    }

    const auto value = nlohmann::json::parse(bytes, nullptr, false);

    if (value.is_discarded() || value.dump() != bytes)
    {
        throw std::invalid_argument("Invalid episode provenance trailer");
    }

    auto provenance = EpisodeProvenance::FromJson(value);
    const auto added = std::min(m_capacity, samples.size());
    const auto retained = std::min(m_samples.size(), m_capacity - added);

    // Commit only after allocations and validation succeed.
    std::deque<SelfPlaySample> next(m_samples.end() - retained,
                                    m_samples.end());
    next.insert(next.end(), samples.end() - added, samples.end());

    m_samples.swap(next);
    return provenance;
}

std::string SelfPlayReplay::SampleBatch(std::size_t batchSize,
                                        std::uint32_t seed) const
{
    if (m_samples.empty())
    {
        throw std::invalid_argument("Cannot sample empty replay");
    }

    auto bytes = Header(BATCH_MAGIC, batchSize);
    std::mt19937 random(seed);
    std::uniform_int_distribution<std::size_t> index(0, m_samples.size() - 1);

    for (std::size_t i = 0; i < batchSize; ++i)
    {
        bytes += m_samples[index(random)].Serialize();
    }

    return bytes;
}

std::vector<SelfPlaySample> SelfPlayReplay::DeserializeBatch(
    std::string_view bytes)
{
    auto samples = ReadSamples(bytes, BATCH_MAGIC);

    if (!bytes.empty())
    {
        throw std::invalid_argument("Trailing self-play batch bytes");
    }

    return samples;
}
}  // namespace RosettaStone::PlayMode
