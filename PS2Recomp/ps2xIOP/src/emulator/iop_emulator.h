#pragma once

#include "ps2x/iop/iop_host.h"
#include "ps2x/iop/iop_types.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ps2x::iop::detail
{
    class IopEmulator
    {
    public:
        explicit IopEmulator(IopHost &host);
        ~IopEmulator();

        IopEmulator(const IopEmulator &) = delete;
        IopEmulator &operator=(const IopEmulator &) = delete;

        void reset();
        // Same-core native SG2 snapshots. Full emulated IOP CPU/SPU2 state is
        // not supported; capture/restore explicitly reject that configuration.
        bool captureState(std::vector<uint8_t> &out, std::string &error) const;
        bool validateState(const std::vector<uint8_t> &data, std::string &error) const;
        bool restoreState(const std::vector<uint8_t> &data, std::string &error);
        [[nodiscard]] ModuleLoadResult loadModule(std::string_view path, const void *arguments, uint32_t argumentSize);
        [[nodiscard]] ModuleLoadResult loadModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize);
        [[nodiscard]] bool stopModule(int32_t moduleId, int32_t *result);
        void runEeCycles(uint64_t eeCycles) noexcept;
        // Interleaved stereo 48 kHz frames produced by the SPU2 (any thread).
        size_t readAudio(int16_t *destination, size_t frames) noexcept;
        size_t readAudio(int16_t *destination, size_t frames, AudioDeviceTiming timing) noexcept;
        void finishAudioDeviceBuffer() noexcept;
        [[nodiscard]] RpcResult handleRpc(const RpcRequest &request);
        // From now on no IOP code runs (threads, interrupts, RPC servers);
        // the clock goes on for the native mixer.
        void haltCpu() noexcept;
        // RPC servers answered on the host (the native sound driver).
        [[nodiscard]] bool servesNatively(uint32_t sid) const noexcept;
        [[nodiscard]] bool hasRpcServer(uint32_t sid) const noexcept;
        void onSifTransfer(const SifTransfer &transfer);

        [[nodiscard]] uint32_t allocateMemory(uint32_t size, uint32_t alignment = 16u);
        [[nodiscard]] bool freeMemory(uint32_t address);
        [[nodiscard]] bool readMemory(uint32_t address, void *destination, size_t size) const;
        [[nodiscard]] bool writeMemory(uint32_t address, const void *source, size_t size);
        [[nodiscard]] bool zeroMemory(uint32_t address, size_t size);
        [[nodiscard]] bool isMemoryRange(uint32_t address, size_t size) const;

        [[nodiscard]] uint64_t cycles() const noexcept;
        [[nodiscard]] uint64_t instructions() const noexcept;
        [[nodiscard]] uint32_t loadedModuleCount() const noexcept;
        [[nodiscard]] uint32_t threadCount() const noexcept;
        [[nodiscard]] uint32_t rpcServerCount() const noexcept;

    private:
        class Impl;
        std::unique_ptr<Impl> m_impl;
        bool stateSupported(std::string &error) const;
        bool decodeState(const std::vector<uint8_t> &data, bool apply, std::string &error);
    };
}
