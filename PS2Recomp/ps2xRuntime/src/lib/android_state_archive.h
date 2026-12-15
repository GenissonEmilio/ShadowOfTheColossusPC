#pragma once

#include "runtime/android_state_identity.h"
#include <array>

namespace ps2state::android
{
    inline constexpr uint32_t LegacyFileVersion = 2;
    inline constexpr uint32_t FileVersion = 3;
    // Little-endian Android ARM64 with the original SCP1 raw state layouts.
    inline constexpr uint32_t Arm64StateAbi = 0x31343641; // A641
#if defined(__aarch64__)
    inline constexpr bool RuntimeSupportsArchive = true;
#else
    inline constexpr bool RuntimeSupportsArchive = false;
#endif

    struct FileFingerprint
    {
        uint64_t size = 0;
        uint32_t crc = 0;
        bool operator==(const FileFingerprint &) const = default;
    };

    inline constexpr std::array ModuleFiles{"KERNEL.XFF", "MANAGER.XFF", "GAMECORE.XFF"};

    struct DiscIdentity
    {
        FileFingerprint boot;
        std::array<FileFingerprint, ModuleFiles.size()> modules{};
        uint64_t nicoSize = 0;
        bool operator==(const DiscIdentity &) const = default;
    };

    // The stock SCUS-97472 inputs verified by the released Android preparation
    // kit. The old header contains only the boot CRC, so restrict its reader to
    // this known revision. Current saves bind to the full guest code identity.
    inline constexpr DiscIdentity LegacyDisc{
        {242940, 0xd1731443u},
        {{{415908, 0x281a6cf1u}, {1650876, 0xc369140du}, {2141864, 0xd04bac85u}}},
        2667340678ull
    };

    template<class Archive, class Identity>
    bool archiveDiscIdentity(Archive &archive, Identity &disc)
    {
        if (!archive.pod(disc.boot.size) || !archive.pod(disc.boot.crc))
            return false;
        for (auto &module : disc.modules)
            if (!archive.pod(module.size) || !archive.pod(module.crc))
                return false;
        return archive.pod(disc.nicoSize);
    }

    inline bool writeIdentity(Writer &writer, uint32_t schema, const DiscIdentity &disc)
    {
        return writer.pod(Arm64StateAbi) && writer.pod(schema) && archiveDiscIdentity(writer, disc);
    }

    inline bool verifyIdentity(Reader &reader, uint32_t version, uint32_t schema, const DiscIdentity &current)
    {
        if (version == LegacyFileVersion)
        {
            uint32_t buildIdSize = 0, bootCrc = 0;
            if (!reader.pod(buildIdSize))
                return false;
            if (buildIdSize < MinBuildIdBytes || buildIdSize > MaxBuildIdBytes)
                return reader.fail("Identificador inválido no estado antigo do Android.");
            // The v2 build ID varies with every on-device link and only defines
            // the location of the remaining header fields. The caller still
            // checks SCP1, the payload CRC and every component before restore.
            if (!reader.skip(buildIdSize) || !reader.pod(bootCrc))
                return false;
            return (current == LegacyDisc && bootCrc == current.boot.crc) ||
                reader.fail("Este estado pertence a outra edição do jogo.");
        }
        if (version != FileVersion)
            return reader.fail("Formato de estado incompatível.");

        uint32_t abi = 0, savedSchema = 0;
        if (!reader.pod(abi) || !reader.pod(savedSchema))
            return false;
        if (abi != Arm64StateAbi || savedSchema != schema)
            return reader.fail("Esquema de estado incompatível.");
        DiscIdentity saved;
        if (!archiveDiscIdentity(reader, saved))
            return false;
        return saved == current || reader.fail("Este estado pertence a outra edição do jogo.");
    }
}
