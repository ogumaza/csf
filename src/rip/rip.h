// SPDX-License-Identifier: MIT

// CSF ripper: builds a .csflib for one of a game's sound archives and one .minicsf per sequence, in game mode (the
// game's code, for games with a driver profile) or archive mode (a sound archive played by CSF's model of the SDK's
// sound library), and works out how long each sequence plays.

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ntdlib/cafe/snd/effect_setup.h"
#include "ntdlib/rip/archive.h"
#include "xsflib/psf/psf.h"
#include "xsflib/rip/length.h"

#include "csf/format.h"
#include "csf/ntdlib_cafe.h"
#include "csf/sar.h"
#include "game/nwsnd_driver.h"
#include "title/title.h"

namespace csf::rip
{

// The SHA-1 of the game's executable, in lowercase hexadecimal, or nothing if it can't be read.
std::optional<std::string> ExecutableSha1(const title::GameFiles& game);

// What the ripper's tables find a game by: its title IDs (title::GameFiles) and the SHA-1 of its executable
// (ExecutableSha1).
struct GameIdentity
{
    uint64_t title_id = 0;
    uint64_t foreign_title_id = 0;
    std::optional<std::string> executable_sha1;
};

// The identity of `game`. It reads and hashes the executable once, for every lookup of a rip.
GameIdentity IdentityOf(const title::GameFiles& game);

// One release of one game, as the ripper's tables name it: the game's name, its title ID, and the SHA-1 of its
// executable in lowercase hexadecimal. The SHA-1 identifies the release.
struct GameRelease
{
    const char* name;
    uint64_t title_id;
    const char* executable_sha1;
};

// The entry of `known` for the game's title and executable, or nullptr. Each entry gives its GameRelease as `release`.
// A game whose folder holds another title's XML files has no known title (title::GameFiles::foreign_title_id). Such a
// game is found by its executable alone.
template <typename Known>
const Known* FindKnownGame(const std::vector<Known>& known, const GameIdentity& game)
{
    for (const Known& entry : known)
    {
        const bool same_title = game.title_id == entry.release.title_id || game.foreign_title_id != 0;
        if (game.executable_sha1 && same_title && *game.executable_sha1 == entry.release.executable_sha1)
        {
            return &entry;
        }
    }

    return nullptr;
}

// A game that game mode can drive: the release, the driver's profile, and the voice count that the game gives nw::snd.
// Archive-mode rips of the game's archives take that voice count. Game mode plays no effects. A rip of a game whose
// effects reach what it plays takes archive mode (archive_by_default) unless --mode asks for game mode.
struct GameProfile
{
    GameRelease release;
    const game::NwSndProfile& (*profile)();
    uint32_t voice_count;
    bool archive_by_default = false;
};

const std::vector<GameProfile>& KnownProfiles();

// The profile for a game, by its title ID and the SHA-1 of its executable, or nullptr if it has none. A game whose
// title isn't known is found by the SHA-1 alone.
const GameProfile* FindProfile(const GameIdentity& game);

// The archive descriptor's settings for the rips of `game`'s sound archives: the game's SDK version and, with a driver
// profile, the voice count and AX's settings that the game gives nw::snd. An archive-mode rip adds the effects of the
// game's effect profile (FindEffectProfile).
ArchiveDescriptor GameSettings(const title::GameFiles& game, const GameProfile* profile);

// The effects that a game puts on its aux buses, for archive-mode rips of its sound archives (docs/csf.md, "Effects"):
// the release, and the effects in the order that the game appends them, from ntdlib's table of the games' effects
// (ntdlib/cafe/snd/game_effects.h).
struct EffectProfile
{
    GameRelease release;
    std::vector<nwsnd::EffectSetup> effects;
};

// The effect profile for a game, by its title ID and the SHA-1 of its executable, or nullptr if it has none. A game
// whose title isn't known is found by the SHA-1 alone.
const EffectProfile* FindEffectProfile(const GameIdentity& game);

// The variants of the sequence `label` of the sound archive whose SHA-1 is `archive_sha1`, in 40 lowercase hex digits,
// by their numbers in the csf_var tag: the variables that the game sets as it starts the sequence, when it sets any,
// then those of each later state. None for a sequence that waits for no variables. ntdlib's lists of sequence starts
// give them (ntdlib/cafe/snd/sequence_starts.h). A rip of a listed archive plays each variant, whatever game or folder
// the archive comes from (docs/csf.md, "Archive mode").
std::vector<xsflib::psf::Variables> VariantsOf(std::string_view archive_sha1, std::string_view label);

// What another console's sound archive is, from the file's first bytes, in ntdlib's words
// (ntdlib::sar::SoundArchiveKindName): "a 3DS sound archive (CSAR)", "a Wii sound archive (RSAR)", "a DS sound archive
// (SDAT)" or "a Switch sound archive (little-endian FSAR)". Nothing for a Wii U sound archive, an FSAR without a byte
// order mark or any other file. The Switch's archives are FSAR files too. Every number in them is little-endian. So are
// the arguments in their sequences' bytecode. The model reads the Wii U's big-endian archives only.
std::optional<std::string> ForeignArchive(std::string_view head);

// Game mode: a .csflib holding the game's executable and the sound archive, by their paths in the title, for the
// sequences at `sounds`, by their indices in the archive. In the library's copy of the archive, only the files that
// those sequences play keep their bytes. The rest of the FILE block is zeros. The game reads the same bytes in the same
// places (see LoadedArchive in rip.cpp). The .csflib has a version 2 process descriptor containing the driver's
// profile.
std::vector<uint8_t> BuildLibrary(const FileChunk& executable, const FileChunk& archive,
                                  std::span<const uint32_t> sounds, const game::NwSndProfile& profile,
                                  const Tags& tags);

// CSF's types for the libraries and minis that a rip writes in archive mode or either mode (ntdlib::rip's
// BuildArchiveLibrary and BuildMini). An archive-mode library holds the sound archive and the group files that its
// sequences require, with an archive descriptor.
struct RipFormat
{
    using ProgramBuilder = csf::ProgramBuilder;
    using ArchiveDescriptor = csf::ArchiveDescriptor;
    using FileChunk = csf::FileChunk;

    static constexpr uint8_t kPsfVersion = kPsfVersionCsf;
};

// A sequence's length and fade in milliseconds, and whether it never makes a sound (xsflib::rip).
using Timing = ntdlib::rip::Timing;

// Works out how long sequences play by running them on archive mode's model of nw::snd and AX (ntdlib's cafe module),
// set up as the player sets it up for a rip's descriptor (csf/model.h). Analyze can be called from several threads at
// once.
class LengthAnalyzer
{
public:
    // `archive` is the sound archive, with the group files that it requires added. The model plays it with the voice
    // count, AX's settings and the effects of `settings`, the descriptor that the rip gets. A sequence with effects
    // plays on while they ring.
    explicit LengthAnalyzer(fsar::SoundArchive archive, ArchiveDescriptor settings = {});

    ~LengthAnalyzer();

    // The timing follows xsflib's rules (xsflib::rip::MeasureLength). A looping sequence plays its loop twice, then
    // fades out over 7 s. Any other sequence ends at its last sound, or where it falls silent for good. No sequence
    // runs for more than 600 s, or 3,600 s with the long limit. The rip gives music the long limit. A sequence at the
    // limit gets 600 s and the fade. A sequence that never makes a sound is marked silent. The sequence plays with
    // `variables` set before its first tick, as the player sets them (csf::SetVariables). Its tracks play at
    // `track_volumes`. The game's code gives them those volumes as it starts the sound
    // (SequenceSoundPlayer::SetTrackVolumes). Returns nullopt when the length can't be worked out (and then no length
    // tag is written). Throws std::bad_alloc when memory runs out.
    std::optional<Timing> Analyze(uint32_t sound_index, const xsflib::psf::Variables& variables = {},
                                  const ntdlib::rip::TrackVolumes& track_volumes = ntdlib::rip::kFullTrackVolumes,
                                  xsflib::rip::Limit limit = xsflib::rip::Limit::kDefault) const;

private:
    struct Impl;

    std::unique_ptr<Impl> impl_;
};

} // namespace csf::rip
