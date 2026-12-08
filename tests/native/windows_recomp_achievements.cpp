#include "runtime/achievement_recomp.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

namespace
{
    namespace achievements = ps2x::achievements;
    using namespace std::chrono_literals;

    void queueEvent(std::string &expected, const std::string &id, bool casual = false)
    {
        achievements::reportExternal(id, casual);
        expected += "{\"t\":\"event\",\"name\":\"" + id + "\",\"frame\":0}\n";
    }

    bool checkPipe(bool slowReader)
    {
        const std::string name = R"(\\.\pipe\RecompLauncher-test-)" + std::to_string(GetCurrentProcessId());
        const HANDLE server = CreateNamedPipeA(name.c_str(), PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr);
        if (server == INVALID_HANDLE_VALUE)
        {
            std::fprintf(stderr, "Could not create the fixture pipe (%lu)\n", GetLastError());
            return false;
        }

        _putenv_s("RL_SESSION", name.c_str());
        achievements::startExternal();
        DWORD available = 0;
        if (!PeekNamedPipe(server, nullptr, 0, nullptr, &available, nullptr) || available == 0)
        {
            std::fprintf(stderr, "The achievement bridge did not send hello\n");
            achievements::stopExternal();
            CloseHandle(server);
            return false;
        }

        std::string expected = "{\"t\":\"hello\",\"sdk\":1,\"console\":\"ps2\",\"memory\":false,\"game\":\"shadowofthecolossuspc\"}\n";
        if (slowReader)
        {
            // Fill the pipe so part of the queue must wait for the reader.
            for (int i = 0; i < 128; ++i)
                queueEvent(expected, std::string(60, 'a') + std::to_string(i));
        }
        else
        {
            for (int i = 1; i <= 16; ++i)
                queueEvent(expected, (i < 10 ? "colossus_0" : "colossus_") + std::to_string(i));
            achievements::markExternalSaveLoaded();
            expected += "{\"t\":\"save_loaded\",\"frame\":0}\n";
            achievements::markExternalCasual("save_state");
            expected += "{\"t\":\"casual\",\"reason\":\"save_state\"}\n";
            queueEvent(expected, "campaign_complete", true);
        }

        std::string received;
        std::thread reader([&] {
            if (slowReader)
                std::this_thread::sleep_for(80ms);
            char buffer[4096];
            DWORD count = 0;
            while (ReadFile(server, buffer, sizeof(buffer), &count, nullptr))
                received.append(buffer, count);
        });
        achievements::stopExternal();
        reader.join();
        CloseHandle(server);
        if (received == expected)
            return true;
        std::fprintf(stderr, "%s reader received %zu bytes; expected %zu\n",
            slowReader ? "Slow" : "Regular", received.size(), expected.size());
        return false;
    }
}

int main()
{
    if (!checkPipe(false) || !checkPipe(true))
        return 1;
    std::puts("RecompLauncher pipe delivered 17 campaign events and drained the final queue");
    return 0;
}
