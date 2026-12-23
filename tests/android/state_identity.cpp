#include "android_state_archive.h"

#include <iostream>

namespace
{
    using namespace ps2state::android;
    constexpr uint32_t Schema = 0x31504353; // SCP1

    bool verify(const std::vector<uint8_t> &bytes, uint32_t version, const DiscIdentity &disc)
    {
        ps2state::Reader reader(bytes);
        return verifyIdentity(reader, version, Schema, disc) && reader.finish();
    }

    bool verifyLegacyIdentity()
    {
        for (const uint8_t value : {0x12, 0x34})
        {
            ps2state::Writer legacy;
            legacy.vector(std::vector<uint8_t>(20, value)); // SHA-1 GNU build ID
            legacy.pod(LegacyDisc.boot.crc);
            if (!verify(legacy.data, LegacyFileVersion, LegacyDisc))
                return false;

            // A matching boot CRC is insufficient for a different guest module.
            auto wrongDisc = LegacyDisc;
            wrongDisc.modules[0].crc ^= 1;
            if (verify(legacy.data, LegacyFileVersion, wrongDisc))
                return false;

            auto wrongBoot = legacy.data;
            wrongBoot.back() ^= 1;
            if (verify(wrongBoot, LegacyFileVersion, LegacyDisc))
                return false;
            legacy.data.pop_back();
            if (verify(legacy.data, LegacyFileVersion, LegacyDisc))
                return false;
        }

        for (const size_t size : {MinBuildIdBytes - 1, MaxBuildIdBytes + 1})
        {
            ps2state::Writer legacy;
            legacy.vector(std::vector<uint8_t>(size, 0x12));
            legacy.pod(LegacyDisc.boot.crc);
            if (verify(legacy.data, LegacyFileVersion, LegacyDisc))
                return false;
        }
        return true;
    }

    bool verifyCurrentIdentity()
    {
        ps2state::Writer archive;
        if (!writeIdentity(archive, Schema, LegacyDisc) || !verify(archive.data, FileVersion, LegacyDisc))
            return false;

        auto wrongDisc = LegacyDisc;
        ++wrongDisc.boot.size;
        if (verify(archive.data, FileVersion, wrongDisc))
            return false;
        wrongDisc = LegacyDisc;
        ++wrongDisc.nicoSize;
        if (verify(archive.data, FileVersion, wrongDisc))
            return false;

        for (const size_t offset : {size_t{0}, sizeof(uint32_t)})
        {
            auto wrongHeader = archive.data;
            wrongHeader[offset] ^= 1; // ABI or machine schema
            if (verify(wrongHeader, FileVersion, LegacyDisc))
                return false;
        }
        return !verify(archive.data, FileVersion + 1, LegacyDisc);
    }
}

int main()
{
    if (!verifyLegacyIdentity() || !verifyCurrentIdentity())
    {
        std::cerr << "Android state identity validation failed\n";
        return 1;
    }
    std::cout << "PASS: Android v2/v3 state identity, disc revision, ABI and malformed header checks\n";
}
