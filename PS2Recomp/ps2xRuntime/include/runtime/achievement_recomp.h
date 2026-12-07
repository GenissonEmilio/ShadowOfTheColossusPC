#pragma once

#include <string_view>

namespace ps2x::achievements
{
    void startExternal();
    void stopExternal();
    void pollExternal();
    bool externalQuiet();

    void reportExternal(std::string_view id, bool casual);
    void markExternalSaveLoaded();
    void markExternalCasual(const char *reason);

#if defined(__ANDROID__)
    // Supplied by the activity before starting the guest.
    void setAndroidExternalSession(std::string_view session);
#endif
}
