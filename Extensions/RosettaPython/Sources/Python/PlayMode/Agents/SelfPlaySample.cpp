// Copyright (c) 2026 Chris Ohk

#include <Python/PlayMode/Agents/SelfPlaySample.hpp>
#include <Rosetta/Common/DefaultFloatEnvScope.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlayReplay.hpp>
#include <Rosetta/PlayMode/Agents/SelfPlaySample.hpp>

#include <pybind11/stl.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <numeric>
#include <string_view>
#include <utility>

using RosettaStone::DefaultFloatEnvScope;
using namespace RosettaStone::PlayMode;

namespace
{
template <typename Row, typename Read>
void ReadRow(pybind11::iterator entry, Row& row, Read read)
{
    const auto end = pybind11::iterator::sentinel();

    for (std::size_t i = 0; i < row.size(); ++i, ++entry)
    {
        if (entry == end)
        {
            throw pybind11::type_error("Self-play row is too short");
        }

        row[i] = read(*entry, i);
    }

    if (entry != end)
    {
        throw pybind11::type_error("Self-play row is too long");
    }
}

void CheckScalar(pybind11::handle value)
{
    if (PyFloat_CheckExact(value.ptr()) || PyLong_CheckExact(value.ptr()))
    {
        return;
    }

    if (!PyNumber_Check(value.ptr()) ||
        pybind11::getattr(value, "ndim", pybind11::int_(0)).cast<int>() != 0)
    {
        throw pybind11::type_error("Self-play fields require numeric scalars");
    }

    const auto dtype = pybind11::getattr(value, "dtype", pybind11::none());
    const auto kind = pybind11::getattr(dtype, "kind", pybind11::none());

    if (PyComplex_Check(value.ptr()) ||
        (!kind.is_none() &&
         !std::string_view("biuf").contains(kind.cast<char>())) ||
        pybind11::getattr(dtype, "is_complex", pybind11::bool_(false))
            .cast<bool>())
    {
        throw pybind11::type_error("Self-play fields require real scalars");
    }

    if (!kind.is_none() &&
        pybind11::getattr(value, "mask", pybind11::bool_(false)).cast<bool>())
    {
        throw pybind11::value_error(
            "Self-play fields cannot contain masked scalars");
    }
}

template <typename T>
T ReadInteger(pybind11::handle value)
{
    CheckScalar(value);

    if (!PyIndex_Check(value.ptr()))
    {
        throw pybind11::type_error(
            "Self-play observations and masks require integers");
    }

    const auto integer = PyLong_AsLongLong(value.ptr());

    if (integer == -1 && PyErr_Occurred())
    {
        throw pybind11::error_already_set();
    }

    if (!std::in_range<T>(integer))
    {
        throw pybind11::value_error("Self-play integer is out of range");
    }

    return static_cast<T>(integer);
}

double ReadReal(pybind11::handle value)
{
    CheckScalar(value);

    const auto real = PyFloat_AsDouble(value.ptr());

    if (real == -1 && PyErr_Occurred())
    {
        throw pybind11::error_already_set();
    }

    return real;
}

float ReadProbability(pybind11::handle value, bool legal)
{
    const double number = ReadReal(value);
    const int maximum = legal ? 1 : 0;

    if (!(number >= 0 && number <= maximum) ||
        (!PyFloat_CheckExact(value.ptr()) && !PyLong_CheckExact(value.ptr()) &&
         !(value >= pybind11::int_(0) && value <= pybind11::int_(maximum))))
    {
        throw pybind11::value_error(
            "Invalid self-play probability for this action");
    }

    const auto rounded = static_cast<float>(number);

    if (PyFloat_CheckExact(value.ptr()) || number == rounded)
    {
        return rounded;
    }

    // Only double results at a float midpoint can round the wrong way.
    const bool upward = rounded < number;
    const auto adjacent = std::nextafter(rounded, upward ? 1.0f : 0.0f);

    if (number == std::midpoint<double>(rounded, adjacent))
    {
        pybind11::object midpoint = pybind11::float_(number);
        const auto fromFloat =
            pybind11::getattr(value, "from_float", pybind11::none());

        if (!fromFloat.is_none())
        {
            // Decimal contexts can forbid comparisons with floats.
            midpoint = fromFloat(midpoint);
        }

        if (upward ? value > midpoint : value < midpoint)
        {
            return adjacent;
        }
    }

    return rounded;
}

bool IteratesStoredValues(pybind11::handle entries,
                          const pybind11::tuple& storedIterators)
{
    const auto type = pybind11::type::of(entries);

    for (auto stored : storedIterators)
    {
        if (type.is(stored))
        {
            return true;
        }
    }

    if (!PySeqIter_Check(entries.ptr()) &&
        !Py_IS_TYPE(entries.ptr(), &PyReversed_Type))
    {
        return false;
    }

    // Built-in sequence iterators expose their source in their pickle args.
    const pybind11::tuple state = entries.attr("__reduce__")();
    const pybind11::object source = state[1].cast<pybind11::tuple>()[0];

    if (!PyObject_CheckBuffer(source.ptr()))
    {
        return false;
    }

    const auto getItem = pybind11::getattr(pybind11::type::of(source),
                                           "__getitem__", pybind11::none());

    return Py_IS_TYPE(getItem.ptr(), &PyWrapperDescr_Type) ||
           Py_IS_TYPE(getItem.ptr(), &PyMethodDescr_Type);
}

void ReadPolicy(pybind11::handle policy, SelfPlaySample& sample,
                const pybind11::tuple& storedIterators)
{
    auto entries = pybind11::iter(policy);
    const auto read = [&sample](pybind11::handle value, std::size_t i) {
        return ReadProbability(value, sample.legalMask[i] != 0);
    };

    // Native float buffers may widen a stored subnormal in next().
    if (IteratesStoredValues(entries, storedIterators))
    {
        const DefaultFloatEnvScope environment;
        ReadRow(std::move(entries), sample.policyTarget, read);
        return;
    }

    // Advance user iterators in the caller's environment, converting each
    // yielded value immediately.
    ReadRow(std::move(entries), sample.policyTarget,
            [&read](pybind11::handle value, std::size_t i) {
                const DefaultFloatEnvScope environment;
                return read(value, i);
            });
}

float ReadOutcome(pybind11::handle value)
{
    const DefaultFloatEnvScope environment;
    const double number = ReadReal(value);

    if ((number != -1 && number != 0 && number != 1) ||
        !value.equal(pybind11::int_(static_cast<int>(number))))
    {
        throw pybind11::value_error("Self-play outcome must be -1, 0 or +1");
    }

    return static_cast<float>(number);
}
}  // namespace

void AddSelfPlaySample(pybind11::module& m)
{
    m.def(
        "sample_matchup",
        [](const std::vector<std::string>& deckIDs, const pybind11::int_& seed,
           const pybind11::int_& index, bool allowMirrors) {
            if (PyBool_Check(seed.ptr()) || PyBool_Check(index.ptr()))
            {
                throw pybind11::type_error(
                    "Matchup seed and index cannot be booleans");
            }

            const MatchupSampling sampling{ deckIDs,
                                            ReadInteger<std::uint32_t>(seed),
                                            allowMirrors };
            const auto decks =
                sampling.Sample(ReadInteger<std::uint32_t>(index));
            return pybind11::make_tuple(decks.player1DeckID,
                                        decks.player2DeckID);
        },
        pybind11::arg("deck_ids").noconvert(), pybind11::arg("seed"),
        pybind11::arg("index"),
        pybind11::arg("allow_mirrors").noconvert() = true);

    pybind11::class_<SelfPlayReplay>(m, "SelfPlayReplay")
        .def(pybind11::init<std::size_t>(), pybind11::arg("capacity"))
        .def_property_readonly("capacity", &SelfPlayReplay::GetCapacity)
        .def("__len__", &SelfPlayReplay::GetSize)
        .def(
            "append_episode",
            [](SelfPlayReplay& replay, const pybind11::bytes& bytes) {
                const auto provenance =
                    replay.AppendEpisode(static_cast<std::string>(bytes));
                return pybind11::module_::import("json").attr("loads")(
                    provenance.ToJson().dump());
            },
            pybind11::arg("data"))
        .def(
            "sample_batch",
            [](const SelfPlayReplay& replay, std::size_t batchSize,
               std::uint32_t seed) {
                return pybind11::bytes(replay.SampleBatch(batchSize, seed));
            },
            pybind11::arg("batch_size"), pybind11::arg("seed"));

    const auto array = pybind11::module_::import("array").attr("array")("f");
    const auto storedIterators = pybind11::make_tuple(
        pybind11::type::of(pybind11::iter(pybind11::list())),
        pybind11::type::of(pybind11::iter(pybind11::tuple())),
        pybind11::type::of(pybind11::iter(array)),
        pybind11::type::of(pybind11::iter(pybind11::memoryview(array))));

    m.def(
        "serialize_self_play_sample",
        [storedIterators](pybind11::handle observation,
                          pybind11::handle legalMask, pybind11::handle policy,
                          pybind11::handle outcome) {
            SelfPlaySample sample;

            ReadRow(pybind11::iter(observation), sample.observation,
                    [](pybind11::handle value, std::size_t) {
                        return ReadInteger<std::int32_t>(value);
                    });
            ReadRow(pybind11::iter(legalMask), sample.legalMask,
                    [](pybind11::handle value, std::size_t) {
                        return ReadInteger<std::uint8_t>(value);
                    });
            ReadPolicy(policy, sample, storedIterators);

            sample.outcome = ReadOutcome(outcome);
            return pybind11::bytes(sample.Serialize());
        },
        pybind11::arg("observation"), pybind11::arg("legal_mask"),
        pybind11::arg("policy_target"), pybind11::arg("outcome"));
    m.def(
        "deserialize_self_play_sample",
        [](const pybind11::bytes& data) {
            const auto sample = SelfPlaySample::Deserialize(data);
            return pybind11::make_tuple(sample.observation, sample.legalMask,
                                        sample.policyTarget, sample.outcome);
        },
        pybind11::arg("data"), pybind11::call_guard<DefaultFloatEnvScope>());
}
