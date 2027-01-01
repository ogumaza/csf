// SPDX-License-Identifier: MIT

#include "rip/rip.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ntdlib/cafe/snd/effect_setup.h"
#include "ntdlib/cafe/snd/engine.h"
#include "ntdlib/cafe/snd/game_effects.h"
#include "ntdlib/cafe/snd/known_archives.h"
#include "ntdlib/cafe/snd/length_model.h"
#include "ntdlib/cafe/snd/sequence.h"
#include "ntdlib/cafe/snd/sequence_starts.h"
#include "ntdlib/nwsnd/length_model.h"
#include "ntdlib/rip/archive.h"
#include "ntdlib/sar/formats.h"
#include "xsflib/binary.h"
#include "xsflib/psf/psf.h"
#include "xsflib/rip/length.h"
#include "xsflib/sha1.h"

#include "csf/format.h"
#include "csf/model.h"
#include "csf/ntdlib_cafe.h"
#include "csf/sar.h"
#include "game/game_driver.h"
#include "game/nwsnd_driver.h"
#include "title/title.h"

namespace csf::rip
{
namespace
{

// Measures a sequence on the model, set up for `settings`, with `variables` and `track_volumes` set before its first
// tick (ntdlib::nwsnd::MeasureSequence). The default rules fit the model: frames of 3 ms, and a frame's commands sound
// from the next frame on.
std::optional<Timing> MeasureSequence(const fsar::SoundArchive& archive, const ArchiveDescriptor& settings,
                                      uint32_t sound_index, const xsflib::psf::Variables& variables,
                                      const ntdlib::rip::TrackVolumes& track_volumes, xsflib::rip::Limit limit)
{
    const auto make_model = [&archive, &settings, sound_index]
    {
        return std::make_unique<nwsnd::ArchiveModel>(archive, EngineOptionsFor(settings, sound_index));
    };
    const auto start = [sound_index, &variables, &track_volumes](nwsnd::ArchiveModel& model)
    {
        nwsnd::SequenceSoundPlayer* player = model.engine->StartSequence(sound_index);
        if (player)
        {
            SetVariables(*player, *model.engine, variables);
            player->SetTrackVolumes(track_volumes);
        }

        return player;
    };

    return ntdlib::nwsnd::MeasureSequence<ntdlib::cafe::snd::LengthConsole>(make_model, start,
                                                                            xsflib::rip::LengthRules{}, {}, limit);
}

// Animal Crossing: amiibo Festival (USA), the reference game. It has a driver profile and an effect profile.
constexpr GameRelease kAmiiboFestival = {"Animal Crossing: amiibo Festival", 0x00050000101C6400,
                                         "4686cf8a1253f8d58996cf665731729c8c83e368"};

// Mario Party 10 (USA). It has a driver profile and an effect profile. It rips in archive mode by default: 4,802 of its
// 6,008 sequences and its music's SQ_BGM_MENU send to the reverb on aux A, and game mode plays no effects.
constexpr GameRelease kMarioParty10 = {"Mario Party 10", 0x0005000010162D00,
                                       "778ec07148c29eb0861208358f92ba68f917b95c"};

// Wii Party U (USA, Rev 1). It has an effect profile.
constexpr GameRelease kWiiPartyU = {"Wii Party U", 0x0005000010137D00, "9d56d615edcafcd0e610a2426e0c66e79718cdcd"};

// Nintendo Land (USA). It has an effect profile.
constexpr GameRelease kNintendoLand = {"Nintendo Land", 0x0005000010102000, "bad9b52f7d4314a17144c353b0fa5ed84dbeffa8"};

// amiibo Festival's nw::snd ends each read of a file in a sound archive on a multiple of 32 bytes from the archive's
// start, or at the archive's end.
constexpr std::size_t kReadAlignment = 32;

// The copy of the sound archive `archive` that a game-mode library holds for the sequences at `sounds`. When the driver
// opens the archive, amiibo Festival's nw::snd reads the archive's first 256 bytes, its INFO block and its STRG block.
// To load a sequence, LoadData reads the sequence's file, the files of its banks and the files of the wave archives
// that the banks name. Each read starts at the place that the file table gives. The copy keeps all those bytes in their
// places, with zeros in place of the FILE block's other bytes (ntdlib::rip::KeepLoadedFiles). The game therefore reads
// the same bytes as from the whole archive. LoadedArchive returns the whole archive when the archive can't be read or
// one of `sounds` isn't a sequence.
std::vector<uint8_t> LoadedArchive(const std::vector<uint8_t>& archive, std::span<const uint32_t> sounds)
{
    try
    {
        const fsar::SoundArchive read = fsar::SoundArchive::Load(archive, kSarOptions);
        if (std::optional<std::vector<uint8_t>> copy = ntdlib::rip::KeepLoadedFiles(read, sounds, kReadAlignment))
        {
            return std::move(*copy);
        }
    }
    catch (const xsflib::FormatError&)
    {
        // A damaged archive goes into the library whole.
    }

    return archive;
}

} // namespace

const std::vector<GameProfile>& KnownProfiles()
{
    static const std::vector<GameProfile> kProfiles = {
        // Animal Crossing: amiibo Festival.
        {kAmiiboFestival, &game::AmiiboFestival, game::kAmiiboFestivalVoices},
        // Mario Party 10.
        {kMarioParty10, &game::MarioParty10, game::kMarioParty10Voices, true},
    };
    return kProfiles;
}

std::optional<std::string> ExecutableSha1(const title::GameFiles& game)
{
    std::vector<uint8_t> executable;
    if (!game.read_file || !game.read_file(game.ExecutablePath(), executable))
    {
        return std::nullopt;
    }

    return xsflib::Sha1::Hex(xsflib::Sha1::Of(executable));
}

GameIdentity IdentityOf(const title::GameFiles& game)
{
    return {game.title_id, game.foreign_title_id, ExecutableSha1(game)};
}

const GameProfile* FindProfile(const GameIdentity& game)
{
    return FindKnownGame(KnownProfiles(), game);
}

ArchiveDescriptor GameSettings(const title::GameFiles& game, const GameProfile* profile)
{
    ArchiveDescriptor settings;
    settings.sdk_version = game.sdk_version;
    if (profile)
    {
        settings.voice_count = profile->voice_count;
        settings.ax_settings = profile->profile().ax_settings;
    }

    return settings;
}

namespace
{

// The effects of the game whose archive has the SHA-1 `archive_sha1`, from ntdlib's table of the games' effects. The
// table cites each game's set-up.
std::vector<nwsnd::EffectSetup> EffectsOfGame(std::string_view archive_sha1)
{
    const nwsnd::GameEffects* effects = nwsnd::FindGameEffects(archive_sha1);
    return effects ? effects->setups : std::vector<nwsnd::EffectSetup>();
}

const std::vector<EffectProfile>& KnownEffectProfiles()
{
    static const std::vector<EffectProfile> kProfiles = {
        {kAmiiboFestival, EffectsOfGame(nwsnd::kAmiiboFestivalSha1)},
        {kMarioParty10, EffectsOfGame(nwsnd::kMarioParty10Sha1)},
        {kWiiPartyU, EffectsOfGame(nwsnd::kWiiPartyUSha1)},
        {kNintendoLand, EffectsOfGame(nwsnd::kNintendoLandSha1)},
    };
    return kProfiles;
}

} // namespace

const EffectProfile* FindEffectProfile(const GameIdentity& game)
{
    return FindKnownGame(KnownEffectProfiles(), game);
}

namespace
{

// Wii Party U's theme of the score game. Variable 0 holds the level of the player's score. At
// -1, as nw::snd starts it, the theme plays its first layers. A rip holds that start as a variant too, before the three
// levels (docs/csf.md, "Archive mode").
constexpr std::string_view kScoreTheme = "SEQ_BGM_NPG006_THEMA";

// `values` by their numbers in the csf_var tag. A track's variable i is TrackVariableKey(track, 32 + i).
xsflib::psf::Variables VariablesOf(const ntdlib::cafe::snd::SequenceVariables& values)
{
    using ntdlib::cafe::snd::SequenceVariable;
    xsflib::psf::Variables variables;
    for (const SequenceVariable& value : values)
    {
        if (value.index == SequenceVariable::kNone)
        {
            continue;
        }

        variables[value.track == SequenceVariable::kNoTrack
                      ? value.index
                      : TrackVariableKey(value.track, kMaxVariables + value.index)] = value.value;
    }

    return variables;
}

} // namespace

std::vector<xsflib::psf::Variables> VariantsOf(std::string_view archive_sha1, std::string_view label)
{
    std::vector<xsflib::psf::Variables> variants;
    const xsflib::psf::Variables start = VariablesOf(ntdlib::cafe::snd::StartOfSequence(archive_sha1, label).variables);
    if (!start.empty())
    {
        variants.push_back(start);
    }
    else if (archive_sha1 == nwsnd::kWiiPartyUSha1 && label == kScoreTheme)
    {
        variants.push_back({{0, -1}});
    }

    for (const ntdlib::cafe::snd::SequenceArrangement& state :
         ntdlib::cafe::snd::SequenceArrangements(archive_sha1, label))
    {
        if (xsflib::psf::Variables later = VariablesOf(state.variables); !later.empty())
        {
            variants.push_back(std::move(later));
        }
    }

    return variants;
}

std::optional<std::string> ForeignArchive(std::string_view head)
{
    using ntdlib::sar::SoundArchiveKind;
    const SoundArchiveKind kind = ntdlib::sar::SoundArchiveKindOf(head);
    if (kind == SoundArchiveKind::kOther || kind == SoundArchiveKind::kFsarBig ||
        kind == SoundArchiveKind::kFsarUnknown)
    {
        return std::nullopt;
    }

    return std::string(ntdlib::sar::SoundArchiveKindName(kind));
}

std::vector<uint8_t> BuildLibrary(const FileChunk& executable, const FileChunk& archive,
                                  std::span<const uint32_t> sounds, const game::NwSndProfile& profile, const Tags& tags)
{
    // Version 2: the profile contains the variables' writers. A version 1 profile has none.
    ProcessDescriptor descriptor;
    descriptor.version = ProcessDescriptor::kVersion2;
    descriptor.driver = static_cast<uint32_t>(GameDriverKind::kNwSnd);
    descriptor.executable_path = executable.path;
    descriptor.archive_path = archive.path;
    descriptor.profile = game::ProfileWords(profile);

    // The archive holds only the files that the sounds play.
    const std::vector<uint8_t> loaded = LoadedArchive(archive.data, sounds);
    ProgramBuilder program;
    program.AddFileRef(executable.path, executable.data);
    program.AddFileRef(archive.path, loaded);

    return program.WritePsf(kPsfVersionCsf, descriptor.Serialize(), tags);
}

struct LengthAnalyzer::Impl
{
    fsar::SoundArchive archive;
    ArchiveDescriptor settings;
};

LengthAnalyzer::LengthAnalyzer(fsar::SoundArchive archive, ArchiveDescriptor settings)
    : impl_(std::make_unique<Impl>(Impl{std::move(archive), std::move(settings)}))
{
}

LengthAnalyzer::~LengthAnalyzer() = default;

std::optional<Timing> LengthAnalyzer::Analyze(uint32_t sound_index, const xsflib::psf::Variables& variables,
                                              const ntdlib::rip::TrackVolumes& track_volumes,
                                              xsflib::rip::Limit limit) const
{
    const auto measure = [this, sound_index, &variables, &track_volumes, limit]
    {
        return MeasureSequence(impl_->archive, impl_->settings, sound_index, variables, track_volumes, limit);
    };
    return xsflib::rip::TryMeasure(measure);
}

} // namespace csf::rip
