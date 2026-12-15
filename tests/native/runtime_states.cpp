// Coordinator/file-format integration with the REAL runtime subsystems.
// No ROM, window, GPU context, personal card, or game input is used. Only the
// game-specific native hook is a small synthetic state owner; GL history has
// its own real-renderer fixture. Requests use the production queue and run on
// the bound executor, outside guest execution, as the dispatcher would call it.
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "ps2_stubs.h"
#include "runtime/ee_scheduler.h"
#include "runtime/gs/gs_async_backend.h"
#include "runtime/native_renderer.h"
#include "runtime/ps2_stats.h"
#include "runtime/save_state_archive.h"
#include "runtime/state_manager.h"
#include "ps2x/iop/iop_subsystem.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <memory>
#include <thread>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace
{
    unsigned checks = 0;
    uint32_t nativeValue = 0;
    bool corruptNativeCapture = false;
    bool failNativeRestoreOnce = false;
    unsigned nativeRestores = 0;
    constexpr uint32_t kMarker = 0x1A0000u;
    constexpr uint32_t kSavedMarker = 0x11223344u;
    constexpr uint32_t kSavedPc = 0x300000u;
    constexpr uint32_t kAlteredPc = 0x300040u;
    constexpr uint32_t kRollbackPc = 0x3000A0u;
    constexpr uint32_t kAlarmPc = 0x300100u;
    constexpr uint64_t kSavedFrame = 32132;

    void check(bool condition, const char *message)
    {
        ++checks;
        if (!condition)
        {
            std::fprintf(stderr, "FAIL: %s (status: %s)\n", message, savestates::status().c_str());
            std::fflush(nullptr);
            std::_Exit(1);
        }
    }

    void setEnvironment(const char *name, const char *value)
    {
#if defined(_WIN32)
        const int result = _putenv_s(name, value ? value : "");
#else
        const int result = value ? setenv(name, value, 1) : unsetenv(name);
#endif
        check(result == 0, "set fixture environment");
    }

    class HeldCaptureBackend final : public GSRasterBackend
    {
    public:
        HeldCaptureBackend(std::promise<void> &captureStarted, std::future<void> releaseCapture)
            : m_captureStarted(captureStarted), m_releaseCapture(std::move(releaseCapture)) {}

        PresentationFrame Present(const GSPresentationRequest &request) override
        {
            if (!m_notified)
            {
                m_notified = true;
                m_captureStarted.set_value();
            }
            m_releaseCapture.wait();
            PresentationFrame frame;
            frame.pixels = {0x10, 0x20, 0x30, 0xff};
            frame.width = frame.height = 1;
            frame.vsyncTick = request.vsyncTick;
            return frame;
        }

        void Initialize(uint8_t *, uint32_t) override {}
        void Reset() override {}
        void Submit(const GSPrimitiveBatch &) override {}
        void LoadClut(const GSTex0Reg &, const GSTexClutReg &) override {}
        void BeginTransfer(const GSTransferCommand &) override {}
        void UploadImage(const uint8_t *, uint32_t) override {}
        void Flush() override {}
        void TextureFlush() override {}
        void Sync(GSSyncReason) override {}
        bool ClearFramebuffer(const GSContext &, uint32_t) override { return false; }
        uint32_t ConsumeLocalToHostBytes(uint8_t *, uint32_t) override { return 0; }
        uint32_t ReadVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) const override { return 0; }
        void WriteVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
        void SnapshotVram(std::vector<uint8_t> &) const override {}
        GSTransferSnapshot GetTransferSnapshot() const override { return {}; }

    private:
        std::promise<void> &m_captureStarted;
        std::future<void> m_releaseCapture;
        bool m_notified = false;
    };

    void pollWhileGsCaptureIsHeld()
    {
        using namespace std::chrono_literals;
        std::promise<void> captureStarted, releaseCapture;
        auto captureStartedFuture = captureStarted.get_future();
        auto backend = std::make_unique<GSAsyncBackend>(
            std::make_unique<HeldCaptureBackend>(captureStarted, releaseCapture.get_future()));
        auto &async = *backend;
        GSRegisters registers{};
        GS gs;
        gs.setRasterBackend(std::move(backend));
        gs.init(nullptr, 0, &registers);
        registers.vsyncTick.store(42, std::memory_order_relaxed);
        gs.queuePresentation();
        check(captureStartedFuture.wait_for(3s) == std::future_status::ready, "GS worker started the capture");

        auto hostPoll = std::async(std::launch::async, [&gs] { return gs.latchHostPresentationFrame(42, false); });
        const bool returned = hostPoll.wait_for(1s) == std::future_status::ready;
        releaseCapture.set_value();
        check(returned, "host returns while the first GS capture is still blocked");
        check(!hostPoll.get(), "host has no partial frame to display");

        async.Sync(GSSyncReason::DebugReadback);
        check(gs.latchHostPresentationFrame(42, false), "host retries the same tick when capture is ready");
        check(gs.hostPresentationTick() == 42, "presented capture keeps the guest vsync tick");
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> pixels;
        check(gs.copyLatchedHostPresentationFrame(pixels, width, height) && width == 1 && height == 1 &&
                  pixels == std::vector<uint8_t>{0x10, 0x20, 0x30, 0xff},
              "completed capture reaches the window without changing its pixels");

        gs.init(nullptr, 0, &registers);
        check(gs.latchHostPresentationFrame(43), "blocking callers can still take a synchronous capture without a queued frame");
        check(gs.hostPresentationTick() == 43, "synchronous capture keeps the requested tick");
    }

    bool captureNative(PS2Runtime &, std::vector<uint8_t> &out, std::string &error)
    {
        ps2state::Writer writer(out,error);
        const uint32_t magic = corruptNativeCapture ? 0u : 0x31585446u;
        return writer.pod(magic) && writer.pod(nativeValue) &&
               writer.pod(ps2_stats::vif1Chains.load(std::memory_order_relaxed)) && writer.finish();
    }
    bool validateNative(PS2Runtime &, const std::vector<uint8_t> &data, std::string &error)
    {
        ps2state::Reader reader(data,error);
        uint32_t magic=0,value=0;
        uint64_t frame=0;
        if (!reader.pod(magic) || !reader.pod(value) || !reader.pod(frame) || !reader.finish() || magic!=0x31585446)
            return reader.fail("invalid synthetic native owner");
        return true;
    }
    bool restoreNative(PS2Runtime &runtime, const std::vector<uint8_t> &data, std::string &error)
    {
        ++nativeRestores;
        if (!validateNative(runtime,data,error)) return false;
        if (failNativeRestoreOnce)
        {
            failNativeRestoreOnce=false;
            error="injected native commit failure";
            return false;
        }
        ps2state::Reader reader(data,error);
        uint32_t magic=0;
        uint64_t frame=0;
        if (!reader.pod(magic) || !reader.pod(nativeValue) || !reader.pod(frame) || !reader.finish()) return false;
        ps2_stats::vif1Chains.store(frame, std::memory_order_relaxed);
        return true;
    }

    std::vector<uint8_t> readBytes(const std::filesystem::path &path)
    {
        std::ifstream input(path,std::ios::binary);
        check(input.good(),"open fixture file");
        return {std::istreambuf_iterator<char>(input),std::istreambuf_iterator<char>()};
    }
    void writeBytes(const std::filesystem::path &path,const std::vector<uint8_t> &bytes)
    {
        std::ofstream output(path,std::ios::binary|std::ios::trunc);
        output.write(reinterpret_cast<const char *>(bytes.data()),static_cast<std::streamsize>(bytes.size()));
        check(output.good(),"write fixture file");
    }

    void sourceContinuation(uint8_t *,R5900Context *,PS2Runtime *)
    {
        check(false,"a restored state must dispatch through the destination owner");
    }

    void destinationContinuation(uint8_t *,R5900Context *context,PS2Runtime *runtime)
    {
        check(context->pc==kSavedPc && runtime->memory().read32(kMarker)==kSavedMarker,
              "guest continuation sees the restored PC and RAM");
        check(getRegU32(context,8)==0x98765432u,"guest continuation sees the restored registers");
        auto &memory=runtime->memory();
        memory.write32(kMarker,kSavedMarker+1u);
        constexpr uint32_t tag=0x25000u, vif1=0x10009000u;
        memory.write32(tag,0x70000001u); // END tag with one quadword of VIF NOPs
        check(memory.writeIORegister(vif1+0x30u,tag) && memory.writeIORegister(vif1,0x104u),
              "restored guest submits its next VIF1 DMA chain");
        memory.processPendingTransfers();
        runtime->requestStop();
    }

    std::unique_ptr<PS2Runtime> machine()
    {
        auto runtime=std::make_unique<PS2Runtime>();
        check(runtime->memory().initialize(),"allocate real runtime memory");
        check(runtime->syncCoreSubsystems(),"bind real GS/VU/IOP callbacks");
        R5900Context context;
        context.pc=kSavedPc;
        context.r[8]=_mm_set_epi64x(0x1234567890ABCDEFll,0x0FEDCBA098765432ll);
        runtime->cpu()=context;
        runtime->eeScheduler().reset(runtime->memory().getRDRAM(),context);
        for (const uint32_t pc : {kSavedPc,kAlteredPc,kRollbackPc,kAlarmPc})
            check(runtime->registerFunction(pc,sourceContinuation),"register synthetic guest continuation");
        // The native driver identifies this small synthetic buffer by its
        // own public loader. No proprietary IRX code is present or executed.
        std::array<uint8_t,128> image{};
        std::memcpy(image.data(),"\x7f" "ELF",4);
        const uint32_t end=128; const uint16_t stride=1, count=0;
        std::memcpy(image.data()+0x20,&end,4);
        std::memcpy(image.data()+0x2e,&stride,2);
        std::memcpy(image.data()+0x30,&count,2);
        std::memcpy(image.data()+0x40,"sg2iop_driver",13);
        check(runtime->iopSubsystem()->writeMemory(0x1000,image.data(),image.size()),"write synthetic native-driver identification");
        check(runtime->iopSubsystem()->loadModuleBuffer(0x1000).moduleId>0,"select real SG2 native service");
        check(runtime->iopSubsystem()->loadModule("rom0:LIBSD").moduleId>0,"initialize real HLE service routes");
        runtime->setStateHooks(captureNative,validateNative,restoreNative);
        native_renderer::setShown(true);
        savestates::bind(runtime.get());
        return runtime;
    }

    void operation(PS2Runtime &runtime,savestates::Action action,int slot=0)
    {
        check(!savestates::busy(),"request queue starts idle");
        savestates::request(action,slot);
        check(savestates::busy(),"production state request is queued");
        runtime.processStateRequest();
        if (action == savestates::Action::Save) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (savestates::busy() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(!savestates::busy(),"coordinator completes the queued operation");
    }
    bool loaded()
    {
        const auto message=savestates::status();
        return message.starts_with("Estado rápido carregado.") || message.starts_with("Estado carregado do slot ");
    }
    bool saved()
    {
        const auto message=savestates::status();
        return message.starts_with("Estado rápido salvo") || message.starts_with("Estado salvo no slot ");
    }

    void writeSavedMachine(PS2Runtime &runtime)
    {
        runtime.memory().write32(kMarker,kSavedMarker);
        runtime.memory().write32(0x70000010,0xAABBCCDDu);
        runtime.vu0().state().q=2.5f;
        runtime.eeScheduler().accountCycles(321);
        runtime.eeScheduler().createSemaphore(3,5,0x11,0x22);
        check(runtime.eeScheduler().setAlarm(60000u,kAlarmPc,0u,0u,0u)>0,"schedule a deferred guest callback");
        nativeValue=0x55667788u;
    }

    void saveFixture(PS2Runtime &runtime)
    {
        writeSavedMachine(runtime);
        ps2_stats::vif1Chains.store(kSavedFrame,std::memory_order_relaxed);
        operation(runtime,savestates::Action::Save);
        check(saved(),"Save reports success only after a complete file is written");
    }

    void checkSavedMachine(PS2Runtime &runtime)
    {
        check(runtime.memory().read32(kMarker)==kSavedMarker,"RAM marker returns to the saved timeline");
        check(runtime.memory().read32(0x70000010)==0xAABBCCDDu,"scratchpad returns to the saved timeline");
        check(runtime.eeScheduler().thread(1)->context.pc==kSavedPc,"saved guest PC is restored");
        check(static_cast<uint64_t>(_mm_extract_epi64(runtime.eeScheduler().thread(1)->context.r[8],1))==0x1234567890ABCDEFull,
              "all 128-bit GPR lanes pass through the full file format");
        check(runtime.eeScheduler().eeCycle()==321,"guest clock is restored");
        check(runtime.vu0().state().q==2.5f,"VU state is restored");
        check(runtime.eeScheduler().semaphore(1) && runtime.eeScheduler().semaphore(1)->count==3,"kernel object state is restored");
        check(nativeValue==0x55667788u,"native owner is restored by its hook");
    }

    void failedLoadPreservesMachine(PS2Runtime &runtime,const std::filesystem::path &file,const std::vector<uint8_t> &invalid,const char *reason)
    {
        writeBytes(file,invalid);
        runtime.memory().write32(kMarker,0xDEADBEEFu);
        runtime.eeScheduler().thread(1)->context.pc=kAlteredPc;
        nativeValue=0xCAFEBABEu;
        const unsigned before=nativeRestores;
        operation(runtime,savestates::Action::Load);
        check(!loaded(),reason);
        check(runtime.memory().read32(kMarker)==0xDEADBEEFu && runtime.eeScheduler().thread(1)->context.pc==kAlteredPc,
              "invalid file does not mutate RAM or CPU context");
        check(nativeValue==0xCAFEBABEu && nativeRestores==before,"invalid file never enters native commit");
        check(!runtime.isStopRequested(),"preflight rejection leaves the current runtime usable");
    }

    void roundTripAndFiles(const std::filesystem::path &folder,std::vector<uint8_t> &golden)
    {
        auto runtime=machine();
        saveFixture(*runtime);
        const auto file=savestates::directory()/"quick.sotcstate";
        golden=readBytes(file);
        check(golden.size()>PS2_RAM_SIZE,"real memory and subsystem chunks are present");

        corruptNativeCapture=true;
        operation(*runtime,savestates::Action::Save);
        corruptNativeCapture=false;
        check(!saved(),"Save rejects an invalid captured subsystem before writing");
        check(readBytes(file)==golden,"invalid capture preserves every byte of the previous slot");

        runtime->memory().write32(kMarker,99);
        runtime->memory().write32(0x70000010,0);
        runtime->eeScheduler().thread(1)->context.pc=0x300080u;
        runtime->eeScheduler().accountCycles(57);
        runtime->eeScheduler().pollSemaphore(1);
        runtime->vu0().state().q=9;
        nativeValue=7;
        ps2_stats::vif1Chains.store(284, std::memory_order_relaxed);
        const uint64_t previousSubmissions = ps2_stats::vif1Submissions.load(std::memory_order_relaxed);
        operation(*runtime,savestates::Action::Load);
        check(loaded(),"Load succeeds through the coordinator");
        checkSavedMachine(*runtime);
        check(ps2_stats::vif1Chains.load(std::memory_order_relaxed) == kSavedFrame,
              "Load restores the frame index used by replay and game hooks");
        check(ps2_stats::vif1Submissions.load(std::memory_order_relaxed) == previousSubmissions,
              "Loading a later frame index leaves the FPS counter unchanged");
        ps2_stats::frameKicked(ps2_stats::nowUs(), 0);
        check(ps2_stats::vif1Submissions.load(std::memory_order_relaxed) == previousSubmissions + 1,
              "The first new VIF1 submission after load contributes one frame");

        auto bad=golden; bad.resize(bad.size()-17);
        failedLoadPreservesMachine(*runtime,file,bad,"truncated full state is rejected");
        bad=golden; bad[44]^=0x80; // checksum field, not the checksum implementation
        failedLoadPreservesMachine(*runtime,file,bad,"incorrect payload CRC is rejected");
        bad=golden; bad[20]^=0x80; // machine schema field
        failedLoadPreservesMachine(*runtime,file,bad,"unknown machine schema is rejected");

        const auto elf=folder/"disc"/"fixture.elf";
        const auto originalElf=readBytes(elf);
        auto differentElf=originalElf;
        differentElf.back()^=0x80;
        writeBytes(elf,differentElf);
        failedLoadPreservesMachine(*runtime,file,golden,"a different game ELF of the same size is rejected");
        check(savestates::status().find("outra edição do jogo")!=std::string::npos,"disc mismatch is diagnosed separately");
        writeBytes(elf,originalElf);
        writeBytes(file,golden);

        // Fail AFTER RAM was applied, then prove that the production global
        // rollback really reconstructs the earlier machine from its archive.
        runtime->memory().write32(kMarker,0x13572468u);
        runtime->eeScheduler().thread(1)->context.pc=kRollbackPc;
        nativeValue=0x24681357u;
        failNativeRestoreOnce=true;
        const unsigned before=nativeRestores;
        operation(*runtime,savestates::Action::Load);
        check(!loaded() && nativeRestores==before+2,"failed native commit invokes a successful rollback");
        check(runtime->memory().read32(kMarker)==0x13572468u && runtime->eeScheduler().thread(1)->context.pc==kRollbackPc &&
              nativeValue==0x24681357u && !runtime->isStopRequested(),"rollback restores RAM/context/native owner and keeps runtime usable");

#if defined(_WIN32)
        const HANDLE lock = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(lock != INVALID_HANDLE_VALUE, "lock existing save against replacement");
        operation(*runtime,savestates::Action::Save);
        check(CloseHandle(lock), "release save fixture lock");
#else
        // RLIMIT_FSIZE/SIGXFSZ force the temporary-file write to fail even as root.
        struct rlimit previous;
        check(::getrlimit(RLIMIT_FSIZE,&previous)==0,"read per-process write limit");
        const auto previousSignal=std::signal(SIGXFSZ,SIG_IGN);
        struct rlimit limited=previous;
        limited.rlim_cur=std::min<rlim_t>(previous.rlim_max,1024);
        check(::setrlimit(RLIMIT_FSIZE,&limited)==0,"activate bounded write failure");
        operation(*runtime,savestates::Action::Save);
        check(::setrlimit(RLIMIT_FSIZE,&previous)==0,"restore per-process write limit");
        std::signal(SIGXFSZ,previousSignal);
#endif
        check(!saved(),"failed atomic write is not reported as saved");
        check(readBytes(file)==golden,"failed write preserves every byte of the previous slot");
        for (const auto &entry:std::filesystem::directory_iterator(savestates::directory()))
            check(entry.path().extension()!=".tmp","failed atomic write removes its private temporary file");
        const auto exitSlot = savestates::directory()/"slot-1.sotcstate";
        std::filesystem::remove(exitSlot);
        savestates::request(savestates::Action::Save,1);
        runtime->processStateRequest();
        savestates::bind(nullptr);
        check(readBytes(exitSlot).size()>PS2_RAM_SIZE,"shutdown waits for an in-flight save to commit");
        std::puts("PASS: coordinator Save/Load, full memory/context, malformed file gates, rollback and failed-write preservation");
    }

    void checkLegacyResume(PS2Runtime &runtime,int slot)
    {
        operation(runtime,savestates::Action::Load,slot);
        check(loaded(),"legacy archive with a foreign host identity restores into a new owner");
        checkSavedMachine(runtime);
        const uint64_t submissions=ps2_stats::vif1Submissions.load(std::memory_order_relaxed);
        runtime.eeScheduler().run();
        check(runtime.memory().read32(kMarker)==kSavedMarker+1u,"the restored guest resumes in the current function table");
        check(ps2_stats::vif1Submissions.load(std::memory_order_relaxed)==submissions+1 &&
              ps2_stats::vif1Chains.load(std::memory_order_relaxed)==kSavedFrame+1u,
              "the first new frame advances both live FPS accounting and the restored game timeline");
    }

    void loadLegacyAndResume(const std::filesystem::path &folder,const std::vector<uint8_t> &golden)
    {
        auto runtime=machine();
        const auto file=savestates::directory()/"quick.sotcstate";
        const auto card=folder/"cards"/"Mcd001.ps2";
        const auto cardBefore=readBytes(card);
        auto legacy=golden;
        // Reconstruct the released v1 header over the unchanged SCP1 payload.
        // Its two host identity fields emulate a different compiled runtime.
        const uint32_t legacyVersion=1;
        const uint32_t oldHostCrc=0x6B37EB0Au;
        const uint64_t oldHostBytes=10000123u;
        std::memcpy(legacy.data()+8,&legacyVersion,sizeof(legacyVersion));
        std::memcpy(legacy.data()+20,&oldHostCrc,sizeof(oldHostCrc));
        std::memcpy(legacy.data()+24,&oldHostBytes,sizeof(oldHostBytes));

        check(runtime->registerFunction(kSavedPc,nullptr),"remove saved continuation from the destination function table");
        failedLoadPreservesMachine(*runtime,file,legacy,"a missing recompiled continuation rejects legacy state before commit");
        check(savestates::status().find("continuation for saved EE PC")!=std::string::npos,"missing saved continuation is diagnosed");
        check(readBytes(file)==legacy && readBytes(card)==cardBefore,"preflight preserves the legacy state and memory card");

        check(runtime->registerFunction(kSavedPc,destinationContinuation),"install continuation from the destination build");
        check(runtime->registerFunction(kAlarmPc,nullptr),"remove deferred alarm callback from the destination function table");
        failedLoadPreservesMachine(*runtime,file,legacy,"a missing scheduled alarm handler rejects legacy state before commit");
        check(savestates::status().find("0x00300100")!=std::string::npos,"missing alarm continuation is diagnosed");
        check(runtime->registerFunction(kAlarmPc,sourceContinuation),"restore the deferred alarm callback");

        checkLegacyResume(*runtime,0);
        check(readBytes(file)==legacy && readBytes(card)==cardBefore,"loading legacy state preserves its original bytes and memory card");
        savestates::bind(nullptr);
        writeBytes(file,golden);
        std::puts("PASS: legacy state crosses host build identities, resumes in the current guest dispatcher and preserves files");
    }

    void checkVersionOne(const std::vector<uint8_t> &archive)
    {
        uint32_t archiveVersion=0;
        check(archive.size()>PS2_RAM_SIZE,"historical fixture contains a complete machine archive");
        std::memcpy(&archiveVersion,archive.data()+8,sizeof(archiveVersion));
        check(std::memcmp(archive.data(),"USOTCST1",8)==0 && archiveVersion==1u,
              "the historical fixture must be written by a v1 runtime");
    }

    void produceLegacyFixture()
    {
        auto runtime=machine();
        saveFixture(*runtime);
        savestates::bind(nullptr);
        checkVersionOne(readBytes(savestates::directory()/"quick.sotcstate"));
        std::puts("PASS: captured a complete synthetic archive with the v1 writer");
    }

    void loadHistoricalArchive(const std::filesystem::path &folder,const std::filesystem::path &fixture)
    {
        const auto historical=readBytes(fixture);
        checkVersionOne(historical);

        constexpr int slot=2;
        const auto file=savestates::directory()/"slot-2.sotcstate";
        const auto card=folder/"cards"/"Mcd001.ps2";
        const auto cardBefore=readBytes(card);
        writeBytes(file,historical);

        auto runtime=machine();
        runtime->memory().write32(kMarker,0x13572468u);
        nativeValue=0;
        check(runtime->registerFunction(kSavedPc,destinationContinuation),"historical state uses the destination guest continuation");
        checkLegacyResume(*runtime,slot);
        check(readBytes(file)==historical,"loading does not rewrite the staged historical archive");
        check(readBytes(card)==cardBefore,"loading the historical archive preserves the memory card");
        savestates::bind(nullptr);
        std::puts("PASS: immutable historical v1 archive restores and submits a new VIF1 frame");
    }

    void newOwnerAndGates(const std::filesystem::path &folder,const std::vector<uint8_t> &golden)
    {
        auto runtime=machine();
        runtime->memory().write32(kMarker,0x11111111u);
        nativeValue=0;
        operation(*runtime,savestates::Action::Load);
        check(loaded(),"saved file restores into a new PS2Runtime owner");
        checkSavedMachine(*runtime);
        const auto file=savestates::directory()/"quick.sotcstate";
        const auto card=folder/"cards"/"Mcd001.ps2";
        const auto cardSlot=savestates::directory()/"slot-3.sotcstate";
        constexpr uint32_t pageBuffer=512;
        constexpr uint32_t page=18;
        constexpr uint32_t block=page/16;
        std::array<uint8_t,1024> ram{};
        const auto command = [&](auto stub, uint32_t a0=0, uint32_t a1=0, uint32_t a2=0, uint32_t a3=0) {
            R5900Context ctx{};
            SET_GPR_U32(&ctx,4,a0);
            SET_GPR_U32(&ctx,5,a1);
            SET_GPR_U32(&ctx,6,a2);
            SET_GPR_U32(&ctx,7,a3);
            stub(ram.data(),&ctx,runtime.get());
            return GPR_U32(&ctx,2);
        };
        using namespace ps2_stubs;
        ram[4]=2; // memory card port 1 in the libdbc socket parameter
        check(command(_sceMcCoreCreateSocket)==0,"open synthetic card socket");
        check(command(_sceMcCoreCheckNewCard)==2 && command(_sceMcCoreClearNewCardFlag)==1,
              "the original card has been inserted and acknowledged");
        std::fill(ram.begin()+pageBuffer,ram.end(),0xA4);
        check(command(_sceMcCoreWritePage,0,pageBuffer,page,1)==1,"stage a synthetic page in the historical write buffer");
        operation(*runtime,savestates::Action::Save,3);
        check(saved(),"capture a state with an open card socket and historical write buffer");
        const auto savedWithCard=readBytes(cardSlot);

        std::fill(ram.begin()+pageBuffer,ram.end(),0x29);
        check(command(_sceMcCoreWritePage,0,pageBuffer,page,1)==1,"save newer data to the current card");
        const auto newerCard=readBytes(card);
        runtime->memory().write32(kMarker,0x22222222u);
        operation(*runtime,savestates::Action::Load,3);
        check(loaded(),"an older state loads after a normal memory-card write");
        checkSavedMachine(*runtime);
        check(readBytes(cardSlot)==savedWithCard && readBytes(card)==newerCard,
              "loading leaves the state file and the newer persistent card byte-for-byte intact");

        // Saving and restoring again before the guest checks the card must
        // keep the pending insertion even though the media now has the same CRC.
        operation(*runtime,savestates::Action::Save,4);
        check(saved(),"capture a state before the replacement card is checked");
        operation(*runtime,savestates::Action::Load,4);
        check(loaded(),"restore the pending insertion from its own state");
        check(command(_sceMcCoreClearNewCardFlag)==0,"a stale acknowledgement cannot clear a replacement card");
        check(command(_sceMcCoreWritePage,0,pageBuffer,page,1)==0 &&
              command(_sceMcCoreWriteSameData,0,page,1)==0 && command(_sceMcCoreBlockErase,0,block)==0,
              "a restored card operation cannot modify media it has not detected");
        check(command(_sceMcCoreCheckNewCard)==2,"the restored socket reports the changed card as newly inserted");
        check(command(_sceMcCoreWritePage,0,pageBuffer,page,1)==0,"writes wait until the guest acknowledges insertion");
        check(command(_sceMcCoreClearNewCardFlag)==1 && command(_sceMcCoreCheckNewCard)==1,
              "acknowledging the card restores normal socket access");
        check(command(_sceMcCoreWriteSameData,0,page,1)==0,"the historical repeat-write buffer was discarded");
        std::fill(ram.begin()+pageBuffer,ram.end(),0u);
        check(command(_sceMcCoreReadPage,0,pageBuffer,page,1)==1 && ram[pageBuffer]==0x29,
              "the restored guest reads the newer campaign data");
        check(readBytes(card)==newerCard,"stale card operations preserved every byte of the newer data");
        std::fill(ram.begin()+pageBuffer,ram.end(),0x77);
        check(command(_sceMcCoreWritePage,0,pageBuffer,page,1)==1 && readBytes(card)!=newerCard,
              "normal guest saving remains available after redetection");
        command(_sceMcCoreEnd);
        check(command(_sceMcCoreCreateSocket)==0 && command(_sceMcCoreWriteSameData,0,page,1)==0,
              "ending card access discards the repeat-write buffer");
        command(_sceMcCoreEnd);

        check(std::filesystem::remove(card),"remove the disposable synthetic card");
        operation(*runtime,savestates::Action::Load,3);
        check(loaded(),"an older state also loads after card removal");
        check(command(_sceMcCoreClearNewCardFlag)==0 && command(_sceMcCoreWritePage,0,pageBuffer,page,1)==0 &&
              command(_sceMcCoreWriteSameData,0,page,1)==0 && command(_sceMcCoreBlockErase,0,block)==0 &&
              !std::filesystem::exists(card),"stale card operations cannot create missing media");
        command(_sceMcCoreEnd);

        // A decoded legacy VAG bank must be rejected; it is not the native
        // SG2 mixer saved by this format. No audio device is initialized.
        std::array<uint8_t,64> vag{};
        std::memcpy(vag.data(),"VAGp",4);
        vag[15]=16; // big-endian ADPCM payload bytes
        vag[18]=0xAC; vag[19]=0x44; // big-endian 44100 Hz
        vag[49]=1; // one ADPCM block with end flag
        runtime->audioBackend().onVagTransferFromBuffer(vag.data(),vag.size(),0x1000);
        std::string error;
        check(!runtime->audioBackend().stateCaptureSupported(error),"synthetic VAG populated the legacy backend guard");
        operation(*runtime,savestates::Action::Save);
        check(!saved() && readBytes(file)==golden,"unsupported legacy audio cannot replace a valid slot");
        savestates::bind(nullptr);
        std::puts("PASS: new runtime owner, changed-card redetection and stale-write protection, legacy-audio gate");
    }
}

#if defined(_WIN32)
int wmain(int argc, wchar_t **argv)
#else
int main(int argc,char **argv)
#endif
{
    check(argc==2 || argc==3,"provide a fixture folder and optionally an expanded archive, or --produce-legacy-fixture <new-folder>");
    const bool produceLegacy=argc==3 && std::filesystem::path(argv[1])=="--produce-legacy-fixture";
    const auto folder=std::filesystem::absolute(argv[produceLegacy ? 2 : 1]);
    if (produceLegacy) check(std::filesystem::create_directory(folder),"legacy fixture requires a fresh output directory");
    std::filesystem::create_directories(folder/"disc");
    std::filesystem::create_directories(folder/"cards");
    std::filesystem::create_directories(folder/"states");
    setEnvironment("SOTC_NATIVE", "1");
    setEnvironment("PS2X_NATIVE_IOP_BOOT", "1");
    setEnvironment("PS2X_NATIVE_SG2", "1");
    setEnvironment("PS2X_MTVU", "0");
    setEnvironment("PS2X_GIF_THREAD", "0");
    setEnvironment("PS2X_GS_HW", "0");
    setEnvironment("PS2X_GS_NODRAW", "1");
    setEnvironment("PS2X_INPUT_SCRIPT", nullptr);
    setEnvironment("SOTC_DIFFTEST", nullptr);
#if defined(_WIN32)
    check(_wputenv_s(L"PS2X_MEMCARD_DIR", (folder/"cards").c_str()) == 0, "set fixture card directory");
    check(_wputenv_s(L"PS2X_STATE_DIR", (folder/"states").c_str()) == 0, "set fixture state directory");
#else
    setEnvironment("PS2X_MEMCARD_DIR", (folder/"cards").c_str());
    setEnvironment("PS2X_STATE_DIR", (folder/"states").c_str());
#endif
    const char *cardDirectory = std::getenv("PS2X_MEMCARD_DIR");
    check(cardDirectory && std::filesystem::path(cardDirectory) == folder/"cards", "isolated card directory is active");
    check(savestates::directory() == folder/"states", "isolated state directory is active");
    std::vector<uint8_t> identity(256,0x5a);
    std::memcpy(identity.data(),"synthetic-state-fixture-only",27);
    writeBytes(folder/"disc"/"fixture.elf",identity);
    writeBytes(folder/"cards"/"Mcd001.ps2",std::vector<uint8_t>(16384u*528u,0xff));
    PS2Runtime::IoPaths paths;
    paths.elfPath=folder/"disc"/"fixture.elf"; paths.elfDirectory=paths.hostRoot=paths.cdRoot=folder/"disc"; paths.mcRoot=folder/"cards";
    PS2Runtime::setIoPaths(paths);
    if (produceLegacy) {
        produceLegacyFixture();
        return 0;
    }
    pollWhileGsCaptureIsHeld();
    std::vector<uint8_t> golden;
    roundTripAndFiles(folder,golden);
    loadLegacyAndResume(folder,golden);
    if (argc==3) loadHistoricalArchive(folder,argv[2]);
    newOwnerAndGates(folder,golden);
    std::printf("PASS: %u full-runtime/file checks; synthetic VM, no ROM, window, GPU context or personal files\n",checks);
    return 0;
}
