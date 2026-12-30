#include <tuple>
// Shadow of the Colossus: models drawn by the native renderer
// (runtime/native_renderer.h) straight from the game's own model data, read
// at modelDisp (docs/native_renderer_map.md). SOTC_NATIVE=1 shows that
// picture instead of the emulated one; the emulated drawing still runs.
//
// What is read: the model header (packets at +0x60/+0x64), the instance's
// LOD (bits 40-42 of the 64-bit word at instance + 0x250), the part
// visibility the clip left (LOD table at header + 0x30, part x 0x30 + 0x2c),
// and per packet its world batches (VIF: GIF tag, V3-32 positions, V2-16 ST,
// V4-8 colours, each batch ending in MSCNT; triangle strips). The matrix is
// camera (camera context + 0x5a0) x model (modelDisp's second argument).
// Textures: the surface's index (+0x2c) into the model's table (+0x40,
// 0x20 each; +0x10 the texture object, whose +0x20 is the "NTO2" header:
// +0x14 pixels, +0x18 CLUT, +0x1c format | log2 width << 16 | log2 height
// << 20; byte +0x1f bit 0: level 0 uploaded as PSMCT32, W/2 x H/2 (8-bit)
// or W/2 x H/4 (4-bit), so the pixels are in GS block order).
// Skinned parts (characters) are posed on the CPU every frame from the bone
// palette in their instance chain (readPalette).
// Lit batches (normals) are lit per vertex as the VU1's lit microcode does,
// from the lights in the instance's own packet.
// Not yet: the second texture and mip levels.

#include "sotc_shadow_volume.h"
#include "sotc_button_prompts.h"
#include "sotc_texture_mods.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/desktop_input.h"
#include "runtime/ee_scheduler.h"
#include "runtime/native_tuning.h"
#include "runtime/native_renderer.h"
#include "runtime/save_state_archive.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "runtime/gs/ps2_gs_psmt4.h"
#include "runtime/gs/ps2_gs_psmt8.h"
#include "runtime/ps2_stats.h"
#include "../../PS2Recomp/ps2xRuntime/src/lib/native/native_backend.h"
#include "../../PS2Recomp/ps2xRuntime/src/lib/native/native_pal_solar_flare.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <map>
#include <memory>
#include <cmath>
#if defined(__arm__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include <cstdio>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

bool captureSotcSystemState(std::vector<uint8_t> &,std::string &);
bool validateSotcSystemState(const std::vector<uint8_t> &,std::string &);
bool restoreSotcSystemState(const std::vector<uint8_t> &,std::string &);
void onSotcPalNativePreviewFrame(PS2Runtime &runtime);

namespace sotc_native
{
    constexpr uint32_t kModelDisp = 0x01097118u, kGetCameraContext = 0x0108F518u;
    PS2Runtime::RecompiledFunction g_modelDisp = nullptr, g_getCameraContext = nullptr;
    bool g_palNativeCompare = false;
    bool g_palNativeSkinCompare = false;
    bool g_palNativePreview = false;
    void (*g_palPreviewFrameSubmitted)(PS2Runtime &) = nullptr;
    uint32_t g_cameraContext = 0;
    uint64_t g_frame = 0;
    uint64_t g_stateEpoch = 0;
    uint32_t g_frameDraws = 0;
    uint32_t g_modelDraws = 0; // 3D draws this frame

    // The frame timing log (Debug 'Frame timing log', SOTC_FRAME_LOG): the
    // native hooks' own time (after the recompiled call they wrap).
    struct HookTimer
    {
        uint64_t start = native_renderer::tuning().frameLog ? native_renderer::nowUs() : 0u;
        ~HookTimer()
        {
            if (start)
                native_renderer::frameCounters().hookUs += native_renderer::nowUs() - start;
        }
    };

    const uint8_t *g_ram = nullptr;

    // SCES-53326 v1.00 SDK and MANAGER, verified against the PAL functions.
    constexpr uint32_t kPalDisplayWidth = 0x0020EA10u;
    constexpr uint32_t kPalDrawWidth = 0x0020EA18u;
    constexpr uint32_t kPalLayerCount = 0x0020E4ECu, kPalCurrentLayer = 0x0020E4F4u;
    constexpr uint32_t kPalFogFactors = 0x01223D64u, kPalFogColour = 0x0119533Cu;
    constexpr uint32_t kPalZFog = 0x010A7828u, kPalZFogParams = 0x01195ECCu;
    constexpr uint32_t kPalGsReg = 0x001C0928u, kPalTexTransRequest = 0x010A64C8u;
    constexpr uint32_t kPalDrawFrontFog = 0x01085580u, kPalScreenBlur = 0x01085A78u;
    constexpr uint32_t kPalBloomBegin = 0x010996F8u, kPalBloomEnd = 0x0109AF60u;
    constexpr uint32_t kPalBloomParams = 0x01195AF4u, kUsaBloomParams = 0x0118C094u;

    // USA (iosGsSetMode at 0x1c15f8): the same display / draw pairs. Progressive
    // scan shows a 640 x 448 display and draws into 512 x 416; interlaced
    // uses 512 x 448 for both.
    constexpr uint32_t kUsaDisplayWidth = 0x00213810u;
    constexpr uint32_t kUsaDrawWidth = 0x00213818u;

    struct Viewport
    {
        uint32_t width = 512u, height = 448u;
        uint32_t drawWidth = 512u, drawHeight = 448u;
    } g_viewport;

    bool palComparisonSpan(uint32_t addr, uint32_t bytes)
    {
        const uint32_t segment = addr >> 29;
        if (segment == 2u || segment == 3u || segment >= 6u)
            return false;
        const uint32_t physical = addr & 0x1FFFFFFFu;
        return physical != 0u && (addr & 3u) == 0u && bytes <= PS2_RAM_SIZE && physical <= PS2_RAM_SIZE - bytes;
    }

    uint32_t word(uint32_t addr)
    {
        uint32_t v;
        std::memcpy(&v, g_ram + (addr & 0x1FFFFFCu), 4);
        return v;
    }
    float real(uint32_t addr)
    {
        float v;
        std::memcpy(&v, g_ram + (addr & 0x1FFFFFCu), 4);
        return v;
    }

    float usaBackdropNearClip()
    {
        // Layer 1's separate camera (manager_sub_01098E20, 0x10991f8–0x1099278).
        const float fogStart = real(0x118C480u) - real(0x118C474u) - real(0x118C470u);
        return std::max(10.0f, fogStart - real(0x118C478u));
    }

    struct SceneryTrace
    {
        enum Stage { Candidate, Hidden, MissingLod, MissingTable, RootCulled, PartCulled, MaterialSkipped, Pending, Filtered, Submitted, StageCount };
        struct Result
        {
            uint32_t count = 0, header = 0;
        };
        Result stages[StageCount];
        uint32_t camera = 0, behindNear = 0, crossesNear = 0, withoutBounds = 0;
        uint32_t candidatesHash = 0, submittedHash = 0;
        float position[3]{}, forward[3]{};

        void note(Stage stage, uint32_t header, uint32_t count = 1u)
        {
            stages[stage].count += count;
            if (count && !stages[stage].header)
                stages[stage].header = header;
        }

        void noteBounds(uint32_t node, const float clip[16], float nearClip)
        {
            if (!palComparisonSpan(node, 0x30u))
            {
                ++withoutBounds;
                return;
            }
            float low = clip[15], high = clip[15];
            for (int axis = 0; axis < 3; ++axis)
            {
                const float a = clip[axis * 4 + 3] * real(node + axis * 4);
                const float b = clip[axis * 4 + 3] * real(node + 0x10u + axis * 4);
                low += std::min(a, b);
                high += std::max(a, b);
            }
            if (high < nearClip)
                ++behindNear;
            else if (low < nearClip)
                ++crossesNear;
        }
    } g_sceneryTrace;

    // SOTC_SCENERY_TRACE=1 samples every 30 guest frames, up to 1,200 lines.
    uint32_t g_sceneryTraceLines = 0;
    constexpr uint32_t kSceneryTraceLimit = 1200u;
    constexpr uint32_t kSceneryTraceInterval = 30u;

    void logSceneryTrace()
    {
        const uint32_t camera = g_sceneryTrace.camera;
        if (!camera)
            return;
        // GAMECORE getStageChipID uses this seamless terrain grid's origin and
        // spacing. loadCdSeamlessStageFile increments its pending request count.
        constexpr uint32_t grid = 0x01465E80u;
        constexpr uint32_t stageReads = 0x001E132Cu;
        const auto &[x, y, z] = g_sceneryTrace.position;
        const auto &[fx, fy, fz] = g_sceneryTrace.forward;
        const float dx = real(grid + 0x40u), dz = real(grid + 0x44u);
        const float cellX = dx > 0.0f ? (-x - real(grid + 0x50u)) / dx : 0.0f;
        const float cellZ = dz > 0.0f ? (-z - real(grid + 0x54u)) / dz : 0.0f;
        const auto &stage = g_sceneryTrace.stages;
        std::fprintf(stderr,
                     "[scenery] frame=%llu camera=%08x pos=%.7g,%.7g,%.7g forward=%.6g,%.6g,%.6g grid=%u:%.5g,%.5g stream=%u "
                     "near=%.7g fogFar=%.7g detail=%g candidate=%u/%08x hidden=%u/%08x lod=%u/%08x table=%u/%08x root=%u/%08x "
                     "part=%u/%08x material=%u/%08x pending=%u/%08x filtered=%u/%08x submitted=%u/%08x "
                     "nearOut=%u nearCross=%u unbounded=%u\n",
                     static_cast<unsigned long long>(g_frame), camera, x, y, z, fx, fy, fz,
                     word(grid) != 0u ? 1u : 0u, cellX, cellZ, word(stageReads), usaBackdropNearClip(), real(0x118C480u),
                     native_renderer::tuning().modelDetail,
                     stage[SceneryTrace::Candidate].count, g_sceneryTrace.candidatesHash,
                     stage[SceneryTrace::Hidden].count, stage[SceneryTrace::Hidden].header,
                     stage[SceneryTrace::MissingLod].count, stage[SceneryTrace::MissingLod].header,
                     stage[SceneryTrace::MissingTable].count, stage[SceneryTrace::MissingTable].header,
                     stage[SceneryTrace::RootCulled].count, stage[SceneryTrace::RootCulled].header,
                     stage[SceneryTrace::PartCulled].count, stage[SceneryTrace::PartCulled].header,
                     stage[SceneryTrace::MaterialSkipped].count, stage[SceneryTrace::MaterialSkipped].header,
                     stage[SceneryTrace::Pending].count, stage[SceneryTrace::Pending].header,
                     stage[SceneryTrace::Filtered].count, stage[SceneryTrace::Filtered].header,
                     stage[SceneryTrace::Submitted].count, g_sceneryTrace.submittedHash,
                     g_sceneryTrace.behindNear, g_sceneryTrace.crossesNear, g_sceneryTrace.withoutBounds);
        ++g_sceneryTraceLines;
        g_sceneryTrace = {};
    }

    uint32_t viewportDimension(uint32_t address, uint32_t fallback)
    {
        const uint32_t value = word(address);
        return value >= 64u && value <= 2048u ? value : fallback;
    }

    void sampleUsaViewport()
    {
        // drawDemoBar, fadeScreen and drawFrontFog cover the draw size; the
        // display copy stretches it over the whole picture.
        g_viewport = {viewportDimension(kUsaDisplayWidth, 512u), viewportDimension(kUsaDisplayWidth + 4u, 448u),
                      viewportDimension(kUsaDrawWidth, 512u), viewportDimension(kUsaDrawWidth + 4u, 448u)};
    }

    void samplePalViewport(const PS2Runtime &runtime)
    {
        // The SDK exposes separate draw and display buffers. A display copy
        // can stretch the drawing, so the GS coordinates remain in draw pixels.
        const bool pal50Hz = runtime.eeScheduler().palVideoMode();
        g_viewport = {viewportDimension(kPalDisplayWidth, 512u), viewportDimension(kPalDisplayWidth + 4u, pal50Hz ? 512u : 448u),
                      viewportDimension(kPalDrawWidth, 512u), viewportDimension(kPalDrawWidth + 4u, pal50Hz ? 416u : 448u)};
    }

    // A vertex as the batch gives it: model space, or bind pose with up to
    // three bones (palette matrices) and weights.
    struct BatchVertex
    {
        float x, y, z;
        float u, v;
        float u2, v2;     // the second texture's (two-texture surfaces)
        float nx, ny, nz; // lit batches
        uint8_t r, g, b, a;
        uint8_t bones;
        uint8_t bone[3];
        float weight[3];
        uint32_t skin[4]; // the skin qword as it came (shadow models read it their own way)
    };
    using Strip = std::vector<BatchVertex>;

    // The packet's batches, one triangle strip each (they end in MSCNT).
    // STCYCL n+1 interleaves n fields per vertex; each UNPACK's address is
    // its field: 0 GIF tag, 1 position (V3-32), then by format
    //   V2-16 ST, V4-8 colour (unlit)
    //   V4-16 two ST pairs (two textures), V4-8 colour
    //   V3-32 normal, V2-16 ST, V4-8 colour (lit)
    //   V4-16 normal, V2-16 ST, V4-8 colour, V4-32 skin (skinned)
    // Skin: w = bone count, x/y/z = bone index + weight (the fraction; one
    // bone: full weight); the bone is palette matrix n (VU1 qwords 4n..4n+3).
    template <typename Mem>
    void readBatchesFrom(const Mem &m, uint32_t addr, uint32_t size, std::vector<Strip> &out)
    {
        const uint32_t end = addr + size;
        uint32_t p = addr;
        uint32_t positions = 0, normals = 0, colours = 0, uvs = 0, pairs = 0, normalPairs = 0, skin = 0, count = 0;
        while (p < end)
        {
            const uint32_t code = m.word(p);
            p += 4;
            const uint32_t cmd = (code >> 24) & 0x7Fu, num = (code >> 16) & 0xFFu, field = code & 0x3FFu;
            uint32_t words = 0;
            if ((cmd & 0x60u) == 0x60u)
            {
                const uint32_t vn = (cmd >> 2) & 3u, vl = cmd & 3u, n = num ? num : 256u;
                words = (n * (vn + 1u) * (32u >> vl) + 31u) / 32u;
                switch (cmd & 0x6Fu)
                {
                case 0x68u: // V3-32: position at field 1 (a normal elsewhere)
                    if (field == 1u)
                    {
                        positions = p;
                        count = n;
                    }
                    else
                        normals = p;
                    break;
                case 0x6Eu:
                    colours = p;
                    break;
                case 0x65u: // ST, 12-bit fraction (VIF ROW taken as 0)
                    uvs = p;
                    break;
                case 0x6Du: // two ST pairs, or a normal
                    // Skinned two-texture batches have both: field 2 is
                    // the packed normal and field 3 contains the ST pairs.
                    if (field == 2u)
                        normalPairs = p;
                    pairs = p;
                    break;
                case 0x6Cu:
                    if (field != 0u)
                        skin = p;
                    break;
                }
            }
            else if (cmd == 0x20u)
                words = 1;
            else if (cmd == 0x30u || cmd == 0x31u)
                words = 4;
            else if (cmd == 0x4Au)
                words = (num ? num : 256u) * 2u;
            else if (cmd == 0x50u || cmd == 0x51u)
                words = ((code & 0xFFFFu) ? (code & 0xFFFFu) : 65536u) * 4u;
            else if (cmd == 0x14u || cmd == 0x15u || cmd == 0x17u) // the batch goes to VU1
            {
                if (positions)
                {
                    Strip strip(count);
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        BatchVertex &v = strip[i];
                        v = {m.real(positions + i * 12u), m.real(positions + i * 12u + 4u), m.real(positions + i * 12u + 8u), 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 128, 128, 128, 128, 0, {0, 0, 0}, {0.0f, 0.0f, 0.0f}};
                        // V4-16 is the normal when the ST comes apart (V2-16), else two ST pairs.
                        const uint32_t st = uvs ? m.word(uvs + i * 4u) : (pairs ? m.word(pairs + i * 8u) : 0u);
                        if (pairs && !uvs) // the second texture's pair
                        {
                            const uint32_t st2 = m.word(pairs + i * 8u + 4u);
                            v.u2 = static_cast<int16_t>(st2 & 0xFFFFu) / 4096.0f;
                            v.v2 = static_cast<int16_t>(st2 >> 16) / 4096.0f;
                        }
                        if (normals)
                        {
                            v.nx = m.real(normals + i * 12u);
                            v.ny = m.real(normals + i * 12u + 4u);
                            v.nz = m.real(normals + i * 12u + 8u);
                        }
                        else if (const uint32_t normal = uvs ? pairs :
                                     (skin && normalPairs != pairs ? normalPairs : 0u))
                        {
                            const uint32_t xy = m.word(normal + i * 8u), z = m.word(normal + i * 8u + 4u);
                            v.nx = static_cast<int16_t>(xy & 0xFFFFu) / 4096.0f;
                            v.ny = static_cast<int16_t>(xy >> 16) / 4096.0f;
                            v.nz = static_cast<int16_t>(z & 0xFFFFu) / 4096.0f;
                        }
                        v.u = static_cast<int16_t>(st & 0xFFFFu) / 4096.0f;
                        v.v = static_cast<int16_t>(st >> 16) / 4096.0f;
                        if (colours)
                        {
                            const uint32_t c = m.word(colours + i * 4u);
                            v.r = static_cast<uint8_t>(c);
                            v.g = static_cast<uint8_t>(c >> 8);
                            v.b = static_cast<uint8_t>(c >> 16);
                            v.a = static_cast<uint8_t>(c >> 24);
                        }
                        if (skin)
                        {
                            const uint32_t q = skin + i * 16u;
                            for (uint32_t k = 0; k < 4u; ++k)
                                v.skin[k] = m.word(q + k * 4u);
                            v.bones = static_cast<uint8_t>(std::min(m.word(q + 12u), 3u));
                            for (uint32_t k = 0; k < v.bones; ++k)
                            {
                                const float packed = m.real(q + k * 4u);
                                // The VU1 uses FTOI0, then subtracts the converted
                                // index. Bone 0 can carry a negative weight.
                                const float bone = std::trunc(packed);
                                v.bone[k] = static_cast<uint8_t>(std::clamp(bone, 0.0f, 255.0f));
                                v.weight[k] = v.bones == 1 ? 1.0f : packed - bone;
                            }
                        }
                    }
                    out.push_back(std::move(strip));
                }
                positions = normals = colours = uvs = pairs = normalPairs = skin = count = 0;
            }
            p += words * 4u;
        }
    }

    // Guest memory as readBatches reads it: the game's, or a copy of a
    // packet's bytes (the async worker; past the copy reads 0).
    struct GuestMem
    {
        uint32_t word(uint32_t a) const { return sotc_native::word(a); }
        float real(uint32_t a) const { return sotc_native::real(a); }
    };
    struct CopyMem
    {
        uint32_t base;
        const std::vector<uint8_t> *bytes;
        uint32_t word(uint32_t a) const
        {
            const uint32_t off = (a & ~3u) - base;
            uint32_t v = 0;
            if (off <= bytes->size() && bytes->size() - off >= 4u)
                std::memcpy(&v, bytes->data() + off, 4);
            return v;
        }
        float real(uint32_t a) const
        {
            const uint32_t v = word(a);
            float f;
            std::memcpy(&f, &v, 4);
            return f;
        }
    };
    void readBatches(uint32_t addr, uint32_t size, std::vector<Strip> &out) { readBatchesFrom(GuestMem{}, addr, size, out); }

    bool lit(const std::vector<Strip> &strips)
    {
        for (const Strip &strip : strips)
            if (!strip.empty() && (strip[0].nx != 0.0f || strip[0].ny != 0.0f || strip[0].nz != 0.0f))
                return true;
        return false;
    }

    // Strips as a triangle list; `place` maps a batch vertex (position,
    // normal) to the mesh's space. Unlit strips get face normals.
    template <typename Place>
    void triangulate(const std::vector<Strip> &strips, Place place, std::vector<native_renderer::Vertex> &out, bool secondTexture = false)
    {
        std::vector<native_renderer::Vertex> placed;
        for (const Strip &strip : strips)
        {
            placed.resize(strip.size());
            for (size_t i = 0; i < strip.size(); ++i)
            {
                const BatchVertex &v = strip[i];
                native_renderer::Vertex &o = placed[i];
                place(v, o);
                o.u = secondTexture ? v.u2 : v.u;
                o.v = secondTexture ? v.v2 : v.v;
                o.r = v.r;
                o.g = v.g;
                o.b = v.b;
                o.a = v.a;
            }
            for (size_t i = 2; i < placed.size(); ++i)
            {
                native_renderer::Vertex t[3] = {placed[i - 2], placed[i - 1], placed[i]};
                const float ux = t[1].x - t[0].x, uy = t[1].y - t[0].y, uz = t[1].z - t[0].z;
                const float vx = t[2].x - t[0].x, vy = t[2].y - t[0].y, vz = t[2].z - t[0].z;
                float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
                const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (!(len > 0.0f))
                    continue; // degenerate (strip joins)
                for (native_renderer::Vertex &v : t)
                {
                    if (v.nx == 0.0f && v.ny == 0.0f && v.nz == 0.0f)
                    {
                        v.nx = nx / len;
                        v.ny = ny / len;
                        v.nz = nz / len;
                    }
                    out.push_back(v);
                }
            }
        }
    }

    bool skinned(const std::vector<Strip> &strips)
    {
        for (const Strip &strip : strips)
            if (!strip.empty() && strip[0].bones)
                return true;
        return false;
    }

    // An NTO2 texture (level 0) as RGBA8, on the GPU once under its header address.
    // The game streams data in and reuses memory when the area changes: what
    // is cached under an address is also keyed by a sample of its contents.
    uint64_t sample(uint32_t addr, uint32_t bytes, uint32_t samples)
    {
        uint64_t h = 0xcbf29ce484222325ull ^ addr;
        const uint32_t step = std::max<uint32_t>((bytes / samples) & ~3u, 4u);
        for (uint32_t off = 0; off + 4u <= bytes; off += step)
            h = (h ^ word(addr + off)) * 0x100000001b3ull;
        return h;
    }

    // A hash of every byte of guest memory from addr (word aligned) on, 8 at a
    // time (content ids: packetId, decodedTexture).
    uint64_t contentHash(uint32_t addr, uint32_t bytes, uint64_t h)
    {
        addr &= 0x1FFFFFCu;
        const auto mix = [&h](uint64_t v)
        {
            h = (h ^ v) * 0x100000001b3ull;
            h ^= h >> 29;
        };
        if (addr + bytes <= 0x2000000u)
        {
            const uint8_t *p = g_ram + addr;
            uint32_t i = 0;
            for (; i + 8u <= bytes; i += 8u)
            {
                uint64_t v;
                std::memcpy(&v, p + i, 8);
                mix(v);
            }
            for (; i < bytes; ++i)
                mix(p[i]);
        }
        else
            for (uint32_t i = 0; i < bytes; ++i)
                mix(g_ram[(addr + i) & 0x1FFFFFFu]);
        return h;
    }

    // Whether bytes are still the same: contentHash's mix over four lanes at
    // once (its multiplications wait for each other), about four times as
    // fast. Another value than contentHash's: for keys that stay in memory.
    // A texture's key is also its replacement file's name, so it is not one.
    uint64_t checkHash(uint32_t addr, uint32_t bytes, uint64_t h)
    {
        addr &= 0x1FFFFFCu;
        if (bytes < 64u || addr + bytes > 0x2000000u)
            return contentHash(addr, bytes, h);
        const auto mix = [](uint64_t &lane, uint64_t v)
        {
            lane = (lane ^ v) * 0x100000001b3ull;
            lane ^= lane >> 29;
        };
        uint64_t a = h, b = h ^ 0x9E3779B97F4A7C15ull, c = h ^ 0xC2B2AE3D27D4EB4Full, d = h ^ 0x165667B19E3779F9ull;
        const uint8_t *p = g_ram + addr;
        const uint32_t whole = bytes & ~31u;
        for (uint32_t i = 0; i < whole; i += 32u)
        {
            uint64_t v[4];
            std::memcpy(v, p + i, sizeof(v));
            mix(a, v[0]);
            mix(b, v[1]);
            mix(c, v[2]);
            mix(d, v[3]);
        }
        mix(a, b);
        mix(a, c);
        mix(a, d);
        return contentHash(addr + whole, bytes - whole, a);
    }

    // Memos by address, four ways a set (a scene draws a few thousand
    // packets: one way a slot made neighbours evict each other every frame,
    // and each time the full hash ran again); the way used longest ago goes.
    template <typename Entry, uint32_t Sets>
    struct WayMemo
    {
        Entry ways[Sets][4];
        Entry &find(uint32_t address, uint32_t hash, bool &found)
        {
            Entry *set = ways[hash & (Sets - 1u)];
            Entry *oldest = &set[0];
            for (int i = 0; i < 4; ++i)
            {
                if (set[i].address == address)
                {
                    found = true;
                    return set[i];
                }
                if (set[i].frame + 1u < oldest->frame + 1u) // ~0 (never used) first
                    oldest = &set[i];
            }
            found = false;
            return *oldest;
        }
    };
    uint64_t decodedTexture(uint32_t header, uint32_t repeatWidth);
    // texture() asked again for a header in the same frame: the key it gave
    // (the contents sampled once a frame; was every draw).
    struct TextureMemo
    {
        uint32_t header = 0, repeatWidth = 0;
        uint64_t frame = ~0ull, key = 0;
    };
    TextureMemo g_textureMemo[256];
    desktop_input::PromptProfile g_buttonPrompts;
    uint64_t g_buttonPromptVariant = 0;
    void sampleButtonPrompts()
    {
        g_buttonPrompts = desktop_input::prompts();
        g_buttonPromptVariant = g_buttonPrompts.variant();
    }

    uint64_t texture(uint32_t header, uint32_t repeatWidth = 0)
    {
        if (!native_renderer::tuning().fastHooks)
            return decodedTexture(header, repeatWidth);
        TextureMemo &memo = g_textureMemo[(header ^ (header >> 9) ^ repeatWidth) & 255u];
        if (memo.header == header && memo.repeatWidth == repeatWidth && memo.frame == g_frame)
            return memo.key;
        const uint64_t key = decodedTexture(header, repeatWidth);
        memo = {header, repeatWidth, g_frame, key};
        return key;
    }

    // texTransResolve (0x10a7fe8..0x10a7ff8) uploads the active CLUT at
    // *(NTO2 + 0xc) + 0xc, not the immutable palette at NTO2 + *(+0x18).
    // texScaleClutAlpha writes a base copy at work+0x40; texClutScrollOne
    // can select another copy at work+0x44/+0x48. Use the same selector
    // for decoding and cache keys, with the file palette as the
    // fallback before the texture work has been initialized.
    uint32_t textureClut(uint32_t header, uint32_t bytes)
    {
        const auto ramSpan = [](uint32_t address, uint32_t size) -> uint32_t
        {
            // Accept only main RAM and its EE direct/uncached aliases. The
            // normal word() mask alone would turn corrupt/IO pointers into
            // unrelated RAM, and a CLUT must fit without crossing RAM's end.
            if (address >= 0x20000000u && address < 0x40000000u)
                address &= 0x1FFFFFFu;
            else if (address >= 0x80000000u && address < 0xC0000000u)
                address &= 0x1FFFFFFFu;
            if (!address || (address & 3u) || size > 0x2000000u || address > 0x2000000u - size)
                return 0;
            return address;
        };
        header = ramSpan(header, 0x20u);
        if (!header)
            return 0;
        const uint32_t work = ramSpan(word(header + 0xCu), 0x10u);
        if (work)
            if (const uint32_t active = ramSpan(word(work + 0xCu), bytes))
                return active;
        const uint32_t offset = word(header + 0x18u);
        if (offset > 0x2000000u - header)
            return 0;
        return ramSpan(header + offset, bytes);
    }

    // A texture as it is in guest memory, copied out (decodable on another
    // thread): its format, the palette (CSM1 order undone), and the bytes of
    // every level from the pixels' address on (and what a level's swizzled
    // read reaches past them).
    struct TexSource
    {
        uint32_t header = 0, psm = 0, width = 0, height = 0, levels = 1;
        uint8_t swizzleBits = 0;
        uint32_t palette[256] = {};
        std::vector<uint8_t> pixels;
    };

    // GS memory as an 8-bit / 4-bit texture reads it after a PSMCT32 upload
    // (the NTO2 swizzled levels), by page: a page is 8 KB in every format;
    // within one, an 8-bit pixel's byte (128 x 64), a 4-bit pixel's nibble
    // (128 x 128), and which 32-bit pixel (64 x 32) holds a byte. Made once
    // from the GS's own address functions. `from8` / `from4` join the two for
    // a whole page: which of the 8192 bytes uploaded (32 rows of 64 pixels)
    // each pixel reads, for 4-bit times two plus which nibble.
    struct SwizzleTables
    {
        uint16_t t8[64 * 128], t4[128 * 128], inv32[2048];
        uint16_t from8[64 * 128], from4[128 * 128];
    };
    const SwizzleTables &swizzleTables()
    {
        static const SwizzleTables *tables = []
        {
            auto *t = new SwizzleTables();
            for (uint32_t y = 0; y < 64u; ++y)
                for (uint32_t x = 0; x < 128u; ++x)
                    t->t8[y * 128u + x] = static_cast<uint16_t>(GSPSMT8::addrPSMT8(0, 2, x, y));
            for (uint32_t y = 0; y < 128u; ++y)
                for (uint32_t x = 0; x < 128u; ++x)
                    t->t4[y * 128u + x] = static_cast<uint16_t>(GSPSMT4::addrPSMT4(0, 2, x, y));
            for (uint32_t y = 0; y < 32u; ++y)
                for (uint32_t x = 0; x < 64u; ++x)
                    t->inv32[GSPSMCT32::addrPSMCT32(0, 1, x, y) >> 2] = static_cast<uint16_t>(x | (y << 6));
            const auto uploaded = [t](uint32_t address) { return t->inv32[address >> 2] * 4u + (address & 3u); };
            for (uint32_t i = 0; i < 64u * 128u; ++i)
                t->from8[i] = static_cast<uint16_t>(uploaded(t->t8[i]));
            for (uint32_t i = 0; i < 128u * 128u; ++i)
                t->from4[i] = static_cast<uint16_t>(uploaded(t->t4[i] >> 1) * 2u + (t->t4[i] & 1u));
            return t;
        }();
        return *tables;
    }

    uint32_t log2u(uint32_t v)
    {
        uint32_t n = 0;
        while ((1u << (n + 1u)) <= v)
            ++n;
        return n;
    }

    // The source of a texture (formats checked by the caller); false: no room.
    bool texSource(uint32_t header, TexSource &src)
    {
        const uint32_t format = word(header + 0x1Cu);
        src.header = header;
        src.psm = format & 0x3Fu;
        src.width = 1u << ((format >> 16) & 0xFu);
        src.height = 1u << ((format >> 20) & 0xFu);
        // Mip levels (format bits 12-15, texTransResolve): each half the last,
        // stored one after the other; byte +0x1f has a swizzle bit per level.
        static const bool noMips = std::getenv("SOTC_NATIVE_NOMIPS") != nullptr;
        src.levels = noMips ? 1u : std::clamp((format >> 12) & 0xFu, 1u, 7u);
        src.swizzleBits = g_ram[(header + 0x1Fu) & 0x1FFFFFFu];
        if (src.psm != 0x00u)
        {
            const uint32_t entries = src.psm == 0x14u ? 16u : 256u;
            const uint32_t clut = textureClut(header, entries * 4u);
            if (!clut)
                return false;
            for (uint32_t i = 0; i < entries; ++i)
            {
                // CSM1: of every 32 entries, 8-15 and 16-23 are swapped.
                const uint32_t from = entries == 256u ? ((i & ~0x18u) | ((i & 8u) << 1) | ((i & 16u) >> 1)) : i;
                src.palette[i] = word(clut + from * 4u);
            }
        }
        size_t at = 0, reach = 0;
        for (uint32_t level = 0, w = src.width, h = src.height; level < src.levels && w >= 1u && h >= 1u; ++level, w /= 2u, h /= 2u)
        {
            const size_t bytes = src.psm == 0x00u ? static_cast<size_t>(w) * h * 4u : (src.psm == 0x13u ? static_cast<size_t>(w) * h : static_cast<size_t>(w) * h / 2u);
            size_t read = bytes;
            if (src.psm != 0x00u && ((src.swizzleBits >> level) & 1u))
                read = static_cast<size_t>(std::max(w / 2u, 1u)) * std::max(src.psm == 0x13u ? h / 2u : h / 4u, 1u) * 4u;
            reach = std::max(reach, at + read);
            at += bytes;
        }
        try
        {
            src.pixels.resize(reach);
        }
        catch (const std::bad_alloc &)
        {
            return false;
        }
        const uint32_t pixels = (header + word(header + 0x14u)) & 0x1FFFFFFu;
        if (pixels + reach <= 0x2000000u)
            std::memcpy(src.pixels.data(), g_ram + pixels, reach);
        else
            for (size_t i = 0; i < reach; ++i)
                src.pixels[i] = g_ram[(pixels + i) & 0x1FFFFFFu];
        return true;
    }

    // RGBA8 of every level, one after the other; `decoded` the levels made.
    // Pure: runs on the async worker too.
    bool decodeTexture(const TexSource &src, std::vector<uint8_t> &rgba, uint32_t &decoded)
    {
        const uint32_t psm = src.psm, entries = psm == 0x14u ? 16u : 256u;
        const uint32_t *palette = src.palette;
        size_t total = 0;
        for (uint32_t level = 0, lw = src.width, lh = src.height; level < src.levels && lw >= 1u && lh >= 1u; ++level, lw /= 2u, lh /= 2u)
            total += static_cast<size_t>(lw) * lh * 4u;
        try
        {
            rgba.resize(total);
        }
        catch (const std::bad_alloc &)
        {
            return false;
        }
        const SwizzleTables &tables = swizzleTables();
        const uint8_t *raw = src.pixels.data();
        const size_t rawSize = src.pixels.size();
        size_t at = 0, base = 0;
        decoded = 0;
        for (uint32_t level = 0, w = src.width, h = src.height; level < src.levels && w >= 1u && h >= 1u; ++level, w /= 2u, h /= 2u)
        {
            uint8_t *out = &rgba[base];
            base += static_cast<size_t>(w) * h * 4u;
            const uint8_t *in = raw + at;
            const size_t avail = rawSize - at;
            const bool swizzled = ((src.swizzleBits >> level) & 1u) != 0u;
            if (psm == 0x00u)
                std::memcpy(out, in, std::min(avail, static_cast<size_t>(w) * h * 4u)); // PSMCT32: the pixels themselves (alpha 0x80 = opaque)
            else if (!swizzled)
            {
                uint32_t *o = reinterpret_cast<uint32_t *>(out);
                if (psm == 0x14u)
                    for (uint32_t y = 0; y < h; ++y)
                        for (uint32_t x = 0; x < w; ++x)
                        {
                            const uint8_t b = in[(y * w + x) / 2u];
                            *o++ = palette[(x & 1u) ? (b >> 4) : (b & 15u)];
                        }
                else
                    for (uint32_t i = 0; i < w * h; ++i)
                        o[i] = palette[in[i]];
            }
            else if (w >= 128u && h >= (psm == 0x14u ? 128u : 64u) && avail >= (psm == 0x14u ? static_cast<size_t>(w) * h / 2u : static_cast<size_t>(w) * h))
            {
                // Whole pages: the upload and the read agree on where each
                // page is, so one table says which byte of it a pixel takes.
                const uint32_t shift = log2u(w / 128u); // pages a row
                const uint32_t pageRows = psm == 0x14u ? 128u : 64u;
                uint32_t *o = reinterpret_cast<uint32_t *>(out);
                for (uint32_t y = 0; y < h; ++y)
                {
                    const uint8_t *page = in + ((static_cast<size_t>(y / pageRows) * 8192u) << shift);
                    const uint16_t *row = (psm == 0x14u ? tables.from4 : tables.from8) + (y % pageRows) * 128u;
                    for (uint32_t x = 0; x < w; x += 128u, page += 256u)
                        if (psm == 0x14u)
                            for (uint32_t i = 0; i < 128u; ++i)
                            {
                                const uint32_t n = row[i], from = n >> 1;
                                const uint32_t b = page[((from & 0x1F00u) << shift) + (from & 0xFFu)];
                                *o++ = palette[(n & 1u) ? (b >> 4) : (b & 15u)];
                            }
                        else
                            for (uint32_t i = 0; i < 128u; ++i)
                                *o++ = palette[page[((row[i] & 0x1F00u) << shift) + (row[i] & 0xFFu)]];
                }
            }
            else
            {
                // Uploaded as PSMCT32 (cw x ch, bw32 pages a row) and read back
                // as 8 / 4-bit (tbw / 2 pages a row): each pixel's GS byte, then
                // the 32-bit pixel that wrote it. The PS2's scratch area of
                // max(w, 64) x max(h, 64) + 16 KB: bytes past it read 0, as do
                // the bytes no 32-bit pixel wrote.
                const uint32_t cw = std::max(w / 2u, 1u), ch = std::max(psm == 0x13u ? h / 2u : h / 4u, 1u);
                const uint32_t bw32 = std::max<uint32_t>(cw / 64u, 1u), bwShift = log2u(bw32);
                const uint32_t tbw = std::max<uint32_t>(w / 64u, 2u), ppr = tbw >> 1;
                const uint32_t scratch = std::max(w, 64u) * std::max(h, 64u) + 0x4000u;
                const auto byteAt = [&](uint32_t a) -> uint32_t
                {
                    if (a >= scratch)
                        return 0u;
                    const uint32_t page = a >> 13, q = tables.inv32[(a & 8191u) >> 2];
                    const uint32_t cx = ((page & (bw32 - 1u)) << 6) + (q & 63u), cy = ((page >> bwShift) << 5) + (q >> 6);
                    if (cx >= cw || cy >= ch)
                        return 0u;
                    const size_t from = (static_cast<size_t>(cy) * cw + cx) * 4u + (a & 3u);
                    return from < avail ? in[from] : 0u;
                };
                uint32_t *o = reinterpret_cast<uint32_t *>(out);
                if (psm == 0x14u)
                    for (uint32_t y = 0; y < h; ++y)
                    {
                        const uint32_t rowPage = (y >> 7) * ppr;
                        const uint16_t *row = &tables.t4[(y & 127u) * 128u];
                        for (uint32_t x = 0; x < w; ++x)
                        {
                            const uint32_t n = ((rowPage + (x >> 7)) << 14) + row[x & 127u];
                            const uint32_t b = byteAt(n >> 1);
                            *o++ = palette[(n & 1u) ? (b >> 4) : (b & 15u)];
                        }
                    }
                else
                    for (uint32_t y = 0; y < h; ++y)
                    {
                        const uint32_t rowPage = (y >> 6) * ppr;
                        const uint16_t *row = &tables.t8[(y & 63u) * 128u];
                        for (uint32_t x = 0; x < w; ++x)
                            *o++ = palette[byteAt(((rowPage + (x >> 7)) << 13) + row[x & 127u]) & (entries - 1u)];
                    }
            }
            ++decoded;
            at += psm == 0x00u ? static_cast<size_t>(w) * h * 4u : (psm == 0x13u ? static_cast<size_t>(w) * h : static_cast<size_t>(w) * h / 2u);
        }
        return true;
    }

    constexpr uint64_t kIntroHorizonTexture = 0x070b7c1a38d90d75ull;
    constexpr uint64_t kIntroCreditAtlas = 0x06073ad517c34abdull;
    // Separate from the content hashes used by decodedTexture.
    constexpr uint64_t kPaddedIntroCreditAtlas = kIntroCreditAtlas | (1ull << 59);

    bool uploadPaddedIntroCredits(const sotc_texture_mods::Texture &atlas)
    {
        constexpr uint32_t side = 128, stride = side * 4, stripHeight = 25;
        if (atlas.width != side || atlas.height != side || atlas.levels != 1)
            return false;
        // The first line uses four strips. Its first three quads reach U = 128.5
        // in texel space, where filtering needs column zero of the next strip.
        // Give that column its own texel instead of wrapping to the current strip.
        std::vector<uint8_t> padded;
        try
        {
            padded.resize(2u * stride * side);
        }
        catch (const std::bad_alloc &)
        {
            return false;
        }
        for (uint32_t row = 0; row < side; ++row)
        {
            uint8_t *destination = padded.data() + row * 2u * stride;
            std::copy_n(atlas.pixels.data() + row * stride, stride, destination);
            if (row <= 3u * stripHeight)
                std::copy_n(atlas.pixels.data() + (row + stripHeight) * stride, 4, destination + stride);
        }
        native_renderer::uploadTexture(kPaddedIntroCreditAtlas, 2u * side, side, padded.data(), 1u);
        return true;
    }

    void repairIntroHorizonSeam(uint8_t *rgba, uint32_t width)
    {
        // The dark texels at the right edge become two rectangular patches
        // when the horizon tiles. Match the colour of the ridge below and
        // preserve every alpha value so the silhouette keeps its shape.
        const uint8_t *ridgeColour = rgba + ((32u * width + 127u) * 4u);
        for (uint32_t y = 22; y <= 28; ++y)
            for (uint32_t x = 122; x < width; ++x)
            {
                uint8_t *pixel = rgba + ((y * width + x) * 4u);
                if (pixel[3] >= 100) // GS alpha uses 128 for full opacity.
                    std::copy_n(ridgeColour, 3, pixel);
            }
    }

    bool decodeTextureReference(uint32_t header, std::vector<uint8_t> &rgba, uint32_t &decodedOut);

    void cropTextureRepeatWidth(sotc_texture_mods::Texture &texture, uint32_t width)
    {
        // Keep the full texture's scale for replacements, which may be larger
        // than the guest atlas. The renderer can then repeat the cropped region.
        const uint32_t levels = std::bit_width(std::max(width, texture.height));
        texture.levels = std::min(texture.levels, levels);
        size_t src = 0, dst = 0;
        for (uint32_t level = 0; level < texture.levels; ++level)
        {
            const size_t srcPitch = static_cast<size_t>(std::max(1u, texture.width >> level)) * 4u;
            const size_t dstPitch = static_cast<size_t>(std::max(1u, width >> level)) * 4u;
            const uint32_t rows = std::max(1u, texture.height >> level);
            for (uint32_t y = 0; y < rows; ++y)
            {
                std::memmove(texture.pixels.data() + dst, texture.pixels.data() + src, dstPitch);
                src += srcPitch;
                dst += dstPitch;
            }
        }
        texture.pixels.resize(dst);
        texture.width = width;
    }

    uint64_t decodedTexture(uint32_t header, uint32_t repeatWidth)
    {
        if (!header || word(header) != 0x324F544Eu) // "NTO2"
            return 0;
        const uint32_t format = word(header + 0x1Cu), psm = format & 0x3Fu;
        const uint32_t width = 1u << ((format >> 16) & 0xFu), height = 1u << ((format >> 20) & 0xFu);
        if ((psm != 0x00u && psm != 0x13u && psm != 0x14u) || width > 1024u || height > 1024u)
        {
            static const bool log = std::getenv("SOTC_NATIVE_LOG") != nullptr;
            static std::set<uint32_t> seen;
            if (log && seen.insert(header).second)
                std::fprintf(stderr, "[native-tex] header %08x psm %02x %ux%u format %08x swizzled %u\n", header, psm, width, height, format,
                             g_ram[(header + 0x1Fu) & 0x1FFFFFFu] & 1u);
            return 0;
        }
        const uint32_t pixelBytes = psm == 0x00u ? width * height * 4u :
                                    (psm == 0x14u ? width * height / 2u : width * height);
        // Hash every entry of the palette selected for upload. The original
        // NTO2 palette stays unchanged while weak-point fades/scrolling write
        // its runtime copies; hashing the original loses those animations.
        const uint32_t paletteBytes = psm == 0x00u ? 0u : (psm == 0x14u ? 64u : 1024u);
        const uint32_t clut = paletteBytes ? textureClut(header, paletteBytes) : 0u;
        if (paletteBytes && !clut)
            return 0;
        const uint64_t paletteKey = checkHash(clut, paletteBytes, 0xcbf29ce484222325ull);
        const uint64_t sampled = sample(header + word(header + 0x14u), pixelBytes, 64u) ^
                                 paletteKey * 31u ^ format ^ g_ram[(header + 0x1Fu) & 0x1FFFFFFu];
        uint64_t key = sampled;
        uint32_t bytes = 0; // every level
        for (uint32_t level = 0, w = width, h = height, levels = std::clamp((format >> 12) & 0xFu, 1u, 7u); level < levels && w >= 1u && h >= 1u;
             ++level, w /= 2u, h /= 2u)
            bytes += psm == 0x00u ? w * h * 4u : (psm == 0x13u ? w * h : w * h / 2u);
        const auto fullKey = [&]
        {
            uint64_t h = contentHash(header + word(header + 0x14u), bytes, 0x84222325cbf29ce4ull ^ format);
            h = contentHash(clut, paletteBytes, h ^ g_ram[(header + 0x1Fu) & 0x1FFFFFFu]);
            return (h & 0x03FFFFFFFFFFFFFFull) | (1ull << 58);
        };
        const auto isButtonAtlas = [&]
        {
            // Verify the named US atlas against its original packed pixels.
            constexpr char name[] = "button_icon_set";
            const uint32_t physicalHeader = header & 0x1FFFFFFu;
            return !g_palNativeCompare && format == 0x01771014u && physicalHeader >= 0x1Eu &&
                std::memcmp(g_ram + physicalHeader - 0x1Eu, name, sizeof(name)) == 0 &&
                contentHash(header + word(header + 0x14u), pixelBytes, 0xcbf29ce484222325ull) == 0x47e7bfe4c9bd629dull;
        };
        bool changedInPlace = false;
        bool buttonAtlas = false;
        if (native_renderer::tuning().fastHooks)
        {
            // Fast hooks: a hash of the texture's bytes (every level, the
            // palette, the format and swizzle bits), kept by header while the
            // sample above stays the same (see packetId: the game moves
            // textures in memory after an area loads).
            struct ContentMemo
            {
                uint32_t address = 0;
                uint64_t frame = ~0ull, sampled = 0, key = 0, verifiedAt = 0;
                uint64_t check = 0; // checkHash of the bytes `key` is made of
                bool rewritten = false;
                bool buttonAtlas = false;
            };
            static WayMemo<ContentMemo, 512> memos;
            static uint64_t epoch = 0;
            if (epoch != g_stateEpoch) { memos = {}; epoch = g_stateEpoch; }
            bool found = false;
            ContentMemo &memo = memos.find(header, (header >> 4) ^ (header >> 13), found);
            const bool reuse = found && memo.sampled == sampled && !memo.rewritten &&
                               (memo.frame == g_frame || memo.frame + 1u == g_frame) && g_frame - memo.verifiedAt < 16u;
            if (reuse)
            {
                key = memo.key;
                buttonAtlas = memo.buttonAtlas;
                memo.frame = g_frame;
            }
            else
            {
                // The key only again when the bytes are others: most periodic
                // checks find the ones it had.
                uint64_t check = checkHash(header + word(header + 0x14u), bytes, 0x84222325cbf29ce4ull ^ format);
                check = checkHash(clut, paletteBytes, check ^ g_ram[(header + 0x1Fu) & 0x1FFFFFFu]);
                const bool same = found && memo.check == check;
                key = same ? memo.key : fullKey();
                buttonAtlas = same ? memo.buttonAtlas : isButtonAtlas();
                // Sparse samples cannot prove that streamed or animated bytes
                // are unchanged. Check every byte periodically and on return
                // after a gap; once animated, check fully on every frame.
                changedInPlace = found && key != memo.key && memo.frame + 2u >= g_frame;
                const bool rewritten = found && (memo.rewritten || changedInPlace);
                memo = {header, g_frame, sampled, key, g_frame, check, rewritten, buttonAtlas};
            }
        }
        else {
            key = fullKey(); // diagnostic slow path must not reuse sparse keys either
            buttonAtlas = isButtonAtlas();
        }
        if (buttonAtlas) key = sotc_button_prompts::textureKey(key, g_buttonPromptVariant);
        if (key == kIntroCreditAtlas && native_renderer::hasTexture(kPaddedIntroCreditAtlas))
            return kPaddedIntroCreditAtlas;
        // Like the native font pages, repeat crops are derived textures.
        // Keep their renderer handles distinct from the pack's base key.
        const uint64_t drawKey = repeatWidth ? (key & 0x000FFFFFFFFFFFFFull) |
                                             (static_cast<uint64_t>(std::countr_zero(repeatWidth)) << 52u) |
                                             0x0210000000000000ull
                                           : key;
        if (native_renderer::hasTexture(drawKey))
            return drawKey;
        const uint64_t decodeStart = native_renderer::tuning().frameLog ? native_renderer::nowUs() : 0u;
        auto src = std::make_shared<TexSource>();
        if (!texSource(header, *src))
            return 0; // no room: asked for again at the next draw
        // SOTC_TEX_DECODE_CHECK=1 (debugging): every texture also decoded by
        // the earlier per-pixel code, and the two compared.
        static const bool decodeCheck = std::getenv("SOTC_TEX_DECODE_CHECK") != nullptr;
        if (decodeCheck)
        {
            std::vector<uint8_t> fast, slow;
            uint32_t fastLevels = 0, slowLevels = 0;
            const bool a = decodeTexture(*src, fast, fastLevels), b = decodeTextureReference(header, slow, slowLevels);
            static uint64_t checked = 0, mismatched = 0;
            ++checked;
            if (a != b || fastLevels != slowLevels || fast != slow)
            {
                ++mismatched;
                std::fprintf(stderr, "[tex-check] MISMATCH header %08x psm %02x %ux%u levels %u/%u swizzle %02x\n", header, psm, width, height, fastLevels, slowLevels,
                             src->swizzleBits);
            }
            if (checked % 200u == 0u)
                std::fprintf(stderr, "[tex-check] %llu textures, %llu mismatches\n", (unsigned long long)checked, (unsigned long long)mismatched);
        }
        const auto decode = [src, key, width, height, header, psm, buttonAtlas, repeatWidth, compare = g_palNativeCompare,
                             prompts = buttonAtlas ? g_buttonPrompts : desktop_input::PromptProfile{}]
            (sotc_texture_mods::Texture &texture)
        {
            const auto &replacementDir = sotc_texture_mods::replacements();
            const auto &exportDir = sotc_texture_mods::dumps();
            const bool replace = !compare && !buttonAtlas && !replacementDir.empty();
            const bool exportOriginal = !compare && !buttonAtlas && !exportDir.empty();
            static const char *rawDumpDir = std::getenv("SOTC_TEXDUMP_DIR");
            const char *rawDump = compare ? nullptr : rawDumpDir;
            static const bool mipmaps = std::getenv("SOTC_NATIVE_NOMIPS") == nullptr;
            const auto applyReplacement = [&]
            {
                return replace && sotc_texture_mods::loadReplacement(replacementDir, key, width, height, mipmaps, texture);
            };
            const auto prepareRepeatRegion = [&]
            {
                if (repeatWidth)
                {
                    const uint32_t region = (texture.width * repeatWidth + width / 2u) / width;
                    cropTextureRepeatWidth(texture, std::max(1u, region));
                }
                return true;
            };
            if (!exportOriginal && !rawDump && applyReplacement())
                return prepareRepeatRegion();
            if (!decodeTexture(*src, texture.pixels, texture.levels) || !texture.levels)
                return false;
            texture.width = width;
            texture.height = height;
            if (exportOriginal)
                sotc_texture_mods::dump(exportDir, key, width, height, texture.pixels.data());
            if (key == kIntroHorizonTexture && width == 128 && height == 64)
                repairIntroHorizonSeam(texture.pixels.data(), width);
            if (buttonAtlas)
                sotc_button_prompts::apply(texture.pixels.data(), texture.pixels.size(), prompts);
            if (rawDump)
            {
                // Keep the existing address-based RGBA capture for diagnostics.
                char path[512];
                std::snprintf(path, sizeof(path), "%s/nat_%08x_psm%02x_%ux%u.rgba", rawDump, header, psm, width, height);
                if (FILE *f = std::fopen(path, "wb"))
                {
                    std::fwrite(texture.pixels.data(), 1, static_cast<size_t>(width) * height * 4u, f);
                    std::fclose(f);
                }
            }
            if (exportOriginal || rawDump)
                applyReplacement();
            return prepareRepeatRegion();
        };
        const auto finish = [key, drawKey](const sotc_texture_mods::Texture &texture)
        {
            if (key == kIntroCreditAtlas && uploadPaddedIntroCredits(texture))
                return kPaddedIntroCreditAtlas;
            native_renderer::uploadTexture(drawKey, texture.width, texture.height, texture.pixels.data(), texture.levels);
            return drawKey;
        };
        // Decode on the worker and upload on the render thread. With a budget
        // for the frame's own time (Android) a small texture is made at once;
        // one from a texture pack never is (a file read and unpacked).
        const uint64_t pixels = static_cast<uint64_t>(width) * height;
        const bool atOnce = buttonAtlas || changedInPlace ||
                            (sotc_texture_mods::replacements().empty() && native_renderer::buildInline(pixels * 4u + pixels * 4u / 3u));
        auto out = std::make_shared<sotc_texture_mods::Texture>();
        auto ok = std::make_shared<bool>(false);
        // The small button atlas is needed in this frame when a device changes.
        if (!atOnce && native_renderer::buildAsync({drawKey}, [decode, out, ok] { *ok = decode(*out); },
                                        [out, ok, finish]
                                        {
                                            if (*ok)
                                                finish(*out);
                                        }))
        {
            if (decodeStart)
                native_renderer::frameCounters().decodeUs += native_renderer::nowUs() - decodeStart;
            return drawKey;
        }
        static sotc_texture_mods::Texture texture;
        if (!decode(texture))
            return 0;
        if (decodeStart)
            native_renderer::frameCounters().decodeUs += native_renderer::nowUs() - decodeStart;
        return finish(texture);
    }

    // The earlier decoder (per pixel through the GS address functions,
    // straight from guest memory): SOTC_TEX_DECODE_CHECK's reference.
    bool decodeTextureReference(uint32_t header, std::vector<uint8_t> &rgba, uint32_t &decodedOut)
    {
        const uint32_t format = word(header + 0x1Cu), psm = format & 0x3Fu;
        const uint32_t width = 1u << ((format >> 16) & 0xFu), height = 1u << ((format >> 20) & 0xFu);
        const uint32_t entries = psm == 0x14u ? 16u : 256u;
        const uint32_t clut = psm == 0x00u ? 0u : textureClut(header, entries * 4u);
        if (psm != 0x00u && !clut)
            return false;
        uint32_t palette[256];
        if (psm != 0x00u)
            for (uint32_t i = 0; i < entries; ++i)
            {
                // CSM1: of every 32 entries, 8-15 and 16-23 are swapped.
                const uint32_t from = entries == 256u ? ((i & ~0x18u) | ((i & 8u) << 1) | ((i & 16u) >> 1)) : i;
                palette[i] = word(clut + from * 4u);
            }
        // Mip levels (format bits 12-15, texTransResolve): each half the last,
        // stored one after the other; byte +0x1f has a swizzle bit per level.
        static const bool noMips = std::getenv("SOTC_NATIVE_NOMIPS") != nullptr;
        const uint32_t levels = noMips ? 1u : std::clamp((format >> 12) & 0xFu, 1u, 7u);
        const uint8_t swizzleBits = g_ram[(header + 0x1Fu) & 0x1FFFFFFu];
        rgba.clear();
        std::vector<uint8_t> scratch;
        // Room for every level at once (growing level by level copied the
        // levels before each time); no room in the heap: no texture this time
        // (asked for again at the next draw), rather than an abort.
        {
            size_t total = 0;
            for (uint32_t level = 0, lw = width, lh = height; level < levels && lw >= 1u && lh >= 1u; ++level, lw /= 2u, lh /= 2u)
                total += static_cast<size_t>(lw) * lh * 4u;
            try
            {
                rgba.reserve(total);
                if (psm != 0x00u)
                    scratch.reserve(static_cast<size_t>(std::max(width, 64u)) * std::max(height, 64u) + 0x4000u);
            }
            catch (const std::bad_alloc &)
            {
                return false;
            }
        }
        uint32_t pixels = header + word(header + 0x14u), w = width, h = height, decoded = 0;
        for (uint32_t level = 0; level < levels && w >= 1u && h >= 1u; ++level)
        {
            const size_t base = rgba.size();
            rgba.resize(base + static_cast<size_t>(w) * h * 4u);
            uint8_t *out = &rgba[base];
            const bool swizzled = ((swizzleBits >> level) & 1u) != 0u;
            if (psm == 0x00u)
            {
                // PSMCT32: the pixels themselves (alpha 0x80 = opaque).
                for (uint32_t i = 0; i < w * h; ++i)
                    std::memcpy(out + i * 4u, g_ram + ((pixels + i * 4u) & 0x1FFFFFFu), 4);
            }
            else
            {
                if (swizzled)
                {
                    // Uploaded as PSMCT32 and read back as 8/4-bit: replay that.
                    const uint32_t cw = std::max(w / 2u, 1u), ch = std::max(psm == 0x13u ? h / 2u : h / 4u, 1u);
                    scratch.assign(static_cast<size_t>(std::max(w, 64u)) * std::max(h, 64u) + 0x4000u, 0);
                    const uint32_t bw32 = std::max<uint32_t>(cw / 64u, 1u);
                    for (uint32_t i = 0; i < cw * ch; ++i)
                    {
                        const uint32_t a = GSPSMCT32::addrPSMCT32(0, bw32, i % cw, i / cw);
                        if (a + 4u <= scratch.size())
                            std::memcpy(&scratch[a], g_ram + ((pixels + i * 4u) & 0x1FFFFFFu), 4);
                    }
                }
                const uint32_t tbw = std::max<uint32_t>(w / 64u, 2u);
                for (uint32_t y = 0; y < h; ++y)
                    for (uint32_t x = 0; x < w; ++x)
                    {
                        uint32_t index;
                        if (swizzled && psm == 0x14u)
                        {
                            const uint32_t n = GSPSMT4::addrPSMT4(0, tbw, x, y);
                            const uint8_t b = (n >> 1) < scratch.size() ? scratch[n >> 1] : 0;
                            index = (n & 1u) ? (b >> 4) : (b & 15u);
                        }
                        else if (swizzled)
                        {
                            const uint32_t a = GSPSMT8::addrPSMT8(0, tbw, x, y);
                            index = a < scratch.size() ? scratch[a] : 0u;
                        }
                        else if (psm == 0x14u)
                        {
                            const uint8_t b = g_ram[(pixels + (y * w + x) / 2u) & 0x1FFFFFFu];
                            index = (x & 1u) ? (b >> 4) : (b & 15u);
                        }
                        else
                            index = g_ram[(pixels + y * w + x) & 0x1FFFFFFu];
                        std::memcpy(out + (static_cast<size_t>(y) * w + x) * 4u, &palette[index & (entries - 1u)], 4);
                    }
            }
            ++decoded;
            pixels += psm == 0x00u ? w * h * 4u : (psm == 0x13u ? w * h : w * h / 2u);
            w /= 2u;
            h /= 2u;
        }
        decodedOut = decoded;
        return true;
    }

    // A model packet's id. Fast hooks: a hash of all its bytes, not of where
    // they are. After an area loads the game moves its model data and
    // textures around in memory (its heap compaction), several times in the
    // first second: ids by address rebuilt the whole scene each time (~2 400
    // packets and ~100 textures, five times in ~20 frames, every one of them
    // the same bytes as before). A memo by address keeps a packet's id while a
    // sample of its contents is unchanged between periodic full checks;
    // the same packet drawn again in a
    // frame (instances) takes the id it had. Without fast hooks: the address
    // fast hooks disabled: all contents checked on every call.
    struct PacketMemo
    {
        uint32_t address = 0, size = 0;
        uint64_t frame = ~0ull, id = 0;
        uint64_t quick = 0, verifiedAt = 0; // four words; last hash of ALL bytes
        bool rewritten = false;            // seen changed in place
    };
    // Four words of a packet, spread over it (the quick check).
    inline uint64_t quickSample(uint32_t data, uint32_t size)
    {
        const uint32_t step = (size / 5u) & ~3u;
        uint64_t h = 0xcbf29ce484222325ull ^ data;
        for (uint32_t i = 1; i <= 4; ++i)
            h = (h ^ word(data + (size >= 8u ? std::min(step * i, size - 4u) : 0u))) * 0x100000001b3ull;
        return h;
    }
    WayMemo<PacketMemo, 2048> g_packetMemo;
    // The last packetId whose bytes changed where they are (same address and
    // size, another sample): packets the game rewrites in place (every frame,
    // some of them) are built at once, not on the async worker, which would
    // leave them out of every frame.
    bool g_packetChangedInPlace = false;
    uint64_t packetId(uint32_t data, uint32_t size, bool fast)
    {
        g_packetChangedInPlace = false;
        bool found = false;
        PacketMemo &memo = g_packetMemo.find(data, (data >> 4) ^ (data >> 15), found);
        found = found && memo.size == size;
        if (fast && found && memo.frame == g_frame && !memo.rewritten)
            return memo.id;
        // A sample is only a shortcut between bounded full-content checks.
        // Returning after a gap may mean streaming reused the address: always
        // check every byte then, even if all sampled words happen to match.
        if (fast && found && !memo.rewritten && native_renderer::tuning().packetQuickCheck && g_frame - memo.verifiedAt < 16u &&
            memo.frame + 1u == g_frame &&
            ((g_frame + (data >> 5)) & 15u) != 0u)
        {
            if (quickSample(data, size) == memo.quick)
            {
                memo.frame = g_frame;
                return memo.id;
            }
        }
        // Bit 59 set, 60-63 clear: apart from the per-frame meshes' ids
        // (bits 60, 62, 63 and a count) and the second pass's (bit 61 flipped).
        const uint64_t id = (checkHash(data, size, 0x9E3779B97F4A7C15ull ^ size) & 0x07FFFFFFFFFFFFFFull) | (1ull << 59);
        g_packetChangedInPlace = found && id != memo.id && memo.frame + 2u >= g_frame;
        const bool rewritten = found && (memo.rewritten || g_packetChangedInPlace);
        memo = {data, size, g_frame, id, quickSample(data, size), g_frame, rewritten};
        return id;
    }

    // The surface's texture: +0x2c for context 1, +0x3c for context 2.
    uint64_t surfaceTexture(uint32_t header, uint32_t surface, uint32_t field = 0x2Cu)
    {
        const uint32_t s = word(header + 0x50u) + surface * 0x120u;
        const uint32_t index = word(s + field);
        if (index >= word(header + 0x44u))
            return 0;
        const uint32_t object = word(word(header + 0x40u) + index * 0x20u + 0x10u);
        return object ? texture(word(object + 0x20u)) : 0;
    }

    // texTransResolve builds TEST_1/2 from the selected NTO2 +0x80..8c.
    // With AFAIL FB_ONLY, DATE off, and Z GEQUAL, an alpha comparison of
    // NEVER disables depth writes and GEQUAL makes them conditional.
    void textureAlphaTest(uint32_t nto2, native_renderer::DrawState &state)
    {
        const uint32_t atst = word(nto2 + 0x80u), reference = word(nto2 + 0x84u);
        const uint32_t afail = word(nto2 + 0x88u), forceAlways = word(nto2 + 0x8Cu);
        // Requiring the complete raw fields also excludes malformed values
        // that would leak bits into DATE/DATM or neighboring TEST fields.
        if (reference > 255u || afail != 1u || forceAlways != 0u)
            return;
        if (atst == 0u)
        {
            // The FB_ONLY colour path also preserves fragments below the
            // legacy alpha cutoff. With Z masked, AREF is unused.
            state.framebufferOnlyAlphaFail = true;
            state.noDepthWrite = true;
            return;
        }
        // The SCUS opening sky and boss clouds use EQUAL 255. The GS
        // clamps source alpha to a byte, so only 255 also passes GEQUAL 255.
        const bool equalMax = !g_palNativeCompare && atst == 4u && reference == 255u;
        if (atst != 5u && !equalMax)
            return;
        state.framebufferOnlyAlphaFail = true;
        state.alphaReference = static_cast<uint8_t>(reference);
    }

    void surfaceAlphaTest(uint32_t header, uint32_t surface, native_renderer::DrawState &state, uint32_t field = 0x2Cu)
    {
        state.framebufferOnlyAlphaFail = false;
        state.alphaReference = 0;
        const auto range = [](uint32_t address, uint32_t bytes)
        {
            const uint32_t physical = address & 0x1FFFFFFFu;
            return address != 0u && (address & 3u) == 0u && physical <= 0x2000000u - bytes;
        };
        if (!g_ram || !range(header, 0x64u) || (field != 0x2Cu && field != 0x3Cu) || surface >= word(header + 0x54u))
            return;
        const uint32_t surfaceBase = word(header + 0x50u);
        const uint64_t surfaceAt = static_cast<uint64_t>(surfaceBase & 0x1FFFFFFFu) + static_cast<uint64_t>(surface) * 0x120u;
        if (!range(surfaceBase, 0x120u) || surfaceAt > 0x2000000u - 0x120u)
            return;
        const uint32_t material = static_cast<uint32_t>(surfaceAt), mode = word(material + 0x1Cu);
        // Bit 17 replaces TEST through setBossEffectTexture; its NTO2 is a
        // placeholder even when the diagnostic boss-mask override is disabled.
        const uint32_t flags = word(material + 0x18u);
        if ((flags & (1u << 17)) || (mode != 1u && mode != 2u) ||
            (field == 0x3Cu && mode != 2u && !(flags & (1u << 5))))
            return;
        const uint32_t index = word(material + field), table = word(header + 0x40u);
        const uint64_t entry = static_cast<uint64_t>(table & 0x1FFFFFFFu) + static_cast<uint64_t>(index) * 0x20u;
        if (index >= word(header + 0x44u) || !range(table, 0x20u) || entry > 0x2000000u - 0x20u)
            return;
        const uint32_t object = word(static_cast<uint32_t>(entry) + 0x10u);
        if (!range(object, 0x24u))
            return;
        const uint32_t nto2 = word(object + 0x20u);
        if (range(nto2, 0x90u) && word(nto2) == 0x324F544Eu)
            textureAlphaTest(nto2, state);
    }

    // modelGetDlLayer (0x1096a80): the display list layer of a surface; the
    // layers go to the GS in increasing order, so it is the draw order.
    uint32_t surfaceLayer(uint32_t header, uint32_t s, bool fading)
    {
        uint64_t flags;
        std::memcpy(&flags, g_ram + ((s + 0x18u) & 0x1FFFFF8u), 8);
        const uint32_t owner = word(header + 8u);
        const bool second = owner && word(owner + 0x38u) == 1u;
        const auto bit = [flags](int n) { return ((flags >> n) & 1u) != 0; };
        if (flags & 0x1020000u)
            return 8;
        if (bit(23))
            return 10;
        if (bit(25))
            return 16;
        if (bit(9))
            return 17;
        if (bit(10))
            return (bit(8) || fading) ? 13 : 12;
        if (bit(14))
            return 1;
        if (g_palNativePreview && bit(6))
            return 22;
        if (bit(15))
            return 18;
        if (bit(8) || fading)
            return second ? 6 : 3;
        return second ? 5 : 2;
    }

    // modelDisp's skips: bit 29 never drawn; bit 17 (boss effect) and bit 24
    // (shadow effect) only while getNowBossEffect (0x1186290) has bit 0 / 1;
    // bit 26 not while the underwater fog (getFogUnderWater, 0x1186328) is on.
    bool surfaceDrawn(uint32_t s)
    {
        uint64_t flags;
        std::memcpy(&flags, g_ram + ((s + 0x18u) & 0x1FFFFF8u), 8);
        const uint32_t boss = word(0x1186290u);
        if ((flags >> 29) & 1u)
            return false;
        if ((flags >> 17) & 1u)
            return (boss & 1u) != 0;
        if (((flags >> 24) & 1u) && !(boss & 2u))
            return false;
        return !(((flags >> 26) & 1u) && word(0x1186328u) != 0u);
    }

    // Texture scrolling: texTransResolve puts a VIF STROW in each texture's
    // transfer packet, the row the 16-bit values at *(NTO2 header +0xc) and
    // +4, which the game moves every frame. The ST unpacks use STMOD 1, so
    // the row adds to S and T (12-bit fraction).
    bool surfaceRow(uint32_t header, uint32_t surface, float offset[2], uint32_t field = 0x2Cu)
    {
        const uint32_t s = word(header + 0x50u) + surface * 0x120u;
        const uint32_t index = word(s + field);
        if (index >= word(header + 0x44u))
            return false;
        const uint32_t object = word(word(header + 0x40u) + index * 0x20u + 0x10u);
        const uint32_t nto2 = object ? word(object + 0x20u) : 0u;
        const uint32_t scroll = nto2 ? word(nto2 + 0xCu) : 0u;
        if (!scroll)
            return false;
        uint32_t pair;
        std::memcpy(&pair, g_ram + (scroll & 0x1FFFFFCu), 4);
        const int32_t r0 = static_cast<int32_t>(pair & 0xFFFFu), r1 = static_cast<int32_t>(word(scroll + 4u) & 0xFFFFu);
        offset[0] = static_cast<float>(r0) / 4096.0f;
        offset[1] = static_cast<float>(r1) / 4096.0f;
        return r0 != 0 || r1 != 0;
    }

    // Mip selection as texTransResolve sets TEX1 from the NTO2 header: MXL =
    // levels - 1, MMIN +0x78 (2-5: mipmapped), L +0x94, K = +0x90 x
    // *0x118c180 (1/16 steps); the GS level is log2(1/Q) x 2^L + K, Q = 1/w.
    void surfaceLod(uint32_t header, uint32_t surface, native_renderer::DrawState &state, uint32_t field = 0x2Cu)
    {
        const uint32_t s = word(header + 0x50u) + surface * 0x120u;
        const uint32_t index = word(s + field);
        if (index >= word(header + 0x44u))
            return;
        const uint32_t object = word(word(header + 0x40u) + index * 0x20u + 0x10u);
        const uint32_t nto2 = object ? word(object + 0x20u) : 0u;
        if (!nto2 || word(nto2) != 0x324F544Eu)
            return;
        const uint32_t levels = std::clamp((word(nto2 + 0x1Cu) >> 12) & 0xFu, 1u, 7u);
        if (levels < 2u || word(nto2 + 0x78u) < 2u)
            return;
        state.maxLod = static_cast<float>(levels - 1u);
        state.lodScale = static_cast<float>(1u << (word(nto2 + 0x94u) & 3u));
        const int32_t k = static_cast<int32_t>(static_cast<float>(static_cast<int32_t>(word(nto2 + 0x90u))) * real(0x0118C180u));
        state.lodK = static_cast<float>((k << 20) >> 20) / 16.0f; // 12-bit signed, 7.4
    }

    // ALPHA_1 (0x42, first pass) or ALPHA_2 (0x43, the second texture's
    // pass) in the surface's A+D packet (+0x60): 0x44 blends, 0x48 adds,
    // 0x42 subtracts (Cd - Cs x As).
    // CLAMP_1 (0x08, first pass) or CLAMP_2 (0x09, the second texture's) in
    // the surface's A+D packet: WMS / WMT 1 (clamp) or 2 (region clamp)
    // keep the coordinate inside the texture; repeating there pulls the far
    // edge into the border under bilinear filtering (light seams).
    uint8_t surfaceClamp(uint32_t s, uint32_t reg = 0x08u)
    {
        for (uint32_t q = s + 0x60u; q < s + 0xC0u; q += 16u)
            if (word(q + 8u) == reg)
            {
                const uint32_t v = word(q), wms = v & 3u, wmt = (v >> 2) & 3u;
                return static_cast<uint8_t>(((wms == 1u || wms == 2u) ? 1u : 0u) | ((wmt == 1u || wmt == 2u) ? 2u : 0u));
            }
        return 0;
    }

    // SOTC_LOG_SURFACE_REGS, read once into a plain flag (no guard / barrier per call).
    bool g_logSurfaceRegs()
    {
        static int8_t state = -1; // game thread only
        if (state < 0)
            state = std::getenv("SOTC_LOG_SURFACE_REGS") != nullptr;
        return state != 0;
    }
    native_renderer::Blend blendFromGsAlpha(uint8_t mode)
    {
        switch (mode)
        {
        case 0x48u: return native_renderer::Blend::Additive;
        case 0x42u: return native_renderer::Blend::Subtract;
        default: return native_renderer::Blend::Normal;
        }
    }
    native_renderer::Blend surfaceBlend(uint32_t s, uint32_t reg = 0x42u)
    {
        // SOTC_LOG_SURFACE_REGS=1: the distinct GS registers of the surfaces' A+D packets.
        if (reg == 0x42u && g_logSurfaceRegs())
        {
            static std::set<std::pair<uint32_t, uint64_t>> seen;
            for (uint32_t q = s + 0x60u; q < s + 0xC0u; q += 16u)
            {
                const uint32_t r = word(q + 8u);
                const uint64_t v = (static_cast<uint64_t>(word(q + 4u)) << 32) | word(q);
                if (r < 0x80u && seen.insert({r, v}).second && seen.size() < 400)
                    std::fprintf(stderr, "[surface] reg %02x = %016llx\n", r, static_cast<unsigned long long>(v));
            }
        }
        for (uint32_t q = s + 0x60u; q < s + 0xC0u; q += 16u)
            if (word(q + 8u) == reg)
                return blendFromGsAlpha(static_cast<uint8_t>(word(q)));
        return native_renderer::Blend::Normal;
    }

    // Skinned parts: their instance chain (instance + 0xc: a NEXT tag past
    // the instance's own 15 qwords) ends in a RET packet that unpacks the
    // bone palette to VU1 qword 0 (modelSetMatrixTransTag), each matrix
    // bone x view (camera space, the projection comes after). Rigid parts
    // upload one matrix there (5 qwords). False when there is no palette.
    // VU1 data memory as the palette leaves it (1024 qwords, zero where it
    // wrote nothing). Only the qwords the last palette wrote are cleared
    // again (was the whole 16 KB per skinned instance).
    struct VuPalette
    {
        std::vector<float> vu = std::vector<float>(1024u * 4u, 0.0f);
        uint32_t lo = 0, hi = 0; // qwords written by the last palette
        const float *data() const { return vu.data(); }
        const float &operator[](size_t i) const { return vu[i]; }
    };
    bool readChainPalette(uint32_t own, VuPalette &vu, bool allowRigid = false);
    bool readPalette(uint32_t instance, VuPalette &vu)
    {
        return readChainPalette(word(instance + 0xCu), vu);
    }
    bool readChainPalette(uint32_t own, VuPalette &palette, bool allowRigid)
    {
        if (g_palNativeCompare && !palComparisonSpan(own, 16u))
            return false;
        if (((word(own) >> 28) & 7u) != 2u)
            return false;
        const uint32_t ret = word(own + 4u);
        if (g_palNativeCompare && !palComparisonSpan(ret, 16u))
            return false;
        const uint32_t tag = word(ret), qwc = tag & 0xFFFFu;
        // A rigid highlight needs the camera-space matrix from the five-qword
        // RET. The sword unpacks four V4-32 qwords at relative offset zero.
        if (qwc <= 5u && (!allowRigid || (tag & 0x7000FFFFu) != 0x60000005u || word(ret + 0xCu) != 0x6C048000u))
            return false;
        if (g_palNativeCompare && (((tag >> 28) & 7u) != 6u || !palComparisonSpan(ret, 16u + qwc * 16u)))
            return false;
        std::vector<float> &vu = palette.vu;
        if (palette.hi > palette.lo)
            std::fill(vu.begin() + palette.lo * 4u, vu.begin() + palette.hi * 4u, 0.0f);
        uint32_t lo = 1024u, hi = 0u;
        const uint32_t end = ret + 16u + qwc * 16u;
        for (uint32_t p = ret + 8u; p < end;)
        {
            const uint32_t code = word(p);
            p += 4;
            const uint32_t cmd = (code >> 24) & 0x7Fu;
            if ((cmd & 0x6Fu) != 0x6Cu)
                continue; // NOP / STCYCL / MSCAL: one word
            const uint32_t n = ((code >> 16) & 0xFFu) ? ((code >> 16) & 0xFFu) : 256u, at = code & 0x3FFu;
            if (g_palNativeCompare && (cmd != 0x6Cu || n * 16u > end - p || at + n > 1024u || (hi != 0u && at != hi)))
                return false;
            const uint32_t last = std::min(at + n, 1024u);
            for (uint32_t q = at; q < last; ++q)
            {
                const uint32_t from = p + (q - at) * 16u;
                if ((from & 0x1FFFFFCu) + 16u <= 0x2000000u)
                    std::memcpy(&vu[q * 4u], g_ram + (from & 0x1FFFFFCu), 16);
                else
                    for (uint32_t k = 0; k < 4u; ++k)
                        vu[q * 4u + k] = real(from + k * 4u);
            }
            if (last > at)
            {
                lo = std::min(lo, at);
                hi = std::max(hi, last);
            }
            p += n * 16u;
        }
        palette.lo = lo;
        palette.hi = hi;
        return !g_palNativeCompare || hi > lo;
    }

    // A skinned packet's strip vertices as the posing reads them: bind pose,
    // each bone as its matrix's offset in the palette (floats), the weights,
    // and what is copied as is (ST, colour).
    struct SkinBind
    {
        float x, y, z, nx, ny, nz;
        float weight[3];
        uint16_t at[3];
        uint8_t bones;
        float u, v;         // as native_renderer::Vertex has them:
        uint8_t r, g, b, a; // u, v, then the colour
        float u2, v2;
    };
    static_assert(offsetof(SkinBind, r) == offsetof(SkinBind, u) + 8u && offsetof(native_renderer::Vertex, u) == 24u &&
                      offsetof(native_renderer::Vertex, r) == 32u && sizeof(native_renderer::Vertex) == 36u,
                  "poseSkinned copies u, v and the colour as 12 bytes");
    struct SkinnedPacket
    {
        std::vector<Strip> strips;      // bind pose
        std::vector<SkinBind> bind;     // the strips' vertices, one strip after another
        std::vector<uint32_t> stripEnd; // where each strip ends in `bind`
        uint32_t maxVertices = 0;       // 3 x the strips' triangles (joins included)
        // Drawn lit (lit(strips), g_litPackets). Unlit draws do not read the
        // normals (the vertex programs use them only for lighting): they are
        // left at 0 instead of posed.
        bool lit = false;
        // Posed by the GPU when it can be (native_renderer::gpuSkinning): its
        // matrices within kSkinPaletteQwords of each other (qwords lo..hi of
        // the palette), and no lit vertex without a normal (those take each
        // triangle's own normal).
        bool gpu = false;
        uint32_t lo = 0, hi = 0;
        uint64_t used = 0;              // the last frame (g_frame) that drew it
        uint64_t bytes = 0;             // held here (the [gl:mem] log)
    };

    SkinnedPacket makeSkinnedPacket(std::vector<Strip> &&strips)
    {
        SkinnedPacket packet;
        for (const Strip &strip : strips)
        {
            for (const BatchVertex &v : strip)
            {
                SkinBind b{};
                b.x = v.x, b.y = v.y, b.z = v.z;
                b.nx = v.nx, b.ny = v.ny, b.nz = v.nz;
                b.bones = v.bones;
                for (uint32_t k = 0; k < v.bones; ++k)
                {
                    b.weight[k] = v.weight[k];
                    b.at[k] = static_cast<uint16_t>((v.bone[k] * 4u % 1024u) * 4u);
                }
                b.u = v.u, b.v = v.v;
                b.r = v.r, b.g = v.g, b.b = v.b, b.a = v.a;
                b.u2 = v.u2, b.v2 = v.v2;
                packet.bind.push_back(b);
            }
            packet.stripEnd.push_back(static_cast<uint32_t>(packet.bind.size()));
            if (strip.size() > 2u)
                packet.maxVertices += static_cast<uint32_t>(strip.size() - 2u) * 3u;
        }
        packet.lit = lit(strips);
        uint32_t lo = ~0u, hi = 0u;
        bool noNormal = false;
        for (const SkinBind &b : packet.bind)
        {
            for (uint32_t k = 0; k < b.bones; ++k)
            {
                lo = std::min<uint32_t>(lo, b.at[k] / 4u);
                hi = std::max<uint32_t>(hi, b.at[k] / 4u + 4u);
            }
            noNormal = noNormal || (b.nx == 0.0f && b.ny == 0.0f && b.nz == 0.0f);
        }
        packet.lo = lo == ~0u ? 0u : lo;
        packet.hi = std::max(hi, packet.lo);
        packet.gpu = (!packet.lit || !noNormal) && packet.hi - packet.lo <= native_renderer::kSkinPaletteQwords;
        packet.strips = std::move(strips);
        packet.bytes = packet.strips.capacity() * sizeof(Strip) + packet.bind.capacity() * sizeof(SkinBind) + packet.stripEnd.capacity() * 4u;
        for (const Strip &strip : packet.strips)
            packet.bytes += strip.capacity() * sizeof(BatchVertex);
        return packet;
    }

    // A skinned packet's bind pose for the GPU (native_renderer::uploadSkinnedMesh):
    // the strip vertices, and the strips' triangles as indices (those with two
    // corners the same vertex left out: no matrix pulls them apart).
    void uploadSkinned(uint64_t id, const SkinnedPacket &packet, bool secondTexture = false)
    {
        static std::vector<native_renderer::SkinVertex> vertices;
        static std::vector<uint32_t> indices;
        vertices.resize(packet.bind.size());
        for (size_t i = 0; i < packet.bind.size(); ++i)
        {
            const SkinBind &b = packet.bind[i];
            native_renderer::SkinVertex &o = vertices[i];
            o = {};
            o.x = b.x, o.y = b.y, o.z = b.z;
            o.nx = b.nx, o.ny = b.ny, o.nz = b.nz;
            o.u = secondTexture ? b.u2 : b.u, o.v = secondTexture ? b.v2 : b.v;
            o.r = b.r, o.g = b.g, o.b = b.b, o.a = b.a;
            for (uint32_t k = 0; k < b.bones; ++k)
            {
                o.bone[k] = static_cast<float>(b.at[k] / 4u - packet.lo);
                o.weight[k] = b.weight[k];
            }
        }
        const auto same = [&](uint32_t a, uint32_t b) { return std::memcmp(&packet.bind[a], &packet.bind[b], sizeof(SkinBind)) == 0; };
        indices.clear();
        uint32_t first = 0;
        for (const uint32_t end : packet.stripEnd)
        {
            for (uint32_t i = first + 2u; i < end; ++i)
                if (!same(i - 2u, i - 1u) && !same(i - 1u, i) && !same(i - 2u, i))
                    indices.insert(indices.end(), {i - 2u, i - 1u, i});
            first = end;
        }
        native_renderer::uploadSkinnedMesh(id, vertices.data(), static_cast<uint32_t>(vertices.size()), indices.data(), static_cast<uint32_t>(indices.size()));
    }

    // Poses a skinned packet (camera space) into `out` (room for
    // max(bind.size(), maxVertices)): the triangles triangulate() with the
    // posing lambda of modelDispHook gives, each strip vertex posed once.
    // Written as the strip vertices plus indices (a third of the vertices to
    // write and to upload); as the triangle list itself when a lit packet
    // has a posed normal of 0 (that vertex takes each triangle's own face
    // normal, so it cannot be shared). The vertices keep the same values
    // either way: the same picture.
    struct Posed
    {
        float p[4], n[4]; // x, y, z; the last of each not used
    };
    // A bone's matrix (columns) on a point, or without its translation on a
    // normal; the sums in the order of the formula, so every caller gets the
    // same position to the bit.
    inline __m128 bonePoint(const float *m, __m128 x, __m128 y, __m128 z)
    {
        return _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_loadu_ps(m), x), _mm_mul_ps(_mm_loadu_ps(m + 4), y)),
                                     _mm_mul_ps(_mm_loadu_ps(m + 8), z)),
                          _mm_loadu_ps(m + 12));
    }
    inline __m128 boneNormal(const float *m, __m128 x, __m128 y, __m128 z)
    {
        return _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_loadu_ps(m), x), _mm_mul_ps(_mm_loadu_ps(m + 4), y)),
                          _mm_mul_ps(_mm_loadu_ps(m + 8), z));
    }
    struct PosedMesh
    {
        uint32_t vertices = 0, indices = 0;
        const uint32_t *index = nullptr; // indexed: the indices (from `base`)
        uint32_t base = 0;
    };
    enum class SpecularUv : uint8_t { None, ViewNormal, NormalXY };

    struct SpecularPass
    {
        SpecularUv uv = SpecularUv::None;
        uint8_t rgb[3] = {};
        float opacity = 0.0f;
    };

    // USA VU1 micro5: MSCAL 0x20 and 0x28 use the posed normal's XY.
    // MSCAL 0x26 uses the camera vector and its dot product with that normal.
    // Generate context 2's ST from the posed camera-space inputs before
    // interpolation. Its RGB comes from the material, independent of lighting.
    void shadeSpecular(native_renderer::Vertex &v, const SpecularPass &pass,
                       float x, float y, float z, const float normal[3])
    {
        float u = normal[0], t = normal[1];
        if (pass.uv == SpecularUv::ViewNormal)
        {
            const float length = std::sqrt(x * x + y * y + z * z);
            const float inv = length > 0.0f ? 1.0f / length : 0.0f;
            u = z * inv;
            t = (x * normal[0] + y * normal[1] + z * normal[2]) * inv;
        }
        v.u = (u + 1.0f) * 0.5f;
        v.v = (t + 1.0f) * 0.5f;
        v.r = pass.rgb[0];
        v.g = pass.rgb[1];
        v.b = pass.rgb[2];
        v.a = static_cast<uint8_t>(std::fmin(v.a * pass.opacity, 255.0f));
    }

    PosedMesh poseSkinned(const SkinnedPacket &packet, const float *palette, native_renderer::Vertex *out,
                        bool secondTexture = false, const SpecularPass &specular = {}, bool samePose = false)
    {
        // samePose: the last call posed this packet with this palette (the
        // other pass of a surface); only the vertices are written again.
        static std::vector<Posed> posed;
        static uint32_t zeroNormals = 0;
        const size_t count = packet.bind.size();
        if (posed.size() < count)
            posed.resize(count);
        const bool lit = packet.lit;
        if (!samePose)
            zeroNormals = 0;
        for (size_t i = samePose ? count : 0u; i < count; ++i)
        {
            const SkinBind &v = packet.bind[i];
            const __m128 x = _mm_set1_ps(v.x), y = _mm_set1_ps(v.y), z = _mm_set1_ps(v.z);
            const __m128 nx = _mm_set1_ps(v.nx), ny = _mm_set1_ps(v.ny), nz = _mm_set1_ps(v.nz);
            __m128 point = _mm_setzero_ps(), normal = _mm_setzero_ps();
            if (v.bones == 1u)
            {
                // One bone, weight 1: 0 + 1 x t is t (the sign of a zero aside).
                const float *m = palette + v.at[0];
                point = bonePoint(m, x, y, z);
                if (lit)
                    normal = boneNormal(m, nx, ny, nz);
            }
            else
            for (uint32_t b = 0; b < v.bones; ++b)
            {
                const float *m = palette + v.at[b];
                const __m128 w = _mm_set1_ps(v.weight[b]);
                point = _mm_add_ps(point, _mm_mul_ps(w, bonePoint(m, x, y, z)));
                if (lit)
                    normal = _mm_add_ps(normal, _mm_mul_ps(w, boneNormal(m, nx, ny, nz)));
            }
            Posed &o = posed[i];
            _mm_storeu_ps(o.p, point);
            _mm_storeu_ps(o.n, normal);
            if (lit)
                zeroNormals |= static_cast<uint32_t>(o.n[0] == 0.0f && o.n[1] == 0.0f && o.n[2] == 0.0f);
        }
        // A triangle's (doubled) area: degenerate ones (strip joins) are left
        // out, as triangulate() does (its sqrt of this is not > 0 either).
        const auto cross = [](const Posed &a, const Posed &b, const Posed &c, float n[3])
        {
            const float ux = b.p[0] - a.p[0], uy = b.p[1] - a.p[1], uz = b.p[2] - a.p[2];
            const float vx = c.p[0] - a.p[0], vy = c.p[1] - a.p[1], vz = c.p[2] - a.p[2];
            n[0] = uy * vz - uz * vy, n[1] = uz * vx - ux * vz, n[2] = ux * vy - uy * vx;
            return n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
        };
        const auto put = [&](native_renderer::Vertex &o, size_t i, const float *normal)
        {
            const Posed &p = posed[i];
            const SkinBind &src = packet.bind[i];
            o.x = p.p[0], o.y = p.p[1], o.z = p.p[2];
            o.nx = normal[0], o.ny = normal[1], o.nz = normal[2];
            o.u = secondTexture ? src.u2 : src.u, o.v = secondTexture ? src.v2 : src.v;
            o.r = src.r, o.g = src.g, o.b = src.b, o.a = src.a;
            if (specular.uv != SpecularUv::None)
                shadeSpecular(o, specular, o.x, o.y, o.z, p.n);
        };
        PosedMesh mesh;
        uint32_t first = 0;
        uint32_t base = 0, *indices = zeroNormals ? nullptr : native_renderer::frameMeshIndices(packet.maxVertices, base);
        if (indices)
        {
            static const float none[3] = {0.0f, 0.0f, 0.0f}; // unlit: not read
            for (size_t i = 0; i < count; ++i)
                put(out[i], i, lit ? posed[i].n : none);
            mesh.vertices = static_cast<uint32_t>(count);
            for (const uint32_t end : packet.stripEnd)
            {
                for (uint32_t i = first + 2u; i < end; ++i)
                {
                    float n[3];
                    if (!(cross(posed[i - 2u], posed[i - 1u], posed[i], n) > 0.0f))
                        continue;
                    indices[mesh.indices++] = base + i - 2u;
                    indices[mesh.indices++] = base + i - 1u;
                    indices[mesh.indices++] = base + i;
                }
                first = end;
            }
            mesh.index = indices;
            mesh.base = base;
            return mesh;
        }
        for (const uint32_t end : packet.stripEnd)
        {
            for (uint32_t i = first + 2u; i < end; ++i)
            {
                float n[3];
                const float squared = cross(posed[i - 2u], posed[i - 1u], posed[i], n);
                if (!(squared > 0.0f))
                    continue;
                float face[3];
                bool haveFace = false;
                for (uint32_t k = i - 2u; k <= i; ++k)
                {
                    const float *normal = posed[k].n;
                    if (normal[0] == 0.0f && normal[1] == 0.0f && normal[2] == 0.0f) // unlit: all 0, so the face's
                    {
                        if (!haveFace)
                        {
                            const float len = std::sqrt(squared);
                            face[0] = n[0] / len, face[1] = n[1] / len, face[2] = n[2] / len;
                            haveFace = true;
                        }
                        normal = face;
                    }
                    put(out[mesh.vertices++], k, normal);
                }
            }
            first = end;
        }
        return mesh;
    }
    std::unordered_map<uint64_t, SkinnedPacket> g_skinnedPackets; // by packet
    uint64_t g_skinnedPacketBytes = 0;                               // what they hold
    native_renderer::IdSet g_litPackets;                              // packets with normals
    // Rigid packets of a single quad, by their corners in model space. The
    // full-screen effects of cutscenes are quads held in front of the camera.
    using QuadCorners = std::array<float, 6u * 3u>;
    std::unordered_map<uint64_t, QuadCorners> g_quadPackets;

    void noteQuadPacket(uint64_t id, const std::vector<native_renderer::Vertex> &vertices)
    {
        if (vertices.size() != 6u)
            return;
        QuadCorners corners;
        for (uint32_t i = 0; i < 6u; ++i)
        {
            corners[i * 3u] = vertices[i].x;
            corners[i * 3u + 1u] = vertices[i].y;
            corners[i * 3u + 2u] = vertices[i].z;
        }
        g_quadPackets.insert_or_assign(id, corners);
    }

    native_renderer::IdSet g_skinnedIds;                              // g_skinnedPackets' keys (most packets are not: no map lookup for them)
    uint64_t g_skinnedDraws = 0;                                       // this frame's skinned meshes

    // Several parts of one character refer to a shared DMA chain. The
    // game may rewrite the palette after recording the first part. Match
    // what the PS2 reads at the VIF1 kick (Celosia bb0bfd840a).
    struct SkinDraw
    {
        const SkinnedPacket *packet;
        uint64_t mesh;
        uint32_t handle;
        bool secondTexture;
        bool fast;
        SpecularPass specular = {};
    };
    struct SkinPaletteAtDraw
    {
        uint32_t chain, lo, hi;
        size_t firstDraw, firstFloat;
    };
    std::vector<SkinDraw> g_pendingSkinDraws;
    std::vector<SkinPaletteAtDraw> g_pendingSkinPalettes;
    std::vector<float> g_skinPaletteSamples;

    void clearPendingSkin()
    {
        g_pendingSkinDraws.clear();
        g_pendingSkinPalettes.clear();
        g_skinPaletteSamples.clear();
    }

    // Whether `packet` is posed (see poseSkinned's samePose).
    bool poseCpuMesh(uint64_t mesh, const SkinnedPacket &packet, const float *palette,
                     bool secondTexture, bool fast, const SpecularPass &specular = {}, bool samePose = false)
    {
        if (fast)
        {
            auto *out = native_renderer::frameMesh(std::max<uint32_t>(packet.maxVertices, static_cast<uint32_t>(packet.bind.size())));
            if (!out)
                return samePose;
            const PosedMesh written = poseSkinned(packet, palette, out, secondTexture, specular, samePose);
            native_renderer::commitFrameMesh(mesh, written.vertices, written.indices);
            return true;
        }
        const auto place = [palette](const BatchVertex &v, native_renderer::Vertex &o)
        {
            o.x = o.y = o.z = o.nx = o.ny = o.nz = 0.0f;
            for (uint32_t b = 0; b < v.bones; ++b)
            {
                const float *m = palette + (v.bone[b] * 4u % 1024u) * 4u;
                const float w = v.weight[b];
                o.x += w * (m[0] * v.x + m[4] * v.y + m[8] * v.z + m[12]);
                o.y += w * (m[1] * v.x + m[5] * v.y + m[9] * v.z + m[13]);
                o.z += w * (m[2] * v.x + m[6] * v.y + m[10] * v.z + m[14]);
                o.nx += w * (m[0] * v.nx + m[4] * v.ny + m[8] * v.nz);
                o.ny += w * (m[1] * v.nx + m[5] * v.ny + m[9] * v.nz);
                o.nz += w * (m[2] * v.nx + m[6] * v.ny + m[10] * v.nz);
            }
        };
        static std::vector<native_renderer::Vertex> vertices;
        vertices.clear();
        triangulate(packet.strips, place, vertices, secondTexture);
        if (specular.uv != SpecularUv::None)
            for (auto &v : vertices)
            {
                const float normal[3] = {v.nx, v.ny, v.nz};
                shadeSpecular(v, specular, v.x, v.y, v.z, normal);
            }
        native_renderer::uploadMesh(mesh, vertices.data(), static_cast<uint32_t>(vertices.size()), true);
        return false;
    }

    void refreshSkinnedDrawsAtKick()
    {
        static VuPalette finalPalette;
        static const bool log = std::getenv("SOTC_SKIN_KICK_LOG") != nullptr;
        static unsigned logged = 0;
        for (size_t i = 0; i < g_pendingSkinPalettes.size(); ++i)
        {
            const auto &sample = g_pendingSkinPalettes[i];
            if (!readChainPalette(sample.chain, finalPalette) || finalPalette.hi <= finalPalette.lo)
                continue;
            if (sample.lo == finalPalette.lo && sample.hi == finalPalette.hi &&
                std::memcmp(g_skinPaletteSamples.data() + sample.firstFloat, finalPalette.data() + sample.lo * 4u,
                            (sample.hi - sample.lo) * 4u * sizeof(float)) == 0)
                continue;
            const size_t end = i + 1 < g_pendingSkinPalettes.size()
                ? g_pendingSkinPalettes[i + 1].firstDraw : g_pendingSkinDraws.size();
            const SkinnedPacket *lastPosed = nullptr; // by the CPU, with this palette
            for (size_t d = sample.firstDraw; d < end; ++d)
            {
                const SkinDraw &draw = g_pendingSkinDraws[d];
                const SkinnedPacket &packet = *draw.packet;
                if (g_palNativeCompare && (packet.lo < finalPalette.lo || packet.hi > finalPalette.hi))
                    continue;
                if (draw.handle)
                    native_renderer::rewriteFramePalette(draw.handle, finalPalette.data() + packet.lo * 4u,
                                                        packet.hi - packet.lo);
                else
                {
                    const bool done = poseCpuMesh(draw.mesh, packet, finalPalette.data(), draw.secondTexture, draw.fast, draw.specular,
                                                  lastPosed == &packet);
                    lastPosed = done ? &packet : nullptr;
                }
            }
            if (log && logged < 30)
            {
                ++logged;
                std::fprintf(stderr, "[skin-kick] frame %llu chain %08x: updated %zu draws\n",
                             static_cast<unsigned long long>(g_frame), sample.chain, end - sample.firstDraw);
            }
        }
        clearPendingSkin();
    }

    void flush2D();
    void syncFrame(uint8_t *rdram, PS2Runtime *runtime = nullptr);

    // zFog (0x10ac0a8, layer 4): after the opaque world (layers 2-3) it
    // writes a fog amount into the frame's alpha by depth, in N + 1 slices
    // (globals at 0x118c46c: N, width, margin; 0x118c480: far) from
    // far - margin - width to far - margin (view depth), and bgDraw then
    // blends the background buffer (the sky, layer 1) over the scene by it.
    constexpr uint32_t kZFog = 0x010AC0A8u;
    PS2Runtime::RecompiledFunction g_zFog = nullptr;
    native_renderer::Fog g_fog;
    bool g_titleBackdropDrawn = false;

    // The bloom chain (0x109e2a0, layer 0x14; it runs in pieces, so it is
    // seen through gsReg): a mask of what lies beyond GS Z 0x118c094 (0:
    // only empty pixels, the sky) in colour 0x118c0d0, reduced, blurred with
    // 12 shifted sprites (weights at 0x118c0f0/100/110), lerped with the last
    // frame's by 0x118c12c / 128 and added over the frame in colour
    // 0x118c140 (alpha 0x118c14c). The native renderer does the same with
    // its own passes; the values are read when the chain ran.
    bool g_bloomRan = false;
    native_renderer::Bloom g_palBloom;
    using native_renderer::detail::PalSolarFlare;
    PalSolarFlare g_palSolarFlare;
    uint64_t g_palSolarOffset = 0;
    uint32_t g_palSolarColor = 0;
    bool g_capturePalSolarFlare = false;

    native_renderer::Bloom bloomParams(uint32_t params)
    {
        native_renderer::Bloom b;
        const native_renderer::Tuning &tune = native_renderer::tuning();
        b.enabled = g_cameraContext != 0 && tune.bloom;
        b.order = 20;
        b.threshold = static_cast<float>(word(params));
        b.zA = real(g_cameraContext + 0x4A0u + 10u * 4u);
        b.zB = real(g_cameraContext + 0x4A0u + 14u * 4u);
        for (int i = 0; i < 3; ++i)
            b.maskColor[i] = static_cast<float>(word(params + 0x3Cu + i * 4u) & 0xFFu) / 255.0f;
        for (int i = 0; i < 3; ++i)
            b.color[i] = static_cast<float>(word(params + 0xACu + i * 4u) & 0xFFu) / 128.0f;
        // The add is Cs x As + Cd, As the composite colour's alpha (the GS
        // chain: mask in 0x118c0d0, a lerp blur of 12 shifted copies by alpha
        // 0x40 / 0x20 / 0x10, the temporal lerp, then this add at full
        // strength; SOTC_BLOOM_SCALE overrides).
        const float scale = tune.bloomStrength;
        b.color[3] = static_cast<float>(word(params + 0xB8u) & 0xFFu) / 128.0f * scale;
        // Both guest bloom chains bypass the history pass at zero temporal alpha.
        b.temporal = static_cast<float>(word(params + 0x98u) & 0xFFu) / 128.0f;
        return b;
    }

    void zFogHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_ram = rdram;
        if (g_palNativePreview)
            syncFrame(rdram, runtime);
        const uint32_t params = g_palNativePreview ? kPalZFogParams : 0x0118C46Cu;
        const int32_t slices = static_cast<int32_t>(word(params));
        const float width = real(params + 4u), margin = real(params + 8u), farDistance = real(params + 20u);
        static const bool log = std::getenv("SOTC_NATIVE_LOG") != nullptr;
        static uint64_t logged = 0;
        if (!g_palNativePreview && log && g_frame >= logged + 300u)
        {
            logged = g_frame;
            std::fprintf(stderr, "[native-fog] frame %llu slices %d width %g margin %g far %g c478 %g c47c %g near %g\n", (unsigned long long)g_frame, slices, width, margin,
                         farDistance, real(0x118C478u), real(0x118C47Cu), real(0x118C484u));
        }
        // The native renderer redoes it as one pass over the picture by depth
        // (native_renderer::Fog); SOTC_NATIVE_ZFOG=0 leaves it out.
        const bool zFogOn = native_renderer::tuning().zFog;
        if (zFogOn && slices > 0 && width > 0.0f)
        {
            g_fog.enabled = true;
            g_fog.width = width;
            g_fog.start = farDistance - margin - width;
            g_fog.steps = slices;
        }
        // SOTC_SKIP_ZFOG=1 (debugging): the game's own zFog does not run.
        static const bool skip = std::getenv("SOTC_SKIP_ZFOG") != nullptr;
        if (g_palNativePreview || !skip)
            g_zFog(rdram, ctx, runtime);
    }

    float consumeUsaVertexFogAmount()
    {
        const float amount = native_renderer::tuning().vertexFogAmount;
        constexpr float defaultAmount = native_renderer::Tuning{}.vertexFogAmount;
        if (!std::exchange(g_titleBackdropDrawn, false) || amount != defaultAmount)
            return amount;

        // The reduced default was tuned for gameplay. The title backdrop
        // uses the full fog from the guest unless the player chose an amount.
        static const bool explicitAmount = std::getenv("SOTC_FOG_AMOUNT") != nullptr;
        return explicitAmount ? amount : 1.0f;
    }

    void applyVertexFog(float nearD, float farD, float nearR, float farR, float k, uint32_t colour, float strength)
    {
        const native_renderer::Tuning &tune = native_renderer::tuning();
        if (!tune.vertexFog || farD == nearD)
            return;
        static const float baseScale = std::getenv("SOTC_FOG_BASE_SCALE") ? static_cast<float>(std::atof(std::getenv("SOTC_FOG_BASE_SCALE"))) : 1.0f;
        g_fog.vertexFog = true;
        g_fog.scale = farD * nearD * (nearR - farR) / (farD - nearD);
        // The camera packet carries two values for the microcode: F = factor1 + factor0 / w.
        g_fog.base = ((farR - nearR) * (farD + nearD) / (farD - nearD) + farR + nearR) * k * baseScale;
        const float amount = std::max(0.0f, strength);
        g_fog.base = 255.0f - (255.0f - g_fog.base) * amount;
        g_fog.scale *= amount;
        for (uint32_t i = 0; i < 3; ++i)
            g_fog.colour[i] = static_cast<float>(word(colour + i * 4u) & 0xFFu) / 255.0f;
    }

    void finishUsaDrawsAtKick()
    {
        refreshSkinnedDrawsAtKick();
        if (!g_ram)
            return;

        // iosResetDC queues the work buffer's clear sprite on layer 0.
        // Sample the packet before the kick hands off and flips the buffer.
        const uint32_t buffers = word(0x213898u);
        const uint32_t bufferIndex = word(0x2132F0u);
        if (!buffers || buffers > 0x02000000u - 2u * 0x190u || bufferIndex >= 2u)
            return;
        const uint32_t buffer = buffers + 0x190u * bufferIndex;
        if ((word(buffer + 0x170u) & 1u) == 0u)
            return;

        const uint32_t colour = word(buffer + 0x110u);
        for (uint32_t channel = 0; channel < 3; ++channel)
            g_fog.clearColour[channel] = static_cast<float>((colour >> (channel * 8u)) & 0xFFu) / 255.0f;
    }

    void finishPalPreviewDrawsAtKick()
    {
        refreshSkinnedDrawsAtKick();
        if (!g_modelDraws || g_frame != ps2_stats::vif1Chains.load(std::memory_order_relaxed))
            return;
        // Capture the parameters belonging to this display list before the
        // next scene or camera can update them for its own frame.
        const uint32_t factors = kPalFogFactors;
        applyVertexFog(real(factors), real(factors + 4u), real(factors + 8u),
                       real(factors + 12u), real(factors + 16u), kPalFogColour, native_renderer::tuning().vertexFogAmount);
        if (g_bloomRan && palComparisonSpan(g_cameraContext, 0x4DCu))
            g_palBloom = bloomParams(kPalBloomParams);
    }

    void endFrame()
    {
        const float fogAmount = consumeUsaVertexFogAmount();
        if (g_frame == 0)
            return;
        logSceneryTrace();
        flush2D();
        // GS PRIM.FGE uses F = base + scale / w from getFogFactor0/1
        // (0x1089b70/bb0), with the last FOGCOL set by graphSetFogParam.
        {
            const float nearD = real(0x12147DCu), farD = real(0x12147E0u), nearR = real(0x12147E4u), farR = real(0x12147E8u), k = real(0x12147ECu);
            applyVertexFog(nearD, farD, nearR, farR, k, 0x0118B8DCu, fogAmount);
            static const bool log = std::getenv("SOTC_NATIVE_LOG") != nullptr;
            static uint64_t logged = 0;
            if (log && g_frame >= logged + 300u)
            {
                logged = g_frame;
                std::fprintf(stderr, "[native-vfog] frame %llu near %g far %g rates %g %g k %g -> base %g scale %g colour %u %u %u\n", (unsigned long long)g_frame,
                             nearD, farD, nearR, farR, k, g_fog.base, g_fog.scale, word(0x118B8DCu), word(0x118B8E0u), word(0x118B8E4u));
            }
        }
        if (std::getenv("SOTC_NATIVE_LOG") && g_frame % 60u == 0u)
            std::fprintf(stderr, "[bossfx] frame %llu flags %08x a0 %d b0 %d b4 %d b8 %d bc %d c0 %d c4 %d 298 %g\n", (unsigned long long)g_frame, word(0x1186290u),
                         static_cast<int32_t>(word(0x11862A0u)), static_cast<int32_t>(word(0x11862B0u)), static_cast<int32_t>(word(0x11862B4u)), static_cast<int32_t>(word(0x11862B8u)),
                         static_cast<int32_t>(word(0x11862BCu)), static_cast<int32_t>(word(0x11862C0u)), static_cast<int32_t>(word(0x11862C4u)), real(0x1186298u));
        if (std::getenv("SOTC_NATIVE_LOG") && g_frame % 120u == 0u)
            std::fprintf(stderr, "[dof] frame %llu on %u rounds %d slices %d focus %g colour %08x %08x %08x %08x\n", (unsigned long long)g_frame, word(0x11862D0u),
                         static_cast<int32_t>(word(0x11862D4u)), static_cast<int32_t>(word(0x11862D8u)), static_cast<float>(static_cast<int32_t>(word(0x11862DCu))),
                         word(0x11862E0u), word(0x11862E4u), word(0x11862E8u), word(0x11862ECu));
        if (std::getenv("SOTC_NATIVE_LOG") && g_frame % 60u == 0u)
        {
            std::fprintf(stderr, "[bloomcol] %llu:", (unsigned long long)g_frame);
            for (uint32_t a = 0x118C0C0u; a < 0x118C150u; a += 4u)
                std::fprintf(stderr, " %x", word(a));
            std::fprintf(stderr, "\n");
        }
        if (std::getenv("SOTC_NATIVE_LOG") && g_frame % 60u == 0u)
            std::fprintf(stderr, "[native-frame] %llu bloomZ %u ran %d zfog %d start %g width %g vfog %d base %g scale %g col %g %g %g models %u\n", (unsigned long long)g_frame, word(0x118C094u), g_bloomRan ? 1 : 0, g_fog.enabled ? 1 : 0,
                         g_fog.start, g_fog.width, g_fog.vertexFog ? 1 : 0, g_fog.base, g_fog.scale, g_fog.colour[0], g_fog.colour[1], g_fog.colour[2], g_modelDraws);
        if (std::getenv("SOTC_NATIVE_LOG") && g_frame % 120u == 0u)
        {
            const uint32_t table = word(0x118BFCCu);
            for (uint32_t layer : {1u, 2u, 3u})
            {
                const uint32_t pk = table ? word(table + layer * 4u) : 0u;
                if (pk)
                    std::fprintf(stderr, "[layerfog] frame %llu layer %u q22 %g %g q23 %g %g q24 %g %g q25 %g %g\n", (unsigned long long)g_frame, layer,
                                 real(pk + 0x110u), real(pk + 0x114u), real(pk + 0x118u), real(pk + 0x11Cu), real(pk + 0x120u), real(pk + 0x124u),
                                 real(pk + 0x128u), real(pk + 0x12Cu));
            }
        }
        {
            // bossDeathEffect (on while the word 0x1186290 is set; most of the
            // game): layer 8 is drawn apart and laid over the picture sharp
            // (alpha 0x11862c4) and blurred (0x11862c0, 0x11862a0 rounds), in the
            // tint 0x11862b0..b8 (0x80 = 1). SOTC_NATIVE_NOGLOW=1 draws it plainly.
            native_renderer::GlowComposite gc;
            gc.enabled = native_renderer::tuning().glow && word(0x1186290u) != 0u && g_modelDraws != 0u;
            gc.order = 8;
            gc.rounds = std::clamp(static_cast<int32_t>(word(0x11862A0u)), 0, 8);
            for (int i = 0; i < 3; ++i)
                gc.tint[i] = static_cast<float>(static_cast<int32_t>(word(0x11862B0u + i * 4u))) / 128.0f;
            gc.amountA = static_cast<float>(static_cast<int32_t>(word(0x11862C4u))) / 128.0f;
            gc.amountB = static_cast<float>(static_cast<int32_t>(word(0x11862C0u))) / 128.0f;
            native_renderer::setGlowComposite(gc);
        }
        {
            // depthOfField (0x10874e8, on while 0x11862d0 is set): focus
            // distance 0x11862dc taken to GS Z by the camera's 0x4a0 matrix,
            // slices 0x11862d8, blur rounds 0x11862d4.
            native_renderer::DepthOfField dof;
            if (native_renderer::tuning().depthOfField && g_cameraContext && word(0x11862D0u) != 0u && g_modelDraws != 0u)
            {
                const float focus = static_cast<float>(static_cast<int32_t>(word(0x11862DCu)));
                const uint32_t m = g_cameraContext + 0x4A0u;
                const float w = real(m + 11u * 4u) * focus + real(m + 15u * 4u);
                dof.enabled = w != 0.0f;
                dof.zA = real(m + 10u * 4u);
                dof.zB = real(m + 14u * 4u);
                dof.focusZ = dof.enabled ? static_cast<uint32_t>(std::max(0.0f, (real(m + 10u * 4u) * focus + real(m + 14u * 4u)) / w)) : 0u;
                dof.slices = std::clamp(static_cast<int32_t>(word(0x11862D8u)), 0, 32);
                dof.rounds = std::clamp(static_cast<int32_t>(word(0x11862D4u)), 0, 2);
            }
            native_renderer::setDepthOfField(dof);
        }
        native_renderer::setFog(g_fog);
        g_fog = native_renderer::Fog{};
        // Without 3D this frame (loading, menus over black) the bloom mask would
        // take the empty screen for sky and glow all over it.
        native_renderer::setBloom(g_bloomRan && g_modelDraws ? bloomParams(kUsaBloomParams) : native_renderer::Bloom{});
        g_modelDraws = 0;
        g_bloomRan = false;
        // Drawn larger than the PS2's 512 x 448 (F10 / SOTC_RENDER_SCALE): the
        // geometry has no resolution; the effects measure in PS2 pixels.
        const float scale = native_renderer::effectiveRenderScale();
        native_renderer::endFrame(static_cast<uint32_t>(512.0f * scale + 0.5f), static_cast<uint32_t>(448.0f * scale + 0.5f));
        static const bool show = std::atoi(std::getenv("SOTC_NATIVE")) != 2; // 2: draw, keep the emulated picture
        // Leave the GS drawing if the native worker could not initialize.
        native_renderer::setShown(show && native_renderer::tuning().showNative && g_frameDraws != 0 && native_renderer::available());
    }

    void getCameraContextHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_getCameraContext(rdram, ctx, runtime);
        g_cameraContext = GPR_U32(ctx, 2);
    }

    // The frame timing log: every 60 frames the average and the slowest
    // frame (ms), split into the game's own work (what is left), the native
    // hooks (decoding and uploads included), the backend's CPU side and the
    // host's swap (with the render thread: that thread's, overlapping the
    // game; "wait" is the game thread's wait for it); and each frame over
    // 50 ms on its own line (hitches).
    void frameLog()
    {
        native_renderer::FrameCounters &c = native_renderer::frameCounters();
        static uint64_t last = 0;
        struct Sum
        {
            uint64_t frames = 0, period = 0, worst = 0, hooks = 0, decode = 0, tex = 0, mesh = 0;
            uint64_t render = 0, readback = 0, present = 0, wait = 0, submit = 0, blocked = 0, threaded = 0;
            uint64_t draws = 0, targets = 0, texUploads = 0, texBytes = 0, meshUploads = 0, meshBytes = 0;
        };
        static Sum sum;
        if (!native_renderer::tuning().frameLog)
        {
            if (last)
                sum = {};
            last = 0;
            c = {};
            return;
        }
        const uint64_t now = native_renderer::nowUs();
        if (last)
        {
            const uint64_t period = now - last;
            const uint64_t blocked = c.renderWorker ? c.waitUs + c.submitUs : c.renderUs + c.presentUs;
            // SOTC_FRAME_LOG_ALL=1 also logs frames below the hitch threshold.
            static const bool all = std::getenv("SOTC_FRAME_LOG_ALL") != nullptr;
            if (period > 50000u || all)
                std::fprintf(stderr, "[frame] %s %llu: %.1f ms: game %.1f hooks %.1f (decode %.1f, %u textures %.0f KB, up %.1f; %u meshes %.0f KB, up %.1f) render %.1f readback %.1f present %.1f wait %.1f submit %.1f draws %u targets %u async %u/%u held %u\n",
                             period > 50000u ? "slow" : "each", (unsigned long long)g_frame, period / 1000.0,
                             (period - std::min(period, c.hookUs + blocked)) / 1000.0, c.hookUs / 1000.0, c.decodeUs / 1000.0,
                             c.texUploads, c.texBytes / 1024.0, c.texUs / 1000.0, c.meshUploads, c.meshBytes / 1024.0, c.meshUs / 1000.0,
                             c.renderUs / 1000.0, c.readbackUs / 1000.0, c.presentUs / 1000.0, c.waitUs / 1000.0, c.submitUs / 1000.0,
                             c.draws, c.targets, c.asyncJobs, c.asyncDone, c.heldDraws);
            ++sum.frames;
            sum.period += period;
            sum.worst = std::max(sum.worst, period);
            sum.hooks += c.hookUs;
            sum.decode += c.decodeUs;
            sum.tex += c.texUs;
            sum.mesh += c.meshUs;
            sum.render += c.renderUs;
            sum.readback += c.readbackUs;
            sum.present += c.presentUs;
            sum.wait += c.waitUs;
            sum.submit += c.submitUs;
            // A render thread draws (and shows) the frame before while the
            // game runs: the game thread's own time is what it did not wait.
            sum.threaded += c.renderThread ? 1u : 0u;
            // Without one (Metal) render and present were the game thread's.
            sum.blocked += blocked;
            sum.draws += c.draws;
            sum.targets += c.targets;
            sum.texUploads += c.texUploads;
            sum.texBytes += c.texBytes;
            sum.meshUploads += c.meshUploads;
            sum.meshBytes += c.meshBytes;
            if (sum.frames == 60u)
            {
                const double n = 60.0, game = (sum.period - std::min(sum.period, sum.hooks + sum.blocked)) / n / 1000.0;
                std::fprintf(stderr, "[frame] %llu: %.1f ms (%.1f fps, slowest %.1f) | game %.1f hooks %.1f (decode %.2f tex up %.2f mesh up %.2f) render %.1f readback %.1f present %.1f wait %.1f submit %.1f%s | "
                             "draws %.0f targets %.1f textures %.2f (%.0f KB) meshes %.0f (%.0f KB)\n",
                             (unsigned long long)g_frame, sum.period / n / 1000.0, n * 1e6 / static_cast<double>(sum.period), sum.worst / 1000.0, game, sum.hooks / n / 1000.0,
                             sum.decode / n / 1000.0, sum.tex / n / 1000.0, sum.mesh / n / 1000.0, sum.render / n / 1000.0,
                             sum.readback / n / 1000.0, sum.present / n / 1000.0, sum.wait / n / 1000.0, sum.submit / n / 1000.0, sum.threaded ? " (render thread)" : "",
                             sum.draws / n, sum.targets / n, sum.texUploads / n, sum.texBytes / n / 1024.0, sum.meshUploads / n, sum.meshBytes / n / 1024.0);
                sum = Sum{};
            }
        }
        last = now;
        c = {};
    }

    // PGO on the Vita: the VitaSDK's libgcov has no file I/O (built without
    // libc), so a build made with -fprofile-generate -fprofile-info-section=
    // gcov_info (-fno-profile-values -fno-profile-reorder-functions: its
    // value profilers are empty) writes its .gcda files here, through
    // __gcov_info_to_gcda, each to the name compiled in (ux0:...).
    // SOTC_GCOV_DUMP_FRAME=<n>: written at frame n and every n frames after
    // (the counts so far; the last write wins). No-op in other builds.
#ifdef PLATFORM_VITA
    extern "C"
    {
        struct gcov_info;
        extern const gcov_info *const __start_gcov_info[] __attribute__((weak));
        extern const gcov_info *const __stop_gcov_info[] __attribute__((weak));
        void __gcov_info_to_gcda(const gcov_info *, void (*)(const char *, void *), void (*)(const void *, unsigned, void *),
                                 void *(*)(unsigned, void *), void *) __attribute__((weak));
    }
    void gcovDump(uint64_t frame)
    {
        static const uint64_t every = std::getenv("SOTC_GCOV_DUMP_FRAME") ? std::strtoull(std::getenv("SOTC_GCOV_DUMP_FRAME"), nullptr, 10) : 0u;
        if (!every || frame % every != 0u || !__gcov_info_to_gcda || !__start_gcov_info)
            return;
        size_t files = 0;
        for (const gcov_info *const *info = __start_gcov_info; info != __stop_gcov_info; ++info)
        {
            std::FILE *file = nullptr;
            __gcov_info_to_gcda(
                *info,
                [](const char *name, void *arg)
                {
                    std::FILE *&f = *static_cast<std::FILE **>(arg);
                    std::string dir(name);
                    dir.resize(dir.find_last_of('/') == std::string::npos ? 0u : dir.find_last_of('/'));
                    if (!dir.empty())
                        mkdir(dir.c_str(), 0777);
                    f = std::fopen(name, "wb");
                },
                [](const void *data, unsigned size, void *arg)
                {
                    if (std::FILE *f = *static_cast<std::FILE **>(arg))
                        std::fwrite(data, 1, size, f);
                },
                [](unsigned size, void *) -> void * { return std::malloc(size); }, &file);
            if (file)
            {
                std::fclose(file);
                ++files;
            }
        }
        std::fprintf(stderr, "[gcov] frame %llu: %u .gcda files written\n", static_cast<unsigned long long>(frame), static_cast<unsigned>(files));
    }
#else
    void gcovDump(uint64_t) {}
#endif

    void maintainSkinCache(uint64_t frame, bool sweep)
    {
        static const bool cacheLog = std::getenv("SOTC_GL_CACHE_LOG") != nullptr;
        if (cacheLog && frame % 600u == 0u)
        {
            size_t strips = 0;
            for (const auto &p : g_skinnedPackets)
                strips += p.second.strips.size();
            std::fprintf(stderr, "[skinned:cache] frame %llu packets %zu strips %zu lit %zu\n", (unsigned long long)frame,
                         g_skinnedPackets.size(), strips, g_litPackets.size());
        }
        // Streaming changes packet content IDs. Release unused entries.
        if (sweep)
        {
            for (auto it = g_skinnedPackets.begin(); it != g_skinnedPackets.end();)
            {
                if (it->second.used + 1800u < frame)
                {
                    g_litPackets.erase(it->first);
                    g_skinnedIds.erase(it->first);
                    g_skinnedPacketBytes -= it->second.bytes;
                    it = g_skinnedPackets.erase(it);
                }
                else
                    ++it;
            }
        }
        native_renderer::noteFrontendMemory(g_skinnedPacketBytes);
    }

    // A frame of the game ends when the display list goes to the VIF1.
    void syncFrame(uint8_t *rdram, PS2Runtime *runtime)
    {
        g_ram = rdram;

        const uint64_t frame = ps2_stats::vif1Chains.load(std::memory_order_relaxed);
        if (frame != g_frame)
        {
            if (g_palNativeCompare)
            {
                if (g_palNativePreview)
                    flush2D();
                if (g_frameDraws != 0u)
                {
                    if (g_palNativePreview)
                    {
                        const float scale = native_renderer::effectiveRenderScale();
                        const auto width = static_cast<uint32_t>(g_viewport.width * scale + 0.5f);
                        const auto height = static_cast<uint32_t>(g_viewport.height * scale + 0.5f);
                        native_renderer::setFog(g_fog);
                        native_renderer::setBloom(g_palBloom);
                        if (g_palSolarFlare.enabled || g_palSolarFlare.resetHistory || g_palSolarFlare.fadeHistory)
                            native_renderer::detail::stagePalSolarFlare(&g_palSolarFlare);
                        native_renderer::endFrame(width, height);
                        g_palSolarFlare.resetHistory = false;
                        if (runtime && g_modelDraws != 0u && g_palPreviewFrameSubmitted)
                            g_palPreviewFrameSubmitted(*runtime);
                        frameLog();
                    }
                    else
                        native_renderer::endFrame(512u, 448u);
                    if (std::getenv("SOTC_NATIVE_LOG") && g_frame % 60u == 0u)
                        std::fprintf(stderr, "[sotc:pal-native] frame %llu, %u draws, %llu CPU skin passes\n",
                                     static_cast<unsigned long long>(g_frame), g_frameDraws,
                                     static_cast<unsigned long long>(g_skinnedDraws));
                }
                clearPendingSkin();
                native_renderer::beginFrame();
                if (g_palNativePreview)
                {
                    g_fog = {};
                    g_palBloom = {};
                    g_bloomRan = false;
                    g_palSolarFlare.enabled = false;
                    g_palSolarFlare.fadeHistory = false;
                    g_capturePalSolarFlare = false;
                    if (runtime)
                        samplePalViewport(*runtime);
                }
                // VIF1 can submit multiple lists between PAL frame callbacks.
                maintainSkinCache(frame, frame / 256u != g_frame / 256u);
                g_frame = frame;
                g_frameDraws = g_modelDraws = 0u;
                g_skinnedDraws = 0u;
                return;
            }
            endFrame();
            clearPendingSkin();
            frameLog();
            native_renderer::beginFrame();
            g_frame = frame;
            sampleUsaViewport();
            sampleButtonPrompts();
            gcovDump(frame);
            g_frameDraws = 0;
            g_skinnedDraws = 0;
            maintainSkinCache(frame, frame % 256u == 0u);
        }
    }

    // ---- 2D ---------------------------------------------------------------
    //
    // SotC's 2D functions write GS registers with gsReg(reg, value)
    // (0x1c5b00): PRIM, RGBAQ, UV or ST, then XYZ2 / XYZF2 per vertex, plus
    // ALPHA. They are read as they are written and assembled into
    // primitives here. The writes are told apart by gsReg's return address
    // (the recompiled functions run in pieces the dispatcher continues after
    // a call returns: a hook around a call sees none of its writes). The
    // texture is the last texTransRequest(resource) (the 2D functions ask for
    // theirs just before drawing; the resource's +0x20 is the NTO2 header),
    // the layer the current iosDlPushLayer. Screen effects (bloom, blur,
    // reflection, fog, boss death) draw into other buffers and are not
    // listed. Positions are 12.4 on a 512 x 448 screen centred on 2048;
    // ALPHA with C = FIX (fades) blends by FIX.
    constexpr uint32_t kGsReg = 0x001C5B00u, kTexTransRequest = 0x010AAD48u;
    constexpr uint32_t kPushLayer = 0x001C0210u, kPopLayer = 0x001BF8C0u;
    PS2Runtime::RecompiledFunction g_gsReg = nullptr, g_texTransRequest = nullptr, g_pushLayer = nullptr, g_popLayer = nullptr;

    struct Range
    {
        uint32_t start, end;
    };
    constexpr Range k2D[] = {
        {0x010A24C0u, 0x010A5270u}, // spriteDrawSpriteTexNoSet .. spriteDrawSpriteST2 (menus, title, map)
        {0x0108A288u, 0x0108A758u}, // drawFrontFog, fadeScreen, drawDemoBar (cinema bars)
        {0x0134B490u, 0x0134B6F8u}, // subtitles (pre-rendered lines, a textured sprite)
        {0x013F6B20u, 0x013F8AA0u}, // all HUD gauge helpers, including the attack-charge ring
        {0x014033F0u, 0x01403558u}, // title menu backdrop
        {0x001C2DD0u, 0x001C30D0u}, // loading indicator (lines)
        {0x0114FD00u, 0x01150278u}, // spriteDraw*, windowPrintf (windows)
        {0x01155B98u, 0x01155ED8u}, // windowSpriteNoTex, windowSprite
    };
    constexpr Range kPalPreviewUi[] = {
        {0x0109D918u, 0x010A06C8u}, // spriteDrawSpriteTexNoSet through spriteDrawSpriteST2
        {0x01412D58u, 0x01412EC0u}, // titlemenu and title_options backdrop
        {0x0135C150u, 0x0135C580u}, // textured captions (default layer 25, opening layer 28)
        {0x014063F8u, 0x01408230u}, // grip and charge gauges, including the layer 25 packet setup
        {0x0114D3C0u, 0x0114D7B8u}, // spriteDraw, spriteDrawUVSensitive, spriteDrawNoTex
        {0x0114E0F8u, 0x0114E338u}, // windowSpriteMenuArrow
        {0x01153258u, 0x01153598u}, // windowSpriteNoTex and windowSprite
        {0x0108B288u, 0x0108B4D0u}, // optional kPrintf backdrop
    };

    // kInit uploads seven pairs of 4-bit font pages to the low/high nibbles
    // of the same GS texture bases. kPrintf selects either of two CLUTs.
    constexpr uint32_t kPalFontUpload = 0x001C0988u, kPalChainTailCurrent = 0x001BAC20u;
    constexpr uint32_t kPalFontUploadReturn = 0x0108C680u, kPalGlyphPacketReturn = 0x0108BD80u;
    constexpr uint32_t kPalGlyphColorReturn = 0x0108BA50u, kPalFontPalettes = 0x01195370u;
    constexpr uint32_t kPalFontSide = 256u, kPalFontPageBytes = kPalFontSide * kPalFontSide / 2u;
    constexpr uint32_t kPalFontBinding = 0x02000000u, kPalFontPages = 14u;
    PS2Runtime::RecompiledFunction g_palFontUpload = nullptr, g_palChainTailCurrent = nullptr;
    struct PalFontPage
    {
        std::vector<uint8_t> packed;
        uint64_t hash = 0;
    } g_palFontPages[kPalFontPages];
    uint64_t g_palGlyphColor = 0;

    uint32_t palFontPage(uint32_t base, uint32_t psm)
    {
        if ((base & 0x3FFu) != 0u || base >= 7u * 0x400u || (psm != 0x24u && psm != 0x2Cu))
            return kPalFontPages;
        return (base >> 10u) + (psm == 0x2Cu ? 7u : 0u);
    }

    uint64_t palFontTexture(uint32_t binding)
    {
        const uint32_t index = binding - kPalFontBinding;
        const PalFontPage &page = g_palFontPages[index / 2u];
        if (page.packed.empty())
            return 0;
        const uint32_t palette = kPalFontPalettes + (index & 1u) * 64u;
        const uint64_t id = 0x0201000000000000ull | (contentHash(palette, 64u, page.hash) & 0x0000FFFFFFFFFFFFull);
        if (!native_renderer::hasTexture(id))
        {
            uint32_t colors[16];
            std::memcpy(colors, g_ram + palette, sizeof(colors));
            std::vector<uint32_t> rgba(kPalFontSide * kPalFontSide);
            for (size_t i = 0; i < page.packed.size(); ++i)
            {
                rgba[i * 2u] = colors[page.packed[i] & 0xFu];
                rgba[i * 2u + 1u] = colors[page.packed[i] >> 4u];
            }
            native_renderer::uploadTexture(id, kPalFontSide, kPalFontSide,
                                           reinterpret_cast<const uint8_t *>(rgba.data()), 1u);
        }
        return id;
    }

    std::vector<uint32_t> g_layers; // active SDK pushes, excluding the root layer
    bool syncLayersFromSdk(const uint8_t *rdram, std::string *error = nullptr)
    {
        if (!rdram) return false;
        const auto read = [&](uint32_t address) {
            uint32_t value;
            std::memcpy(&value, rdram + address, sizeof(value));
            return value;
        };
        // SCUS iosDlPushLayer/PopLayer/SetLayer use this live SDK context.
        // numLayers == 0 precedes SDK initialization; keep the native fallback
        // then (also used by synthetic renderer fixtures without an SDK).
        if (read(0x002132ECu) == 0u) return true;
        const uint32_t depth = read(0x001E10B0u);
        if (depth > 256u)
        {
            if (error) *error = "Invalid SDK display-list layer depth.";
            return false;
        }
        // Push stores the PREVIOUS current layer at saved[oldDepth], then
        // selects its argument. saved[0] is the root, not an active push.
        // Rebuild instead of counting hooks: iosResetDC's generated tail pop
        // calls its original C++ function directly, bypassing popLayerHook.
        g_layers.resize(depth);
        for (uint32_t i = 0; i + 1u < depth; ++i)
            g_layers[i] = read(0x00213308u + (i + 1u) * 4u);
        if (depth) g_layers.back() = read(0x002132F4u);
        return true;
    }
    uint32_t currentLayer(uint32_t fallback)
    {
        syncLayersFromSdk(g_ram);
        return g_layers.empty() ? fallback : g_layers.back();
    }
    constexpr uint32_t kScreenCopy = 1u; // a 2D "header" for 0x10f37c8's screen copy
    constexpr uint32_t kPreviousFrame = 2u; // and for feedbackBlur's display buffer (the last frame shown)
    uint32_t g_requested = 0;       // NTO2 header of the last texTransRequest

    struct Assembler
    {
        uint64_t prim = 0, rgbaq = 0, alpha = 0x44;
        float s = 0.0f, t = 0.0f;
        uint32_t u = 0, v = 0;
        uint32_t header = 0, layer = 0;
        std::vector<native_renderer::Vertex> strip; // this primitive's vertices
        std::vector<native_renderer::Vertex> batch; // triangles under one state
        uint64_t batchKey = ~0ull;
        uint64_t batchPrim = 0, batchAlpha = 0;      // that state
        uint32_t batchHeader = 0, batchLayer = 0;
    } g_2d;

    // This bit sits between the PRIM flags and ALPHA in the batch key.
    // Reuse the serialized key so an in-flight batch retains the test on load.
    constexpr uint64_t kPacketDepthBatch = 1ull << 11;
    // Store the repeat width as log2(width) + 1 in unused PRIM bits so
    // an in-flight sprite retains its sampling state across save/load.
    constexpr uint32_t kLifeBarRepeatShift = 12u;
    constexpr uint64_t kLifeBarRepeatMask = 0xFull << kLifeBarRepeatShift;

    void captureLifeBarClamp(uint32_t caller, uint32_t stack, uint64_t value)
    {
        g_2d.prim &= ~kLifeBarRepeatMask;
        // CLAMP_1 from the helper called by spriteDrawSpriteST2. The
        // helper's frame holds the sprite's return PC, and the sprite's
        // frame holds the return PC for the player life bar's parts loop.
        if (caller != 0x010A4290u || (value & 0xFu) != 7u || !g_requested ||
            word(stack + 0x10u) != 0x010A503Cu || word(stack + 0x58u) != 0x013F92A4u)
            return;
        // WMS = REGION_REPEAT, WMT = CLAMP. The repeated bar uses a
        // contiguous mask and an origin of zero within the larger atlas.
        const uint32_t mask = (value >> 4) & 0x3FFu;
        const uint32_t origin = (value >> 14) & 0x3FFu;
        const uint32_t width = 1u << ((word(g_requested + 0x1Cu) >> 16) & 0xFu);
        if (!origin && std::has_single_bit(mask + 1u) && mask + 1u < width)
            g_2d.prim |= static_cast<uint64_t>(std::bit_width(mask + 1u)) << kLifeBarRepeatShift;
    }

    void logPalWaterDraw(uint32_t layer)
    {
        static const bool enabled = std::getenv("SOTC_NATIVE_LOG") != nullptr;
        static uint32_t loggedLayers = 0;
        const uint32_t mask = 1u << layer;
        if (enabled && !(loggedLayers & mask))
        {
            loggedLayers |= mask;
            std::fprintf(stderr, "[sotc:pal-native] water effect submitted on layer %u\n", layer);
        }
    }

    void flush2D()
    {
        Assembler &a = g_2d;
        if (a.batch.empty())
            return;
        static const bool idColours = std::getenv("SOTC_NATIVE_IDCOLOR") != nullptr; // only the models then
        // Blending with A = B and D = Cd leaves the frame as it was ((Cs - Cs) x C + Cd).
        const uint64_t blendBits = a.batchAlpha & 0xFFu;
        const bool unchanged = (a.batchPrim & 0x40u) && (blendBits & 3u) == ((blendBits >> 2) & 3u) && ((blendBits >> 6) & 3u) == 1u;
        const bool textured = (a.batchPrim & 0x10u) != 0u;
        if (idColours || unchanged || (g_palNativePreview && textured && !a.batchHeader))
        {
            a.batch.clear();
            a.batchKey = ~0ull;
            return;
        }
        const uint64_t mesh = (1ull << 62) | g_skinnedDraws++;
        native_renderer::DrawState state;
        state.screen = true;
        state.screenCopy = a.batchHeader == kScreenCopy && (a.batchPrim & 0x10u);
        state.previousFrame = a.batchHeader == kPreviousFrame && (a.batchPrim & 0x10u);
        if (textured && !state.screenCopy && !state.previousFrame)
        {
            const bool font = g_palNativePreview && a.batchHeader >= kPalFontBinding &&
                              a.batchHeader - kPalFontBinding < kPalFontPages * 2u;
            const uint32_t repeat = (a.batchPrim & kLifeBarRepeatMask) >> kLifeBarRepeatShift;
            if (repeat)
            {
                const uint32_t repeatWidth = 1u << (repeat - 1u);
                const uint32_t width = 1u << ((word(a.batchHeader + 0x1Cu) >> 16) & 0xFu);
                state.texture = texture(a.batchHeader, repeatWidth);
                state.clamp = 2u;
                for (auto &vertex : a.batch)
                    vertex.u *= static_cast<float>(width) / static_cast<float>(repeatWidth);
            }
            else
                state.texture = font ? palFontTexture(a.batchHeader) : texture(a.batchHeader);
            if (state.texture == kPaddedIntroCreditAtlas)
                for (auto &vertex : a.batch)
                    vertex.u *= 0.5f;
        }
        native_renderer::uploadMesh(mesh, a.batch.data(), static_cast<uint32_t>(a.batch.size()), true);
        // SOTC_LOG_2D_ALPHA=1: the distinct ALPHA / PRIM pairs of the 2D draws.
        static const bool logAlpha = std::getenv("SOTC_LOG_2D_ALPHA") != nullptr;
        if (logAlpha)
        {
            static std::set<std::tuple<uint64_t, uint64_t, uint32_t>> seen;
            if (seen.insert({a.batchAlpha, a.batchPrim & 0x7F7u, a.batchLayer}).second && seen.size() < 200)
                std::fprintf(stderr, "[2d-alpha] alpha %016llx prim %03llx layer %u header %08x verts %zu rgba %02x%02x%02x%02x\n",
                             static_cast<unsigned long long>(a.batchAlpha), static_cast<unsigned long long>(a.batchPrim & 0x7F7u), a.batchLayer, a.batchHeader,
                             a.batch.size(), a.batch[0].r, a.batch[0].g, a.batch[0].b, a.batch[0].a);
        }
        state.blend = !(a.batchPrim & 0x40u) ? native_renderer::Blend::Opaque
                      : blendFromGsAlpha(static_cast<uint8_t>(a.batchAlpha));
        state.order = a.batchLayer;
        static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        // (x w, y w, w) -> clip (x w, y w, -, w): the backends take depth from w.
        static const float fromDepth[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0};
        state.screenDepthTest = state.screenCopy || (a.batchKey & kPacketDepthBatch);
        // PAL preview captures resource-backed sprites. Until a texture is
        // available, leave its quad out of the frame.
        if (!g_palNativePreview || !textured || state.texture || state.screenCopy || state.previousFrame)
        {
            native_renderer::draw(mesh, state.screenDepthTest ? fromDepth : identity, state);
            if (g_palNativePreview && state.screenCopy && state.order == 19u)
                logPalWaterDraw(state.order);
            ++g_frameDraws;
        }
        a.batch.clear();
        a.batchKey = ~0ull;
    }

    void emit2D(native_renderer::Vertex v0, native_renderer::Vertex v1, native_renderer::Vertex v2,
                bool packetDepth)
    {
        Assembler &a = g_2d;
        const uint64_t key = (a.prim & 0x150u) ^ ((a.alpha & 0xFFu) << 12) ^
            (static_cast<uint64_t>(a.header) << 20) ^ (static_cast<uint64_t>(a.layer) << 56) ^
            ((a.prim & kLifeBarRepeatMask) << (52u - kLifeBarRepeatShift)) ^
            (packetDepth ? kPacketDepthBatch : 0u);
        if (packetDepth)
            for (auto *vertex : {&v0, &v1, &v2})
            {
                vertex->x *= vertex->z;
                vertex->y *= vertex->z;
            }
        if (key != a.batchKey)
        {
            flush2D();
            a.batchKey = key;
            a.batchPrim = a.prim;
            a.batchAlpha = a.alpha;
            a.batchHeader = a.header;
            a.batchLayer = a.layer;
        }
        a.batch.push_back(v0);
        a.batch.push_back(v1);
        a.batch.push_back(v2);
    }

    // The view depth of a GS Z (the camera's zA + zB / w, as the bloom's
    // threshold), for 2D draws tested against the picture's depth.
    float viewDepth(uint32_t z)
    {
        if (!g_cameraContext)
            return 1.0f;
        const float zA = real(g_cameraContext + 0x4A0u + 10u * 4u), zB = real(g_cameraContext + 0x4A0u + 14u * 4u);
        const float d = static_cast<float>(z) - zA;
        const float w = d > 0.0f ? zB / d : 1e6f;
        // The native vertex stage clips at w = 0.1 (depth zero). GS depths
        // nearer than that, including refractionEnd's maximum 24-bit Z,
        // belong on this boundary: 0.11 put them behind visible geometry
        // with 0.1 <= w < 0.11 instead of preserving their depth ordering.
        return std::isfinite(w) ? std::clamp(w, 0.1f, 1e6f) : 1e6f;
    }

    // z: the GS Z of XYZ2 / XYZ3 (32 bits) or XYZF2 / XYZF3 (24).
    void vertex2D(uint64_t xyz, bool kick, uint32_t z, uint32_t packetDepthContexts)
    {
        Assembler &a = g_2d;
        native_renderer::Vertex o{};
        // GS positions are 12.4 draw pixels centred on 2048.
        const float halfWidth = g_viewport.drawWidth * 0.5f;
        const float halfHeight = g_viewport.drawHeight * 0.5f;
        o.x = ((static_cast<float>(xyz & 0xFFFFu) / 16.0f) - 2048.0f) / halfWidth;
        o.y = -((static_cast<float>((xyz >> 16) & 0xFFFFu) / 16.0f) - 2048.0f) / halfHeight;
        o.nz = 1.0f;
        if (a.header == kScreenCopy)
        {
            // The heat haze is depth tested (TEST ZTE, GEQUAL): (x w, y w, w).
            const float w = viewDepth(z);
            o.x *= w;
            o.y *= w;
            o.z = w;
        }
        const bool packetDepth = a.header != kScreenCopy && g_cameraContext &&
            (packetDepthContexts & (1u << ((a.prim >> 9) & 1u)));
        if (packetDepthContexts && a.header != kScreenCopy)
            o.z = viewDepth(z);
        const auto emit = [&](const auto &v0, const auto &v1, const auto &v2) {
            emit2D(v0, v1, v2, packetDepth);
        };
        o.r = static_cast<uint8_t>(a.rgbaq);
        o.g = static_cast<uint8_t>(a.rgbaq >> 8);
        o.b = static_cast<uint8_t>(a.rgbaq >> 16);
        o.a = static_cast<uint8_t>(a.rgbaq >> 24);
        if (((a.alpha >> 4) & 3u) == 2u) // C = FIX
            o.a = static_cast<uint8_t>(std::min<uint64_t>((a.alpha >> 32) & 0xFFu, 0x80u));
        // kScreenCopy: 0x10f37c8's 256 x 256 copy of the screen.
        if ((a.prim & 0x100u) && a.header == kPreviousFrame) // the display buffer
        {
            // feedbackBlur spans the display size (USA progressive: 640 x 448).
            const float width = g_palNativePreview ? 512.0f : static_cast<float>(g_viewport.width);
            const float height = g_palNativePreview ? 448.0f : static_cast<float>(g_viewport.height);
            o.u = (static_cast<float>(a.u) / 16.0f) / width;
            o.v = (static_cast<float>(a.v) / 16.0f) / height;
        }
        else if (a.prim & 0x100u) // FST: UV in texels, 12.4
        {
            const uint32_t format = a.header == kScreenCopy ? 0x00880000u : (a.header ? word(a.header + 0x1Cu) : 0u);
            o.u = (static_cast<float>(a.u) / 16.0f) / static_cast<float>(1u << ((format >> 16) & 0xFu));
            o.v = (static_cast<float>(a.v) / 16.0f) / static_cast<float>(1u << ((format >> 20) & 0xFu));
        }
        else
        {
            // ST / Q (RGBAQ's high word; the sprites give 1).
            float q;
            const uint32_t qBits = static_cast<uint32_t>(a.rgbaq >> 32);
            std::memcpy(&q, &qBits, 4);
            const float k = (q != 0.0f && std::isfinite(q)) ? 1.0f / q : 1.0f;
            o.u = a.s * k;
            o.v = a.t * k;
        }
        std::vector<native_renderer::Vertex> &v = a.strip;
        v.push_back(o);
        if (!kick)
            return;
        const size_t n = v.size();
        switch (a.prim & 7u)
        {
        case 0: // GS point: one logical pixel, also used by dotted effects
        {
            native_renderer::Vertex q[4] = {o, o, o, o};
            q[1].x += 1.0f / halfWidth;
            q[2].y -= 1.0f / halfHeight;
            q[3].x = q[1].x;
            q[3].y = q[2].y;
            emit(q[0], q[1], q[2]);
            emit(q[1], q[3], q[2]);
            v.clear();
            break;
        }
        case 1: case 2: // line, line strip: one pixel wide
            if (n >= 2)
            {
                native_renderer::Vertex p0 = v[n - 2], p1 = v[n - 1];
                float dx = (p1.x - p0.x) * halfWidth, dy = (p1.y - p0.y) * halfHeight;
                const float len = std::sqrt(dx * dx + dy * dy);
                if (len > 0.0f)
                {
                    const float nx = -dy / len * 0.5f / halfWidth, ny = dx / len * 0.5f / halfHeight;
                    native_renderer::Vertex q[4] = {p0, p0, p1, p1};
                    q[0].x += nx; q[0].y += ny; q[1].x -= nx; q[1].y -= ny;
                    q[2].x += nx; q[2].y += ny; q[3].x -= nx; q[3].y -= ny;
                    emit(q[0], q[1], q[2]);
                    emit(q[1], q[3], q[2]);
                }
                if ((a.prim & 7u) == 1u)
                    v.clear();
            }
            break;
        case 3: // triangles
            if (n == 3)
            {
                emit(v[0], v[1], v[2]);
                v.clear();
            }
            break;
        case 4: // triangle strip
            if (n >= 3)
                emit(v[n - 3], v[n - 2], v[n - 1]);
            break;
        case 5: // triangle fan
            if (n >= 3)
                emit(v[0], v[n - 2], v[n - 1]);
            break;
        case 6: // sprite: two opposite corners
            if (n == 2)
            {
                native_renderer::Vertex q[4] = {v[0], v[1], v[1], v[1]};
                q[1].y = v[0].y; q[1].v = v[0].v; // (x1, y0)
                q[2].x = v[0].x; q[2].u = v[0].u; // (x0, y1)
                if (packetDepth)
                    q[0].z = v[1].z; // GS sprites use the second vertex's Z.
                emit(q[0], q[1], q[2]);
                emit(q[1], q[3], q[2]);
                v.clear();
            }
            break;
        default:
            v.clear();
        }
    }

    // SOTC_GSREG_CENSUS=1: gsReg calls by return address, every 120 frames
    // (resolve with recomp/game/symbols.txt): who draws 2D through gsReg.
    void gsRegCensus(uint32_t ra)
    {
        static const bool on = std::getenv("SOTC_GSREG_CENSUS") != nullptr;
        if (!on)
            return;
        static std::unordered_map<uint32_t, uint32_t> calls;
        static uint64_t since = 0;
        ++calls[ra];
        if (g_frame < since + 120u)
            return;
        std::vector<std::pair<uint32_t, uint32_t>> top(calls.begin(), calls.end());
        std::sort(top.begin(), top.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
        std::string line = "[gsreg] frame=" + std::to_string(g_frame);
        char item[32];
        for (size_t i = 0; i < top.size() && i < 200u; ++i)
        {
            std::snprintf(item, sizeof(item), " %08x:%u", top[i].first, top[i].second);
            line += item;
        }
        std::fprintf(stderr, "%s\n", line.c_str());
        calls.clear();
        since = g_frame;
    }

    // One GS register write of a 2D draw, as gsReg or an A+D packet gives it.
    void feed2DAtLayer(uint32_t reg, uint64_t value, uint32_t layer, uint32_t packetDepthContexts)
    {
        Assembler &a = g_2d;
        a.layer = layer;
        a.header = g_requested;
        switch (reg)
        {
        case 0x00u: a.prim = value; a.strip.clear(); break;
        case 0x01u: a.rgbaq = value; break;
        case 0x02u:
            std::memcpy(&a.s, &value, 4);
            std::memcpy(&a.t, reinterpret_cast<const uint8_t *>(&value) + 4, 4);
            break;
        case 0x03u: a.u = value & 0x3FFFu; a.v = (value >> 16) & 0x3FFFu; break;
        case 0x04u: vertex2D(value, true, static_cast<uint32_t>(value >> 32) & 0xFFFFFFu, packetDepthContexts); break; // XYZF2
        case 0x05u: vertex2D(value, true, static_cast<uint32_t>(value >> 32), packetDepthContexts); break;             // XYZ2
        case 0x0Cu: vertex2D(value, false, static_cast<uint32_t>(value >> 32) & 0xFFFFFFu, packetDepthContexts); break; // XYZF3: no drawing kick
        case 0x0Du: vertex2D(value, false, static_cast<uint32_t>(value >> 32), packetDepthContexts); break;             // XYZ3
        case 0x42u: a.alpha = value; break;
        }
    }

    void feed2D(uint32_t reg, uint64_t value)
    {
        feed2DAtLayer(reg, value, currentLayer(25u), 0u);
    }

    bool palVisibleUiLayer(uint32_t layer)
    {
        return layer >= 25u && layer < word(kPalLayerCount);
    }

    void palFontUploadHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kPalFontUpload && GPR_U32(ctx, 31) == kPalFontUploadReturn &&
            GPR_U32(ctx, 6) == kPalFontSide && GPR_U32(ctx, 7) == kPalFontSide)
        {
            const uint32_t page = palFontPage(GPR_U32(ctx, 5), GPR_U32(ctx, 8));
            const uint32_t source = GPR_U32(ctx, 4);
            if (page < kPalFontPages && palComparisonSpan(source, kPalFontPageBytes))
            {
                g_ram = rdram;
                const uint8_t *pixels = rdram + (source & 0x1FFFFFFu);
                g_palFontPages[page].packed.assign(pixels, pixels + kPalFontPageBytes);
                g_palFontPages[page].hash = contentHash(source, kPalFontPageBytes, 0xcbf29ce484222325ull);
            }
        }
        g_palFontUpload(rdram, ctx, runtime);
    }

    void capturePalGlyphPacket(uint32_t packet, uint32_t layer)
    {
        // GIF REGLIST: PRIM, TEX0_1, ST, XYZF2, ST, XYZF2 for every glyph.
        if ((packet & 0xFu) != 0u || !palComparisonSpan(packet, 0x20u))
            return;
        const uint32_t glyphs = word(packet + 0x10u) & 0x7FFFu;
        if (!glyphs || (word(packet) & 0xFFFFu) != 1u + glyphs * 3u ||
            word(packet + 0x14u) != 0x64000000u || word(packet + 0x18u) != 0x424260u ||
            !palComparisonSpan(packet, 0x20u + glyphs * 0x30u))
            return;

        const uint32_t saved = g_requested;
        const uint8_t *glyph = g_ram + (packet & 0x1FFFFFFu) + 0x20u;
        for (uint32_t i = 0; i < glyphs; ++i, glyph += 0x30u)
        {
            uint64_t regs[6];
            std::memcpy(regs, glyph, sizeof(regs));
            const uint64_t tex = regs[1];
            const uint32_t page = palFontPage(tex & 0x3FFFu, (tex >> 20u) & 0x3Fu);
            const uint32_t clut = (tex >> 37u) & 0x3FFFu;
            if ((regs[0] & 0x7FFu) != 0x56u || page >= kPalFontPages ||
                g_palFontPages[page].packed.empty() || clut < 0x3FB8u || clut > 0x3FB9u)
                continue;
            g_requested = kPalFontBinding + page * 2u + (clut - 0x3FB8u);
            feed2DAtLayer(0x00u, regs[0] & 0x7FFu, layer, 0u);
            feed2DAtLayer(0x42u, 0x44u, layer, 0u);
            feed2DAtLayer(0x01u, g_palGlyphColor, layer, 0u);
            feed2DAtLayer(0x02u, regs[2], layer, 0u);
            feed2DAtLayer(0x04u, regs[3], layer, 0u);
            feed2DAtLayer(0x02u, regs[4], layer, 0u);
            feed2DAtLayer(0x04u, regs[5], layer, 0u);
        }
        g_requested = saved;
    }

    void palFontChainHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == kPalChainTailCurrent && GPR_U32(ctx, 31) == kPalGlyphPacketReturn)
        {
            syncFrame(rdram, runtime);
            const uint32_t layer = word(kPalCurrentLayer);
            if (palVisibleUiLayer(layer))
                capturePalGlyphPacket(GPR_U32(ctx, 4), layer);
        }
        g_palChainTailCurrent(rdram, ctx, runtime);
    }

    void installPalFontHooks(PS2Runtime &runtime)
    {
        if (!runtime.hasFunction(kPalFontUpload) || !runtime.hasFunction(kPalChainTailCurrent))
            return;
        g_palFontUpload = runtime.lookupFunction(kPalFontUpload);
        runtime.registerFunction(kPalFontUpload, palFontUploadHook);
        g_palChainTailCurrent = runtime.lookupFunction(kPalChainTailCurrent);
        runtime.registerFunction(kPalChainTailCurrent, palFontChainHook);
    }

    // Mode 2 of solarFlare (MANAGER 0x0109AF60) projects the sun and culls it
    // against the guest camera before drawing the fans. Keep the original
    // fixed-point coordinates, shades and sprite parameters it emits.
    void capturePalSolarReg(uint8_t *rdram, PS2Runtime *runtime, uint32_t caller, uint64_t value)
    {
        switch (caller)
        {
        case 0x0109B380u: // TEST_1 at the start of the visible layer 20 path
            syncFrame(rdram, runtime);
            g_capturePalSolarFlare = word(kPalCurrentLayer) == 20u &&
                                     native_renderer::tuning().bloom && palComparisonSpan(g_cameraContext, 0x4DCu);
            if (!g_capturePalSolarFlare)
                return;
            g_palSolarFlare.enabled = false;
            g_palSolarFlare.vertexCount = g_palSolarFlare.spriteMask = 0;
            g_palSolarFlare.drawWidth = g_viewport.drawWidth;
            g_palSolarFlare.drawHeight = g_viewport.drawHeight;
            g_palSolarFlare.zA = real(g_cameraContext + 0x4C8u);
            g_palSolarFlare.zB = real(g_cameraContext + 0x4D8u);
            g_palSolarFlare.strength = native_renderer::tuning().bloomStrength;
            return;
        case 0x0109C83Cu: // outside the view, fade the 64 x 64 feedback by 8/128
            syncFrame(rdram, runtime);
            g_palSolarFlare.fadeHistory = true;
            return;
        case 0x0109CA48u: // solarFlareReset clears the same target on layer 19
            syncFrame(rdram, runtime);
            g_palSolarFlare.resetHistory = true;
            return;
        default:
            break;
        }
        if (!g_capturePalSolarFlare)
            return;
        switch (caller)
        {
        case 0x0109B3FCu: // XYOFFSET_1 of the full-size fan mask
            g_palSolarOffset = value;
            break;
        case 0x0109B54Cu: // first centre RGBAQ
        case 0x0109B584u: // remaining centres RGBAQ
        case 0x0109B5E4u: // rim RGBAQ
            g_palSolarColor = static_cast<uint32_t>(value);
            break;
        case 0x0109B5CCu: // centre XYZF2
        case 0x0109B6B0u: // rim XYZF2
            if (g_palSolarFlare.vertexCount < g_palSolarFlare.vertices.size())
            {
                auto &v = g_palSolarFlare.vertices[g_palSolarFlare.vertexCount++];
                v.x = static_cast<float>(int(value & 0xFFFFu) - int(g_palSolarOffset & 0xFFFFu)) / 16.0f;
                v.y = static_cast<float>(int((value >> 16) & 0xFFFFu) - int((g_palSolarOffset >> 32) & 0xFFFFu)) / 16.0f;
                v.color = g_palSolarColor;
                g_palSolarFlare.z = static_cast<uint32_t>((value >> 32) & 0xFFFFFFu);
            }
            break;
        default:
            break;
        }
    }

    constexpr uint32_t kPalSolarSprite = 0x001C0370u;
    PS2Runtime::RecompiledFunction g_palSolarSprite = nullptr;

    void palSolarSpriteHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // spriteTexFast writes directly into the GIF packet. Record only
        // mode 2's offscreen chain and its final additive sprite.
        constexpr std::array<uint32_t, PalSolarFlare::SpriteCount> returns{
            0x0109B89Cu, 0x0109BA48u, 0x0109BBF4u, 0x0109BD60u, 0x0109BF14u,
            0x0109BF44u, 0x0109BF74u, 0x0109BFA4u, 0x0109BFD4u,
            0x0109C26Cu, 0x0109C26Cu, 0x0109C26Cu, 0x0109C26Cu,
            0x0109C44Cu, 0x0109C5F8u, 0x0109C778u
        };
        const uint32_t caller = GPR_U32(ctx, 31);
        if (g_capturePalSolarFlare && caller >= returns.front() && caller <= returns.back())
        {
            const auto at = std::find(returns.begin(), returns.end(), caller);
            if (at != returns.end())
            {
                uint32_t index = static_cast<uint32_t>(at - returns.begin());
                if (index == PalSolarFlare::ZoomFirst)
                {
                    // The four zooms share a loop call. s0 is advanced before
                    // the sprite, so the index is 1 through 4 at this point.
                    const uint32_t zoom = GPR_U32(ctx, 16) - 1u;
                    index += std::min(zoom, 3u);
                }
                const uint32_t uv = GPR_U32(ctx, 9), tint = GPR_U32(ctx, 10);
                if (palComparisonSpan(uv, 16u) && palComparisonSpan(tint, 16u))
                {
                    auto &sprite = g_palSolarFlare.sprites[index];
                    const auto fixed = [](uint32_t n) { return static_cast<float>(static_cast<int32_t>(n)) / 16.0f; };
                    for (uint32_t i = 0; i < 4u; ++i)
                    {
                        sprite.rect[i] = fixed(GPR_U32(ctx, 4u + i));
                        sprite.uv[i] = fixed(word(uv + i * 4u)) + (i < 2u ? 0.5f : 0.0f);
                        sprite.color[i] = static_cast<float>(word(tint + i * 4u) & 0xFFu) / 128.0f;
                    }
                    g_palSolarFlare.spriteMask |= 1u << index;
                }
                if (index == PalSolarFlare::Composite)
                {
                    g_capturePalSolarFlare = false;
                    const uint32_t sprites = g_palSolarFlare.spriteMask;
                    const uint32_t blur = sprites & PalSolarFlare::blurSprites;
                    g_palSolarFlare.enabled =
                        g_palSolarFlare.vertexCount == g_palSolarFlare.vertices.size() &&
                        (sprites & PalSolarFlare::requiredSprites) == PalSolarFlare::requiredSprites &&
                        (blur == 0 || blur == PalSolarFlare::blurSprites);
                    if (g_palSolarFlare.enabled)
                    {
                        static const bool logged = [] {
                            if (std::getenv("SOTC_NATIVE_LOG"))
                                std::fprintf(stderr, "[sotc:pal-native] captured layer 20 solar flare fans and sprites\n");
                            return true;
                        }();
                        (void)logged;
                    }
                }
            }
        }
        g_palSolarSprite(rdram, ctx, runtime);
    }

    void palPreviewGsRegHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t caller = GPR_U32(ctx, 31);
        if (caller >= kPalBloomEnd && caller <= 0x0109CA48u)
            capturePalSolarReg(rdram, runtime, caller, GPR_U64(ctx, 5));
        if (caller == kPalGlyphColorReturn)
            g_palGlyphColor = GPR_U64(ctx, 5);
        // drawFrontFog, fadeScreen and drawDemoBar build their original
        // untextured sprites, including the game-selected bar height and FIX.
        const bool overlay = caller >= kPalDrawFrontFog && caller < kPalScreenBlur;
        const bool bloom = caller >= kPalBloomBegin && caller < kPalBloomEnd;
        const bool ui = std::ranges::any_of(kPalPreviewUi, [caller](Range range) {
            return caller >= range.start && caller < range.end;
        });
        if (overlay || bloom || ui)
        {
            syncFrame(rdram, runtime);
            const uint32_t layer = word(kPalCurrentLayer);
            if (bloom && layer == 20u)
                g_bloomRan = true;
            // The game uses layers 25 through 31 for captions, HUD and menus.
            // The shared sprite helpers also draw to offscreen targets.
            if ((overlay && layer < word(kPalLayerCount)) || (ui && palVisibleUiLayer(layer)))
                feed2DAtLayer(GPR_U32(ctx, 4) & 0xFFu, GPR_U64(ctx, 5), layer, 0u);
        }
        else if (caller >= 0x01097E54u && caller <= 0x01098140u)
        {
            // refractionEnd calls this writer only when the camera is under water.
            // Its layer 19 strips use the distorted ST coordinates from the guest.
            syncFrame(rdram, runtime);
            if (word(kPalCurrentLayer) == 19u)
            {
                const uint32_t requested = g_requested;
                g_requested = kScreenCopy;
                feed2DAtLayer(GPR_U32(ctx, 4) & 0xFFu, GPR_U64(ctx, 5), 19u, 0u);
                g_requested = requested;
            }
        }
        g_gsReg(rdram, ctx, runtime);
    }

    void feedGlPacket(uint32_t start, uint32_t end, uint32_t layer)
    {
        // TEST_1/2 emitted inside an immediate packet can request world
        // occlusion. Keep the test local to the packet and GS context so it
        // cannot leak into HUD draws or a packet without TEST.
        uint32_t depthContexts = 0u;
        for (uint32_t q = start; q + 16u <= end; q += 16u)
        {
            uint64_t value;
            std::memcpy(&value, g_ram + (q & 0x1FFFFF0u), 8);
            const uint32_t reg = word(q + 8u) & 0xFFu;
            if (reg == 0x47u || reg == 0x48u)
            {
                const uint32_t bit = 1u << (reg - 0x47u);
                if (((value >> 16) & 7u) == 5u) // ZTE = 1, ZTST = GEQUAL
                    depthContexts |= bit;
                else
                    depthContexts &= ~bit;
            }
            else
                feed2DAtLayer(reg, value, layer, depthContexts);
        }
    }

    // ---- bossDeathEffectBegin's mask -------------------------------------
    // Adapted from HenryKun55/celosia 9a154f0294, under GPL-3.0.
    //
    // While getNowBossEffect (0x1186290) has bit 0, bossDeathEffectBegin
    // (0x1085640) draws, in layer 8, into a 256 x 256 CT32 buffer (FRAME FBP
    // getFrameBufferSizeFBP() + (W x H) >> 11, FBW 4, XYOFFSET 1920, SCISSOR
    // 0..255): the buffer cleared to 0 (spriteNoTexFast, colour 0), then a
    // 16-segment fan of glColor (0, 0, 0, 1.0) = RGBA (0, 0, 0, 0x80), its
    // centre (real 0x1214740, real 0x1214744) x 256 - 128 and its rim at
    // 256 x real(0x1186298) around it (glVertex2f; TEST ATST NEVER, AFAIL
    // FB_ONLY: every pixel written, ALPHA 0x44 FIX 0x80: Cs). modelDisp then
    // gives the surfaces with flag bit 17 setBossEffectTexture (0x1085400)
    // instead of their own texture: TEX0 that buffer (TBP
    // getFrameBufferSizeTBP() + (W x H) >> 6, TBW 4, CT32, 256 x 256, TCC 1,
    // TFX MODULATE), TEX1 0x60 (linear, no mips), ALPHA 0x44 FIX 0x80
    // (normal blending), TEST 0x51003 (no alpha cut, Z GEQUAL), the same for
    // context 2. So those surfaces are black, their alpha the vertex alpha
    // inside the growing disc and 0 outside it. bossDeathEffectEnd's copies
    // reuse the buffer after the models (round 16's note that the fan has no
    // effect looked at a scene with no bit-17 surface).
    // Here the fan's GIF packet (glEnd from inside bossDeathEffectBegin,
    // XYZ2 in screen space) is rasterised into a host RGBA texture as the GS
    // would fill the buffer, uploaded when it changes, under one of four
    // ids in turn (bounded memory; the frame still in flight keeps its own).
    struct BossMask
    {
        std::atomic<uint64_t> id{0};      // the texture the bit-17 surfaces use (0: none)
        std::atomic<uint64_t> frame{~0ull}; // the game frame it was made in
        uint64_t hash = 0;
        uint32_t slot = 0;
        std::vector<uint8_t> rgba;
    };
    BossMask g_bossMask;
    constexpr uint64_t kBossMaskId = 0x0200B05500000000ull; // bit 57: apart from the texture keys (bit 58) and the meshes (59-63)
    // SOTC_BOSSMASK=0: the bit-17 surfaces keep their own texture (round 26's picture).
    bool bossMaskOn()
    {
        static const bool on = !std::getenv("SOTC_BOSSMASK") || std::atoi(std::getenv("SOTC_BOSSMASK")) != 0;
        return on;
    }

    // The packet's (value, register) qwords from `start` + 0x20 to `end`, as
    // the GS would draw them into the 256 x 256 buffer (XYOFFSET 1920,
    // scissor 0..255, every pixel written): triangles, strips and fans, the
    // kick vertex's colour (flat; the fan's are all one), sampled at the
    // pixels' centres (x + 0.5, y + 0.5): the emulated GS's coverage (round
    // 27, PS2X_GS_FAN_DUMP: 18 057 texels, ~20 differ on the rim).
    void rasteriseBossFan(uint32_t start, uint32_t end, std::vector<uint8_t> &rgba)
    {
        constexpr int kSize = 256;
        rgba.assign(static_cast<size_t>(kSize) * kSize * 4u, 0u);
        struct V
        {
            float x, y;
            uint32_t rgba;
        };
        V ring[3];
        uint32_t n = 0, prim = 0, colour = 0;
        const auto triangle = [&rgba](const V &a, const V &b, const V &c, uint32_t col)
        {
            // Edge functions, made counter-clockwise; top-left rule for ties.
            float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
            if (area == 0.0f)
                return;
            const V *p0 = &a, *p1 = &b, *p2 = &c;
            if (area < 0.0f)
                std::swap(p1, p2), area = -area;
            const int x0 = std::max(0, static_cast<int>(std::floor(std::min({a.x, b.x, c.x}))));
            const int x1 = std::min(kSize - 1, static_cast<int>(std::ceil(std::max({a.x, b.x, c.x}))));
            const int y0 = std::max(0, static_cast<int>(std::floor(std::min({a.y, b.y, c.y}))));
            const int y1 = std::min(kSize - 1, static_cast<int>(std::ceil(std::max({a.y, b.y, c.y}))));
            const V *e[3][2] = {{p0, p1}, {p1, p2}, {p2, p0}};
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x)
                {
                    bool inside = true;
                    for (int k = 0; k < 3 && inside; ++k)
                    {
                        const V &s = *e[k][0], &t = *e[k][1];
                        const float w = (t.x - s.x) * (static_cast<float>(y) + 0.5f - s.y) - (t.y - s.y) * (static_cast<float>(x) + 0.5f - s.x);
                        // A pixel on an edge belongs to one of the two triangles sharing it.
                        const bool owns = (t.y > s.y) || (t.y == s.y && t.x < s.x);
                        inside = w > 0.0f || (w == 0.0f && owns);
                    }
                    if (inside)
                        std::memcpy(&rgba[(static_cast<size_t>(y) * kSize + x) * 4u], &col, 4);
                }
        };
        for (uint32_t q = start + 0x20u; q + 16u <= end; q += 16u)
        {
            uint64_t value;
            std::memcpy(&value, g_ram + (q & 0x1FFFFF0u), 8);
            const uint32_t reg = word(q + 8u) & 0xFFu;
            if (reg == 0x00u)
            {
                prim = static_cast<uint32_t>(value) & 7u;
                n = 0;
            }
            else if (reg == 0x01u)
            {
                const uint32_t r = static_cast<uint32_t>(value) & 0xFFu, g = (static_cast<uint32_t>(value) >> 8) & 0xFFu, b = (static_cast<uint32_t>(value) >> 16) & 0xFFu,
                               a = (static_cast<uint32_t>(value) >> 24) & 0xFFu;
                colour = r | (g << 8) | (b << 16) | (a << 24);
            }
            else if (reg == 0x04u || reg == 0x05u || reg == 0x0Cu || reg == 0x0Du)
            {
                const bool kick = reg == 0x04u || reg == 0x05u;
                V v{static_cast<float>(value & 0xFFFFu) / 16.0f - 1920.0f, static_cast<float>((value >> 16) & 0xFFFFu) / 16.0f - 1920.0f, colour};
                if (prim == 5u) // fan: ring[0] the centre
                {
                    if (n < 2u)
                        ring[n] = v;
                    else
                    {
                        ring[2] = v;
                        if (kick)
                            triangle(ring[0], ring[1], ring[2], colour);
                        ring[1] = v;
                    }
                }
                else if (prim == 4u) // strip
                {
                    if (n < 2u)
                        ring[n] = v;
                    else
                    {
                        ring[2] = v;
                        if (kick)
                            triangle(ring[0], ring[1], ring[2], colour);
                        ring[0] = ring[1];
                        ring[1] = ring[2];
                    }
                }
                else if (prim == 3u) // list
                {
                    ring[n % 3u] = v;
                    if (n % 3u == 2u && kick)
                        triangle(ring[0], ring[1], ring[2], colour);
                }
                ++n;
            }
        }
    }

    // glEnd called by bossDeathEffectBegin: the fan's mask for this frame.
    void captureBossFan(uint32_t start, uint32_t end)
    {
        if (!bossMaskOn() || !start || end <= start + 0x20u || end - start >= 0x10000u)
            return;
        BossMask &m = g_bossMask;
        // The packet's words are what the mask depends on (vertices, colours).
        uint64_t h = 0xcbf29ce484222325ull;
        for (uint32_t q = start + 0x20u; q + 4u <= end; q += 4u)
            h = (h ^ word(q)) * 0x100000001b3ull;
        if (h != m.hash || !m.id.load(std::memory_order_relaxed) || !native_renderer::hasTexture(m.id.load(std::memory_order_relaxed)))
        {
            rasteriseBossFan(start, end, m.rgba);
            m.hash = h;
            m.slot = (m.slot + 1u) & 3u;
            const uint64_t id = kBossMaskId | m.slot;
            native_renderer::uploadTexture(id, 256u, 256u, m.rgba.data(), 1u);
            m.id.store(id, std::memory_order_relaxed);
            static const bool log = std::getenv("SOTC_BOSSMASK_LOG") != nullptr;
            if (log)
            {
                uint32_t covered = 0;
                for (size_t i = 3; i < m.rgba.size(); i += 4u)
                    covered += m.rgba[i] != 0u;
                std::fprintf(stderr, "[bossmask] frame %llu id %016llx radius %g centre %g %g texels %u (%u qwords)\n", (unsigned long long)g_frame,
                             (unsigned long long)id, real(0x01186298u), real(0x01214740u), real(0x01214744u), covered, (end - start) / 16u - 2u);
                // SOTC_BOSSMASK_DUMP=<dir>: each new mask as a PPM of its alpha.
                if (const char *dir = std::getenv("SOTC_BOSSMASK_DUMP"))
                {
                    char path[512];
                    std::snprintf(path, sizeof(path), "%s/bossmask_%06llu.pgm", dir, (unsigned long long)g_frame);
                    if (FILE *f = std::fopen(path, "wb"))
                    {
                        std::fprintf(f, "P5 256 256 255\n");
                        for (size_t i = 3; i < m.rgba.size(); i += 4u)
                            std::fputc(m.rgba[i] ? 255 : 0, f);
                        std::fclose(f);
                    }
                }
            }
        }
        m.frame.store(g_frame, std::memory_order_relaxed);
    }
    // The mask for this frame's bit-17 surfaces: made this frame or the last
    // (0: none; the draw is left out, as an empty mask would show nothing).
    uint64_t bossMaskTexture()
    {
        const uint64_t frame = g_bossMask.frame.load(std::memory_order_relaxed);
        if (frame == ~0ull || frame + 1u < g_frame)
            return 0;
        return g_bossMask.id.load(std::memory_order_relaxed);
    }

    // The gl* immediate API (glBeginWithDlLayerNo .. glEnd) builds a GIF
    // packet on the CPU: at *0x1186398 a DMA tag, a GIF tag (+0x10, A+D),
    // then (value, register) pairs up to *0x1186394: TEST, PRIM, and per
    // vertex RGBAQ, ST or UV, XYZ2 already in screen space. glEnd chains it
    // in the layer glBegin pushed; here the pairs go through the 2D path.
    constexpr uint32_t kGlEnd = 0x0108D060u;
    PS2Runtime::RecompiledFunction g_glEnd = nullptr;

    // Opt-in, bounded scene evidence. This never changes guest or draw state.
    // Limit both the number of callers and events, even across long QA runs.
    bool effectDiagnosticEvent(uint32_t caller)
    {
        static const bool enabled = std::getenv("SOTC_HYDRUS_TRACE") != nullptr;
        if (!enabled)
            return false;
        struct Seen { uint32_t count = 0; uint64_t frame = ~0ull; };
        static std::map<uint32_t, Seen> counts;
        if (counts.size() >= 32u && !counts.count(caller) && caller != 0x01385528u)
            return false;
        Seen &seen = counts[caller];
        if (seen.count >= 64u || seen.frame == g_frame || (seen.count >= 4u && g_frame - seen.frame < 60u))
            return false;
        ++seen.count;
        seen.frame = g_frame;
        return true;
    }

    void diagnoseGlPacket(uint32_t caller, uint32_t start, uint32_t end)
    {
        if (!start || end <= start + 0x20u || end - start >= 0x100000u || !effectDiagnosticEvent(caller))
            return;
        uint64_t test[2] = {}, prim = 0;
        uint32_t tests = 0, vertices = 0, minZ = ~0u, maxZ = 0;
        uint32_t minX = ~0u, maxX = 0, minY = ~0u, maxY = 0;
        for (uint32_t q = start + 0x20u; q + 16u <= end; q += 16u)
        {
            uint64_t value;
            std::memcpy(&value, g_ram + (q & 0x1FFFFF0u), 8);
            const uint32_t reg = word(q + 8u) & 0xFFu;
            if (reg == 0x47u || reg == 0x48u)
            {
                test[reg - 0x47u] = value;
                tests |= 1u << (reg - 0x47u);
            }
            if (reg == 0u)
                prim = value;
            if (reg == 4u || reg == 5u || reg == 12u || reg == 13u)
            {
                const uint32_t z = static_cast<uint32_t>(value >> 32) & ((reg == 4u || reg == 12u) ? 0xFFFFFFu : ~0u);
                const uint32_t x = value & 0xFFFFu, y = (value >> 16) & 0xFFFFu;
                minX = std::min(minX, x); maxX = std::max(maxX, x);
                minY = std::min(minY, y); maxY = std::max(maxY, y);
                minZ = std::min(minZ, z); maxZ = std::max(maxZ, z);
                ++vertices;
            }
        }
        std::fprintf(stderr, "[effect-gl] frame %llu ra %08x layer %u header %08x prim %03llx tests %x test1 %016llx test2 %016llx vertices %u xy %u,%u..%u,%u z %08x..%08x\n",
                     static_cast<unsigned long long>(g_frame), caller, currentLayer(25u), g_requested,
                     static_cast<unsigned long long>(prim), tests, static_cast<unsigned long long>(test[0]),
                     static_cast<unsigned long long>(test[1]), vertices, minX, minY, maxX, maxY, minZ, maxZ);
    }

    // refractionEnd emits its grid through gsReg rather than glEnd. Summarize
    // the preceding frame on its next invocation; never log every vertex.
    void diagnoseUnderwaterRegister(uint32_t reg, uint64_t value)
    {
        static const bool enabled = std::getenv("SOTC_HYDRUS_TRACE") != nullptr;
        if (!enabled)
            return;
        struct Packet
        {
            uint64_t frame = ~0ull, test = 0, prim = 0;
            uint32_t vertices = 0, minZ = ~0u, maxZ = 0;
        };
        static Packet packet;
        if (packet.frame != g_frame)
        {
            if (packet.vertices && effectDiagnosticEvent(0x0109C610u))
                std::fprintf(stderr, "[effect-underwater] frame %llu layer 19 test %016llx prim %03llx vertices %u z %08x..%08x view %g..%g fog %u\n",
                             static_cast<unsigned long long>(packet.frame), static_cast<unsigned long long>(packet.test),
                             static_cast<unsigned long long>(packet.prim), packet.vertices, packet.minZ, packet.maxZ,
                             viewDepth(packet.minZ), viewDepth(packet.maxZ), word(0x1186328u));
            packet = {};
            packet.frame = g_frame;
        }
        if (reg == 0x47u) packet.test = value;
        if (reg == 0u) packet.prim = value;
        if (reg == 4u || reg == 5u || reg == 12u || reg == 13u)
        {
            const uint32_t z = static_cast<uint32_t>(value >> 32) & ((reg == 4u || reg == 12u) ? 0xFFFFFFu : ~0u);
            packet.minZ = std::min(packet.minZ, z);
            packet.maxZ = std::max(packet.maxZ, z);
            ++packet.vertices;
        }
    }

    void diagnoseWeakSurface(uint32_t header, uint32_t surface, uint32_t s, uint64_t flags, uint64_t textureId)
    {
        static const bool enabled = std::getenv("SOTC_HYDRUS_TRACE") != nullptr;
        if (!enabled)
            return;
        // SCRExecBossPreProcess uses the signed upper ten flag bits, minus
        // one, as getWeakPointEffectIntensity's index. Zero is not a weak map.
        const int32_t index = static_cast<int32_t>(static_cast<int64_t>(flags) >> 54) - 1;
        if (index < 0 || index >= 8 || !effectDiagnosticEvent(0xF0000000u | static_cast<uint32_t>(index)))
            return;
        const auto ramSpan = [](uint32_t address, uint32_t size) -> uint32_t
        {
            address &= 0x0FFFFFFFu;
            return address && size <= 0x02000000u && address <= 0x02000000u - size ? address : 0u;
        };
        const uint32_t texIndex = word(s + 0x2Cu);
        const uint32_t object = texIndex < word(header + 0x44u) ? word(word(header + 0x40u) + texIndex * 0x20u + 0x10u) : 0u;
        const uint32_t nto = object ? ramSpan(word(object + 0x20u), 0x20u) : 0u;
        const uint32_t psm = nto ? word(nto + 0x1Cu) & 0x3Fu : ~0u;
        const uint32_t bytes = psm == 0x14u ? 64u : (psm == 0x13u ? 1024u : 0u);
        const uint32_t clut = bytes ? textureClut(nto, bytes) : 0u;
        uint32_t minAlpha = 255u, maxAlpha = 0u, nonzero = 0u;
        if (clut)
            for (uint32_t i = 0; i < bytes / 4u; ++i)
            {
                const uint32_t alpha = word(clut + i * 4u) >> 24;
                minAlpha = std::min(minAlpha, alpha); maxAlpha = std::max(maxAlpha, alpha);
                nonzero += alpha != 0u;
            }
        std::fprintf(stderr, "[effect-weak] frame %llu model %08x surface %u flags %016llx index %d intensity %g nto %08x texture %016llx clut %08x alpha %u..%u nonzero %u/%u\n",
                     static_cast<unsigned long long>(g_frame), header, surface, static_cast<unsigned long long>(flags), index,
                     real(0x011E62A4u + static_cast<uint32_t>(index) * 120u), nto, static_cast<unsigned long long>(textureId),
                     clut, clut ? minAlpha : 0u, maxAlpha, nonzero, bytes / 4u);
    }

    void glEndHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        syncFrame(rdram);
        static const bool off = std::getenv("SOTC_NATIVE_NOGL") != nullptr;
        const uint32_t start = word(0x01186398u), end = word(0x01186394u);
        // Not drawn here: bossDeathEffectBegin's fan goes to an off-screen buffer.
        const uint32_t ra = GPR_U32(ctx, 31);
        diagnoseGlPacket(ra, start, end);
        const bool offScreen = ra >= 0x01085640u && ra < 0x01085E40u;
        if (offScreen)
            captureBossFan(start, end);
        // 0x10f3fb0's strips (the blur along a moving character's limbs) sample
        // the copy of the screen 0x10f37c8 made in their layer (UV in its 256 x
        // 256 texels). DispWithSwordBlur (0x13fdd68) does the same for the sword,
        // with its own copy (0x13fdb28).
        // 0x113e218's fans and strips (the particle emitters' air distortion, layer
        // 19) sample a copy of the screen too: their ST is the vertex's own place
        // on it, and 0x1142230 binds it without a texture request, so g_requested
        // still names another draw's texture.
        const bool haze = (ra >= 0x010F3FB0u && ra < 0x010F4890u) || (ra >= 0x0113E218u && ra < 0x0113E6C8u) ||
                          (ra >= 0x013FDD68u && ra < 0x013FE720u);
        const uint32_t requested = g_requested;
        if (haze)
            g_requested = kScreenCopy;
        if (!off && !offScreen && start && end > start + 0x20u && end - start < 0x100000u && word(0x0118B5B0u) == 0u)
        {
            const uint32_t layer = currentLayer(25u);
            static const bool log = std::getenv("SOTC_NATIVE_LOG") != nullptr;
            if (log)
            {
                static std::set<uint64_t> seen;
                if (seen.insert((static_cast<uint64_t>(GPR_U32(ctx, 31)) << 8) | layer).second)
                    std::fprintf(stderr, "[gl] ra %08x layer %u qwords %u\n", GPR_U32(ctx, 31), layer, (end - start) / 16u - 2u);
            }
            feedGlPacket(start + 0x20u, end, layer);
        }
        g_requested = requested;
        g_glEnd(rdram, ctx, runtime);
    }

    void gsRegHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t ra = GPR_U32(ctx, 31);
        gsRegCensus(ra);
        // SOTC_LOG_GSREG=<reg>: who writes that register, in which layer, with what (debugging).
        static const int logReg = std::getenv("SOTC_LOG_GSREG") ? static_cast<int>(std::strtol(std::getenv("SOTC_LOG_GSREG"), nullptr, 0)) : -1;
        if (logReg >= 0 && (GPR_U32(ctx, 4) & 0xFFu) == static_cast<uint32_t>(logReg))
        {
            static std::set<std::pair<uint32_t, uint64_t>> seen;
            if (seen.insert({ra, GPR_U64(ctx, 5)}).second && seen.size() < 300)
                std::fprintf(stderr, "[gsreg-log] ra %08x layer %u value %016llx\n", ra, currentLayer(99u),
                             static_cast<unsigned long long>(GPR_U64(ctx, 5)));
        }
        if (ra >= 0x0109E2A0u && ra < 0x0109FB08u)
            g_bloomRan = true;
        if (ra >= 0x01089BF8u && ra < 0x0108A0E0u)
        {
            // feedbackBlur / feedbackBlur2 (layer 29): the display buffer, the
            // last frame shown, laid over the new one (FIX or vertex alpha).
            syncFrame(rdram);
            if (!native_renderer::tuning().feedback)
            {
                g_gsReg(rdram, ctx, runtime);
                return;
            }
            const uint32_t requested = g_requested;
            g_requested = kPreviousFrame;
            feed2D(GPR_U32(ctx, 4) & 0xFFu, GPR_U64(ctx, 5));
            g_requested = requested;
            g_gsReg(rdram, ctx, runtime);
            return;
        }
        // The screen copies of the limb and sword blurs set the ALPHA their strips
        // blend by, which send none of their own. Without it they took the last
        // 2D draw's: an additive one lit the limbs up as if the bones showed.
        if (((ra >= 0x010F37C8u && ra < 0x010F3A08u) || (ra >= 0x013FDB28u && ra < 0x013FDD68u)) &&
            (GPR_U32(ctx, 4) & 0xFFu) == 0x42u)
        {
            syncFrame(rdram);
            g_2d.alpha = GPR_U64(ctx, 5);
        }
        if (ra >= 0x0109C610u && ra < 0x0109CD28u)
        {
            // refractionEnd under water (0x109c610): a grid of strips over the
            // screen at layer 19, its ST waving over refractionBegin's 256 x 256
            // copy of the picture so far.
            syncFrame(rdram);
            diagnoseUnderwaterRegister(GPR_U32(ctx, 4) & 0xFFu, GPR_U64(ctx, 5));
            const uint32_t requested = g_requested;
            g_requested = kScreenCopy;
            feed2D(GPR_U32(ctx, 4) & 0xFFu, GPR_U64(ctx, 5));
            g_requested = requested;
            g_gsReg(rdram, ctx, runtime);
            return;
        }
        for (const Range &r : k2D)
        {
            if (ra < r.start || ra >= r.end)
                continue;
            syncFrame(rdram);
            const uint32_t reg = GPR_U32(ctx, 4) & 0xFFu;
            const uint64_t value = GPR_U64(ctx, 5);
            // The SCUS title menu and title options open their layer-25
            // backdrop packet with this TEST write.
            if (ra == 0x01403470u && reg == 0x47u && value == 0x31001u)
                g_titleBackdropDrawn = true;
            if (reg == 0x08u)
                captureLifeBarClamp(ra, GPR_U32(ctx, 29), value);
            // The verified sprite's PRIM immediately follows its CLAMP.
            // Other draw paths start a fresh primitive without the state.
            const uint64_t repeat = reg == 0x00u && ra == 0x010A5050u ? g_2d.prim & kLifeBarRepeatMask : 0u;
            feed2D(reg, value | repeat);
            break;
        }
        g_gsReg(rdram, ctx, runtime);
    }

    void texTransRequestHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_ram = rdram;
        const uint32_t resource = GPR_U32(ctx, 4);
        g_requested = resource ? word(resource + 0x20u) : 0u;
        g_texTransRequest(rdram, ctx, runtime);
    }

    void palPreviewTexTransRequestHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_ram = rdram;
        g_requested = 0u;
        const uint32_t resource = GPR_U32(ctx, 4);
        if (palComparisonSpan(resource, 0x24u))
        {
            const uint32_t header = word(resource + 0x20u);
            if (palComparisonSpan(header, 0x20u) && word(header) == 0x324F544Eu) // NTO2
            {
                const uint32_t format = word(header + 0x1Cu), psm = format & 0x3Fu;
                if ((psm == 0u || psm == 0x13u || psm == 0x14u) &&
                    ((format >> 16) & 0xFu) <= 10u && ((format >> 20) & 0xFu) <= 10u)
                    g_requested = header;
            }
        }
        g_texTransRequest(rdram, ctx, runtime);
    }

    void pushLayerHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // callGuest sets pc to the entry on a fresh call. A continuation has
        // already consumed the entry arguments and must only run the original.
        if (ctx->pc != kPushLayer)
        {
            g_pushLayer(rdram, ctx, runtime);
            syncLayersFromSdk(rdram);
            return;
        }
        // SOTC_LOG_LAYER=<n> (debugging): who pushes display list layer n (caller, count).
        static const int logLayer = std::getenv("SOTC_LOG_LAYER") ? std::atoi(std::getenv("SOTC_LOG_LAYER")) : -1;
        if (logLayer >= 0 && GPR_U32(ctx, 4) == static_cast<uint32_t>(logLayer))
        {
            static std::map<uint32_t, uint64_t> callers;
            const uint64_t n = ++callers[GPR_U32(ctx, 31)];
            if (n == 1u || n % 600u == 0u)
                std::fprintf(stderr, "[layer %d] pushed from %08x (%llu)\n", logLayer, GPR_U32(ctx, 31), static_cast<unsigned long long>(n));
            if (GPR_U32(ctx, 31) == 0x010860F8u && (n < 40u || n % 60u == 0u))
                std::fprintf(stderr, "[bossfx] frame %u flags %x radius %g rounds %d tint %08x %08x %08x sharp %08x blur %08x clear %08x %08x %08x %08x fade %08x %08x %08x %08x\n", g_frame,
                             word(0x01186290u), real(0x01186298u), static_cast<int>(word(0x011862A0u)), word(0x011862B0u), word(0x011862B4u), word(0x011862B8u), word(0x011862C4u), word(0x011862C0u),
                             word(0x01186280u), word(0x01186284u), word(0x01186288u), word(0x0118628Cu), word(0x01186260u), word(0x01186264u), word(0x01186268u), word(0x0118626Cu));
        }
        // Testing: refractionEnd's underwater waves on any scene (the flag
        // getFogUnderWater reads, set just before refractionEnd tests it).
        static const bool underwater = std::getenv("SOTC_FORCE_UNDERWATER") != nullptr;
        if (underwater && GPR_U32(ctx, 31) == 0x0109D018u)
        {
            const uint32_t one = 1u;
            std::memcpy(rdram + 0x1186328u, &one, 4);
        }
        // Testing: feedbackBlur2's trail at this alpha (graphFrameFinish reads
        // 0x118b740 after refractionEnd).
        static const int feedback = std::getenv("SOTC_FORCE_FEEDBACK") ? std::atoi(std::getenv("SOTC_FORCE_FEEDBACK")) : 0;
        if (feedback && GPR_U32(ctx, 31) == 0x0109D018u)
            std::memcpy(rdram + 0x118B740u, &feedback, 4);
        // feedbackBlur2 sets no ALPHA: its sprite blends by the layer's root
        // context, ALPHA 0x60 ((Cs - Cs) x FIX + Cd: no change), as the GS shows.
        if (GPR_U32(ctx, 31) >= 0x01089E50u && GPR_U32(ctx, 31) < 0x0108A0E0u)
            g_2d.alpha = 0x60u;
        // Testing: bossDeathEffectBegin's fan (bit 0 of 0x1186290) at this radius.
        static const float fan = std::getenv("SOTC_FORCE_BOSSFAN") ? static_cast<float>(std::atof(std::getenv("SOTC_FORCE_BOSSFAN"))) : 0.0f;
        if (fan > 0.0f && GPR_U32(ctx, 31) == 0x01085910u)
        {
            uint32_t flags;
            std::memcpy(&flags, rdram + 0x1186290u, 4);
            flags |= 1u;
            std::memcpy(rdram + 0x1186290u, &flags, 4);
            std::memcpy(rdram + 0x1186298u, &fan, 4);
            const float none = 0.0f;
            std::memcpy(rdram + 0x118629Cu, &none, 4);
        }
        g_pushLayer(rdram, ctx, runtime);
        syncLayersFromSdk(rdram);
    }

    // USA shadowDisp calls iosDlPopLayer after chaining the volume. The
    // skinned caller tail-jumps to the generated function, bypassing entry hooks.
    constexpr uint32_t kShadowPopSkinned = 0x0109E1C4u, kShadowPopRigid = 0x0109E274u;
    void shadowCapture(uint32_t chain, uint32_t model, bool skinnedShadow);

    void popLayerHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t caller = GPR_U32(ctx, 31);
        if (ctx->pc == kPopLayer && (caller == kShadowPopSkinned || caller == kShadowPopRigid))
        {
            syncFrame(rdram, runtime);
            shadowCapture(GPR_U32(ctx, 18), GPR_U32(ctx, 17), caller == kShadowPopSkinned);
        }
        g_popLayer(rdram, ctx, runtime);
        syncLayersFromSdk(rdram);
    }

    // ---- Cloth and hair: meshDisp -------------------------------------------
    //
    // meshCreate builds a grid of rows x columns simulated on the CPU (two
    // buffers, the current one at +0x10 of the "#" object's +0x20 block:
    // [0]/[1] buffers, [2] rows, [3] columns, [4] current). A buffer holds
    // the view matrix (qwords 4-7), then per row an UNPACK and `columns`
    // vertices of 4 qwords: world position, normal, ST(Q), colour (floats,
    // 0x80 = 1); triangle strips join each row to the next. meshDisp (0x109ab80)
    // chains the current buffer; the caller has asked for the texture.
    // Lights in camera space: those of the last skinned part drawn (the
    // character the cloth hangs from).
    float g_viewLights[32];
    bool g_haveViewLights = false;
    constexpr uint32_t kMeshDisp = 0x0109AB80u, kPalMeshDisp = 0x01095FD8u;
    constexpr uint32_t kMeshSetSurface = 0x01099768u, kMeshSetSurfaceReturn = 0x0113822Cu;
    constexpr uint32_t kClothMeshReturn = 0x01138274u;
    constexpr uint32_t kPalMeshSetSurface = 0x01094B88u, kPalMeshSetSurfaceReturn = 0x01135884u;
    constexpr uint32_t kPalClothMeshReturn = 0x011358CCu, kPalTendrilMeshReturn = 0x01393514u;
    PS2Runtime::RecompiledFunction g_meshDisp = nullptr;
    PS2Runtime::RecompiledFunction g_meshSetSurface = nullptr;

    struct MeshMaterial
    {
        uint32_t header = 0, surface = 0;
        uint64_t frame = ~0ull;
    } g_meshMaterial;

    void meshSetSurfaceHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // The cloth caller selects its model material just before meshDisp.
        // Capture the arguments even if modelSetSurface already cached the
        // selection and does not call texTransRequest again.
        const uint32_t entry = g_palNativePreview ? kPalMeshSetSurface : kMeshSetSurface;
        const uint32_t caller = g_palNativePreview ? kPalMeshSetSurfaceReturn : kMeshSetSurfaceReturn;
        if (ctx->pc == entry && GPR_U32(ctx, 31) == caller)
        {
            syncFrame(rdram, runtime);
            g_meshMaterial = {GPR_U32(ctx, 4), GPR_U32(ctx, 5), g_frame};
        }
        g_meshSetSurface(rdram, ctx, runtime);
    }

    uint32_t horseManeTexture(uint32_t model, uint32_t surface, uint32_t material)
    {
        // USA mane grids on surfaces 3 and 4 still set GIF TME with
        // texture mode zero. They share Agro's hair atlas with the tail.
        // The last global transfer can belong to another layer (bird feathers).
        if ((surface != 3u && surface != 4u) || word(material + 0x18u) != 0x2000009Du)
            return 0;
        constexpr uint32_t hairIndex = 7u;
        const uint32_t table = word(model + 0x40u);
        if (word(model + 0x44u) <= hairIndex || !palComparisonSpan(table, (hairIndex + 1u) * 0x20u))
            return 0;
        const uint32_t object = word(table + hairIndex * 0x20u + 0x10u);
        if (!palComparisonSpan(object, 0x24u))
            return 0;
        const uint32_t nto2 = word(object + 0x20u);
        const uint32_t physical = nto2 & 0x1FFFFFFFu;
        constexpr char name[] = "horse_hair_mip";
        if (!palComparisonSpan(nto2, 0x90u) || physical < 0x1Eu || word(nto2) != 0x324F544Eu ||
            std::memcmp(g_ram + physical - 0x1Eu, name, sizeof(name)) != 0)
            return 0;
        return nto2;
    }

    bool applyMeshMaterial(native_renderer::DrawState &state, bool textured)
    {
        const uint32_t model = g_meshMaterial.header, surface = g_meshMaterial.surface;
        if (!palComparisonSpan(model, 0x64u) || surface >= word(model + 0x54u))
            return false;
        const uint32_t base = word(model + 0x50u);
        const uint64_t offset = uint64_t(surface) * 0x120u;
        if (offset >= PS2_RAM_SIZE || !palComparisonSpan(base, static_cast<uint32_t>(offset) + 0x120u))
            return false;
        const uint32_t material = base + static_cast<uint32_t>(offset);
        const uint32_t mode = word(material + 0x1Cu);
        uint32_t mane = 0;
        if (textured && mode != 1u && mode != 2u && !g_palNativePreview)
        {
            if (mode != 0u || !(mane = horseManeTexture(model, surface, material)))
                return false;
        }
        if (state.blend != native_renderer::Blend::Opaque)
            state.blend = surfaceBlend(material);
        state.clamp = surfaceClamp(material);
        if (mane)
        {
            state.texture = texture(mane);
            if (state.texture)
                textureAlphaTest(mane, state);
        }
        else if (textured && (mode == 1u || mode == 2u))
        {
            state.texture = surfaceTexture(model, surface);
            if (state.texture)
                surfaceAlphaTest(model, surface, state);
        }
        return true;
    }

    void meshDispHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_palNativePreview && ctx->pc != kPalMeshDisp)
        {
            g_meshDisp(rdram, ctx, runtime);
            return;
        }
        syncFrame(rdram, runtime);
        const uint32_t object = GPR_U32(ctx, 4);
        const uint32_t header = g_requested;
        const uint32_t caller = GPR_U32(ctx, 31);
        const uint32_t layer = g_palNativePreview ? word(kPalCurrentLayer) : currentLayer(2u);
        g_meshDisp(rdram, ctx, runtime);
        HookTimer hookTimer;
        if (g_palNativePreview &&
            (!palComparisonSpan(object, 0x34u) || !palComparisonSpan(g_cameraContext, 0x5E0u) ||
             layer >= word(kPalLayerCount) || layer == 12u || layer == 13u))
            return;
        if (!g_cameraContext || g_ram[(object + 8u) & 0x1FFFFFFu] != '#')
            return;
        const uint32_t base = object + 0x20u;
        const uint32_t rows = word(base + 8u), columns = word(base + 12u);
        const uint32_t active = word(base + 16u);
        const uint32_t buffer = word(base + (active & 1u) * 4u);
        if (rows < 2u || rows > 64u || columns < 2u || columns > 64u || !buffer)
            return;
        const uint32_t rowBytes = columns * 0x40u + 0x10u;
        if (g_palNativePreview && (active > 1u || !palComparisonSpan(buffer, 0xB0u + rows * rowBytes)))
            return;
        float view[16]; // the buffer's view matrix: normals to camera space
        for (int i = 0; i < 16; ++i)
            view[i] = real(buffer + 0x40u + i * 4u);
        auto vertexAt = [&](uint32_t r, uint32_t c)
        {
            const uint32_t q = buffer + 0xB0u + r * rowBytes + c * 0x40u;
            native_renderer::Vertex v{};
            v.x = real(q);
            v.y = real(q + 4u);
            v.z = real(q + 8u);
            const float nx = real(q + 16u), ny = real(q + 20u), nz = real(q + 24u);
            v.nx = view[0] * nx + view[4] * ny + view[8] * nz;
            v.ny = view[1] * nx + view[5] * ny + view[9] * nz;
            v.nz = view[2] * nx + view[6] * ny + view[10] * nz;
            v.u = real(q + 32u);
            v.v = real(q + 36u);
            const auto colour = [](float value) {
                return static_cast<uint8_t>(std::min(255.0f, std::max(0.0f, value)));
            };
            v.r = colour(real(q + 48u));
            v.g = colour(real(q + 52u));
            v.b = colour(real(q + 56u));
            v.a = colour(real(q + 60u));
            return v;
        };
        static std::vector<native_renderer::Vertex> tris;
        const uint64_t mesh = (1ull << 60) | g_skinnedDraws++;
        const bool fast = native_renderer::tuning().fastHooks;
        const uint32_t total = (rows - 1u) * (columns - 1u) * 6u;
        if (native_renderer::Vertex *out = fast ? native_renderer::frameMesh(total) : nullptr)
        {
            // Each grid vertex read once, the triangles written in place.
            static std::vector<native_renderer::Vertex> grid;
            grid.resize(rows * columns);
            for (uint32_t r = 0; r < rows; ++r)
                for (uint32_t c = 0; c < columns; ++c)
                    grid[r * columns + c] = vertexAt(r, c);
            for (uint32_t r = 0; r + 1u < rows; ++r)
                for (uint32_t c = 0; c + 1u < columns; ++c)
                {
                    const native_renderer::Vertex &a = grid[r * columns + c], &b = grid[r * columns + c + 1u], &d = grid[(r + 1u) * columns + c],
                                                  &e = grid[(r + 1u) * columns + c + 1u];
                    *out++ = a, *out++ = b, *out++ = d, *out++ = b, *out++ = e, *out++ = d;
                }
            native_renderer::commitFrameMesh(mesh, total);
        }
        else if (!fast || g_palNativePreview)
        {
            tris.clear();
            for (uint32_t r = 0; r + 1u < rows; ++r)
                for (uint32_t c = 0; c + 1u < columns; ++c)
                {
                    const native_renderer::Vertex a = vertexAt(r, c), b = vertexAt(r, c + 1u), d = vertexAt(r + 1u, c), e = vertexAt(r + 1u, c + 1u);
                    tris.insert(tris.end(), {a, b, d, b, e, d});
                }
            native_renderer::uploadMesh(mesh, tris.data(), static_cast<uint32_t>(tris.size()), true);
        }
        // The grid has its own view matrix. In particular, the death tendrils
        // are already in camera space, unlike Wander's world-space cape.
        // Adapted from HenryKun55/celosia 9a154f0294 (GPL-3.0).
        float worldClip[16], projection[16], product[16];
        for (int i = 0; i < 16; ++i)
        {
            worldClip[i] = real(g_cameraContext + 0x5A0u + i * 4u);
            projection[i] = real(g_cameraContext + 0x40u + i * 4u);
        }
        float diff = 0.0f, scale = 1e-6f;
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
            {
                float sum = 0.0f;
                for (int k = 0; k < 4; ++k)
                    sum += projection[k * 4 + r] * view[c * 4 + k];
                product[c * 4 + r] = sum;
                diff = std::max(diff, std::fabs(sum - worldClip[c * 4 + r]));
                scale = std::max(scale, std::fabs(sum));
            }
        // Keep the body's exact camera bits for the usual cape matrix.
        const float *camera = diff > scale * 1e-3f ? product : worldClip;
        native_renderer::DrawState state;
        state.order = layer;
        const bool clothMaterial = caller == (g_palNativePreview ? kPalClothMeshReturn : kClothMeshReturn) &&
                                   g_meshMaterial.frame == g_frame;
        if (g_palNativePreview || clothMaterial)
        {
            const uint32_t prim = word(buffer + 0x24u) >> 15u; // PRIM in the GIFtag
            const bool textured = (prim & 0x10u) != 0u;
            if ((prim & 0x40u) == 0u)
                state.blend = native_renderer::Blend::Opaque;
            const bool material = clothMaterial && applyMeshMaterial(state, textured);
            if (textured && !material)
                state.texture = texture(header);
            if (g_palNativePreview && caller == kPalTendrilMeshReturn)
            {
                // The tendril caller emits TEST_1=0x51001: alpha NEVER with
                // FB_ONLY on failure, and depth GEQUAL.
                state.framebufferOnlyAlphaFail = true;
                state.noDepthWrite = true;
            }
        }
        else
        {
            state.texture = texture(header);
        }
        if (!g_palNativePreview)
            state.fogged = layer == 2u || layer == 3u;
        if (g_haveViewLights)
        {
            state.lit = true;
            std::memcpy(state.light, g_viewLights, sizeof(state.light));
        }
        native_renderer::draw(mesh, camera, state);
        ++g_frameDraws;
    }

    void installMeshHooks(PS2Runtime &runtime)
    {
        const uint32_t meshDisp = g_palNativePreview ? kPalMeshDisp : kMeshDisp;
        if (!runtime.hasFunction(meshDisp))
            return;
        g_meshDisp = runtime.lookupFunction(meshDisp);
        runtime.registerFunction(meshDisp, meshDispHook);
        const uint32_t setSurface = g_palNativePreview ? kPalMeshSetSurface : kMeshSetSurface;
        if (runtime.hasFunction(setSurface))
        {
            g_meshSetSurface = runtime.lookupFunction(setSurface);
            runtime.registerFunction(setSurface, meshSetSurfaceHook);
        }
    }

    // ---- Shadows: shadowDisp -------------------------------------------------
    constexpr uint32_t kPalShadowDisp = 0x01099540u;
    constexpr uint32_t kPalShadowPending = 0x01195AE0u, kPalShadowDebug = 0x01195AE8u;
    PS2Runtime::RecompiledFunction g_shadowDisp = nullptr;

    // shadowDisp(instance chain, shadow model) (0x109e0e8): microcode 8 takes
    // the shadow model's triangles (V3-32 strips, the REF at model + 0x1c)
    // to camera space by the instance's matrix (its chain's RET packet),
    // extrudes each vertex by the vector in the w of the instance's light
    // rows (VU 984-986), and draws each triangle's prism, its faces counted
    // up or down by their facing on a buffer the game then darkens
    // (shadowDraw; ALPHA 0x64 FIX 0x40: half). Skinned shadow models
    // (shadowDisp's t2 set: microcode 5 loads the instance's bone palette,
    // microcode 9 draws) carry a second qword per vertex: x/y/z = bone index
    // + weight (the fraction), w = n; the vertex is the sum over the first
    // n + 1 components of weight x (palette matrix index, camera space).
    constexpr float kShadowNear = 0.1f;

    void shadowDispHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_ram = rdram;
        // shadowReset opens the PAL shadow pass and shadowDraw closes it.
        // The game's debug branch sends visible volumes to layer 3.
        if (ctx->pc != kPalShadowDisp || !word(kPalShadowPending) || word(kPalShadowDebug))
        {
            g_shadowDisp(rdram, ctx, runtime);
            return;
        }
        syncFrame(rdram, runtime);
        const uint32_t chain = GPR_U32(ctx, 4), model = GPR_U32(ctx, 5);
        const bool skinnedShadow = GPR_U32(ctx, 10) != 0u;
        g_shadowDisp(rdram, ctx, runtime);
        shadowCapture(chain, model, skinnedShadow);
    }

    void shadowCapture(uint32_t chain, uint32_t model, bool skinnedShadow)
    {
        HookTimer hookTimer;
        const bool shadows = native_renderer::tuning().shadows;
        static const bool idColours = std::getenv("SOTC_NATIVE_IDCOLOR") != nullptr;
        if (g_palNativePreview && (!palComparisonSpan(chain, 0x40u) || !palComparisonSpan(model, 0x20u) ||
                                   !palComparisonSpan(g_cameraContext, 0x80u)))
            return;
        if (!shadows || idColours || !model || !g_cameraContext || ((word(chain) >> 28) & 7u) != 2u)
            return;
        const uint32_t ret = word(chain + 4u);
        const uint32_t tag = word(model + 0x1Cu);
        if (g_palNativePreview && !palComparisonSpan(tag, 0x10u))
            return;
        const uint32_t batchTag = word(tag), batch = word(tag + 4u), bytes = (batchTag & 0xFFFFu) * 16u;
        if (g_palNativePreview && (((batchTag >> 28) & 7u) != 3u || !bytes || !palComparisonSpan(batch, bytes)))
            return;
        static VuPalette palette;
        float m[16];
        if (skinnedShadow)
        {
            if (!readChainPalette(chain, palette))
                return;
        }
        else
        {
            if (g_palNativePreview && (!palComparisonSpan(ret, 0x60u) || ((word(ret) >> 28) & 7u) != 6u))
                return;
            if ((word(ret) & 0xFFFFu) != 5u) // one matrix: rigid
                return;
            for (int i = 0; i < 16; ++i)
                m[i] = real(ret + 16u + i * 4u);
        }
        const float d[3] = {real(chain + 16u + 12u), real(chain + 32u + 12u), real(chain + 48u + 12u)};
        static std::vector<Strip> strips;
        strips.clear();
        readBatches(batch, bytes, strips);
        const auto toCamera = [&](const BatchVertex &v)
        {
            const __m128 x = _mm_set1_ps(v.x), y = _mm_set1_ps(v.y), z = _mm_set1_ps(v.z);
            if (!skinnedShadow)
                return bonePoint(m, x, y, z);
            __m128 out = _mm_setzero_ps();
            const uint32_t n = std::min(v.skin[3] & 0xFFFFu, 3u);
            for (uint32_t k = 0; k <= n; ++k)
            {
                float packed;
                std::memcpy(&packed, &v.skin[k], 4);
                const float index = std::trunc(packed);
                const float *b = &palette[(static_cast<uint32_t>(static_cast<int32_t>(index)) * 4u % 1024u) * 4u];
                out = _mm_add_ps(out, _mm_mul_ps(_mm_set1_ps(packed - index), bonePoint(b, x, y, z)));
            }
            return out;
        };
        // Every strip vertex once: where it is, and the two ends of its
        // extrusion edge, cut at z = 0.1 as microcode 8 does, so the far cap
        // stays in front of the camera; a triangle with an edge wholly behind
        // it is dropped. The volume's triangles are indices over those ends:
        // 2 vertices for a strip vertex instead of 24 for a triangle.
        struct Edge
        {
            float at[4];
            uint32_t point;
            bool behind;
        };
        static std::vector<Edge> edges;
        static sotc::ShadowWalls walls;
        size_t stripVertices = 0, triangles = 0;
        for (const Strip &strip : strips)
            if (strip.size() > 2u)
            {
                stripVertices += strip.size();
                triangles += strip.size() - 2u;
            }
        if (!triangles)
            return;
        native_renderer::Vertex *const out = native_renderer::frameMesh(static_cast<uint32_t>(stripVertices * 2u));
        uint32_t base = 0;
        uint32_t *const indices = out ? native_renderer::frameMeshIndices(static_cast<uint32_t>(triangles * 24u), base) : nullptr;
        if (!indices)
        {
            native_renderer::cancelFrameMesh();
            return; // no room: this frame goes without it
        }
        uint32_t written = 0, indexCount = 0;
        const auto put = [&](uint32_t p, uint32_t q, uint32_t r)
        {
            indices[indexCount++] = p;
            indices[indexCount++] = q;
            indices[indexCount++] = r;
        };
        walls.begin(stripVertices, triangles);
        for (const Strip &strip : strips)
        {
            if (strip.size() < 3u)
                continue;
            if (edges.size() < strip.size())
                edges.resize(strip.size());
            const uint32_t first = base + written;
            for (size_t i = 0; i < strip.size(); ++i)
            {
                Edge &e = edges[i];
                _mm_storeu_ps(e.at, toCamera(strip[i]));
                e.point = walls.point(e.at, base + written);
                float ends[2][3]; // near, far
                for (int r = 0; r < 3; ++r)
                {
                    ends[0][r] = e.at[r];
                    ends[1][r] = e.at[r] + d[r];
                }
                const float zn = ends[0][2], zf = ends[1][2];
                e.behind = zn <= kShadowNear && zf <= kShadowNear;
                if (!e.behind && (zf < kShadowNear || zn < kShadowNear))
                {
                    float *cut = zf < kShadowNear ? ends[1] : ends[0];
                    const float *in = zf < kShadowNear ? ends[0] : ends[1];
                    const float t = (in[2] - kShadowNear) / (in[2] - cut[2]);
                    for (int r = 0; r < 3; ++r)
                        cut[r] = in[r] + (cut[r] - in[r]) * t;
                }
                for (const auto &end : ends)
                {
                    native_renderer::Vertex v{};
                    v.x = end[0];
                    v.y = end[1];
                    v.z = end[2];
                    v.r = v.g = v.b = v.a = 0x80; // the shared fragment stage drops alpha 0
                    out[written++] = v;
                }
            }
            for (uint32_t i = 2; i < strip.size(); ++i)
            {
                const float *a = edges[i - 2u].at, *b = edges[i - 1u].at, *c = edges[i].at;
                const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, w[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
                const float n[3] = {u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0]};
                const float facing = n[0] * d[0] + n[1] * d[1] + n[2] * d[2];
                if (facing == 0.0f || edges[i - 2u].behind || edges[i - 1u].behind || edges[i].behind)
                    continue; // degenerate (strip joins), edge-on or behind
                uint32_t near[3] = {first + (i - 2u) * 2u, first + (i - 1u) * 2u, first + i * 2u};
                uint32_t points[3] = {edges[i - 2u].point, edges[i - 1u].point, edges[i].point};
                if (facing > 0.0f) // the near face looks away from the extrusion
                {
                    std::swap(near[1], near[2]);
                    std::swap(points[1], points[2]);
                }
                // Closed prism, faces outwards: near, far (its vertex + 1) reversed,
                // and the sides its neighbours do not cancel, below.
                put(near[0], near[1], near[2]);
                put(near[0] + 1u, near[2] + 1u, near[1] + 1u);
                for (int k = 0; k < 3; ++k)
                    walls.add(points[k], points[(k + 1) % 3]);
            }
        }
        walls.emit([&](uint32_t from, uint32_t to)
        {
            put(from, from + 1u, to + 1u);
            put(from, to + 1u, to);
        });
        if (!indexCount)
        {
            native_renderer::cancelFrameMesh();
            return;
        }
        float projection[16];
        for (int i = 0; i < 16; ++i)
            projection[i] = real(g_cameraContext + 0x40u + i * 4u);
        const uint64_t mesh = (1ull << 59) | g_skinnedDraws++;
        native_renderer::commitFrameMesh(mesh, written, indexCount);
        native_renderer::DrawState state;
        static const bool showVolumes = std::getenv("SOTC_SHADOW_SHOW") != nullptr; // debugging: the volumes in red
        if (showVolumes)
        {
            state.debugColour = 0x0000FFu;
            state.order = 15;
            native_renderer::draw(mesh, projection, state);
            return;
        }
        state.shadowVolume = true;
        static const float amount = std::getenv("SOTC_SHADOW_AMOUNT") ? std::strtof(std::getenv("SOTC_SHADOW_AMOUNT"), nullptr) : 0.5f;
        state.shadow = amount;
        state.order = 7; // after the opaque world, before the transparent layers
        native_renderer::draw(mesh, projection, state);
    }

    void installPalShadowHook(PS2Runtime &runtime)
    {
        if (runtime.hasFunction(kPalShadowDisp))
        {
            g_shadowDisp = runtime.lookupFunction(kPalShadowDisp);
            runtime.registerFunction(kPalShadowDisp, shadowDispHook);
        }
    }

    // ---- Particles (ptclman*) ------------------------------------------------
    constexpr uint32_t kPtclEnv = 0x0109A280u, kPtclMat = 0x01099E00u, kPtclVtx = 0x01099F38u;
    PS2Runtime::RecompiledFunction g_ptclEnv = nullptr, g_ptclMat = nullptr, g_ptclVtx = nullptr;

    // The particle microcode (VU1 microcode 7) expands each particle (48
    // bytes: position + size, colour 0..1, sin/cos of its rotation) into a
    // rotated square: s = size x 0.7071, A = (k.x sin, k.y cos) s,
    // B = (-cos, k.y sin) s with k = VU23 (0x118bfe0); type 1 orients A/B by
    // the billboard axes (VU 0..2 from *0x118bff4, transposed, x k), types
    // 2/4/5 by the environment matrix (ptclmanBuildEnvPacket's); corners
    // p+B, p+A, p-A, p-B with ST (0,0) (vec.x,0) (0,vec.y) (vec.x,vec.y),
    // vec = the env packet's (VU24). Type 4 is a fan around p (a lit puff).
    // Colour x255, alpha x128 (0x80 = 1). The blend is the material
    // packet's: 1 adds, 2 subtracts, else blends.
    struct ParticleEnv
    {
        uint32_t type = 0;
        float m[16];
        float vec[2] = {1, 1};
        float k[3] = {1, 1, 1};
        float axes[3][3];
        float fade = 1.0f;
        float light[4] = {0, 0, 0, 0}, shade[4] = {0.75f, 0, 0, 0}; // VU 26 / 27 (type 4's lighting)
    } g_ptclEnvState;
    uint32_t g_ptclBlend = 0;
    uint8_t g_ptclClamp = 0;

    void ptclMatHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_ptclBlend = GPR_U32(ctx, 4);
        // ptclmanBuildMatPacket writes CLAMP_1 at packet +0x30: WMS is
        // CLAMP for f12 <= 1, WMT for f13 <= 1, otherwise REPEAT. Capture
        // the arguments before the original call can overwrite its registers.
        g_ptclClamp = (FPU_C_OLE_S(ctx->f[12], 1.0f) ? 1u : 0u) |
                      (FPU_C_OLE_S(ctx->f[13], 1.0f) ? 2u : 0u);
        g_ptclMat(rdram, ctx, runtime);
    }

    void ptclEnvHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        syncFrame(rdram);
        ParticleEnv &e = g_ptclEnvState;
        const uint32_t vec = GPR_U32(ctx, 4), mat = GPR_U32(ctx, 6);
        e.type = GPR_U32(ctx, 5);
        e.fade = ctx->f[12];
        for (int i = 0; i < 16; ++i)
            e.m[i] = real(mat + i * 4u);
        e.vec[0] = real(vec);
        e.vec[1] = real(vec + 4u);
        const uint32_t lightAt = GPR_U32(ctx, 7), shadeAt = GPR_U32(ctx, 8);
        for (int i = 0; i < 4; ++i)
        {
            if (lightAt)
                e.light[i] = real(lightAt + i * 4u);
            if (shadeAt)
                e.shade[i] = real(shadeAt + i * 4u);
        }
        for (int i = 0; i < 3; ++i)
            e.k[i] = real(0x118BFE0u + i * 4u);
        const uint32_t consts = word(0x118BFF4u);
        // vf9..11: row i of the constants' first three qwords, transposed, times k.
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                e.axes[c][r] = consts ? e.k[c] * real(consts + r * 16u + c * 4u) : 0.0f;
        g_ptclEnv(rdram, ctx, runtime);
    }

    void ptclVtxHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        syncFrame(rdram);
        const uint32_t a = GPR_U32(ctx, 4), count = GPR_U32(ctx, 5);
        const uint32_t header = g_requested, layer = currentLayer(18u);
        const uint32_t caller = GPR_U32(ctx, 31);
        // dischargeMain submits two type-2 sprites here. Preserve its inputs
        // before the guest builder overwrites caller-saved registers.
        if (caller == 0x01385528u && count && count <= 4096u && effectDiagnosticEvent(caller))
        {
            const ParticleEnv &env = g_ptclEnvState;
            for (uint32_t i = 0; i < std::min(count, 2u); ++i)
            {
                const uint32_t q = a + i * 48u;
                std::fprintf(stderr, "[effect-discharge] frame %llu ra %08x layer %u header %08x type %u blend %u count %u i %u p %g %g %g size %g rgba %g %g %g %g q2 %g %g %g %g vec %g %g k %g %g %g matrix %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g\n",
                             static_cast<unsigned long long>(g_frame), caller, layer, header, env.type, g_ptclBlend, count, i,
                             real(q), real(q + 4u), real(q + 8u), real(q + 12u), real(q + 16u), real(q + 20u), real(q + 24u), real(q + 28u),
                             real(q + 32u), real(q + 36u), real(q + 40u), real(q + 44u), env.vec[0], env.vec[1], env.k[0], env.k[1], env.k[2],
                             env.m[0], env.m[1], env.m[2], env.m[3], env.m[4], env.m[5], env.m[6], env.m[7],
                             env.m[8], env.m[9], env.m[10], env.m[11], env.m[12], env.m[13], env.m[14], env.m[15]);
            }
        }
        g_ptclVtx(rdram, ctx, runtime);
        HookTimer hookTimer;
        const bool off = !native_renderer::tuning().particles;
        const ParticleEnv &e = g_ptclEnvState;
        if (off || !g_cameraContext || count == 0u || count > 4096u || (!(e.type >= 1u && e.type <= 5u) && e.type != 7u))
            return;
        // Written straight into the frame's vertex buffer (at most 12 a particle).
        native_renderer::Vertex *room = native_renderer::tuning().fastHooks ? native_renderer::frameMesh(count * 12u) : nullptr;
        uint32_t written = 0;
        static std::vector<native_renderer::Vertex> tris;
        tris.clear();
        const auto put = [&](const auto &...corners)
        {
            if (room)
                ((room[written++] = corners), ...);
            else
                (tris.push_back(corners), ...);
        };
        auto mul3 = [&](const float *dir, float x, float y, float out[3])
        {
            for (int r = 0; r < 3; ++r)
                out[r] = dir == nullptr ? 0.0f : 0.0f;
            if (e.type == 1u)
                for (int r = 0; r < 3; ++r)
                    out[r] = e.axes[0][r] * x + e.axes[1][r] * y;
            else
                for (int r = 0; r < 3; ++r)
                    out[r] = e.m[r] * x + e.m[4 + r] * y + ((e.type == 2u || e.type == 4u || e.type == 7u) ? e.m[12 + r] : 0.0f); // types 2, 4, 7 add the matrix's translation row (5 is a streak)
        };
        // Type 3 (streaks) side vectors: (p - eye) x (p1 - p2), half the width
        // long; the eye is VU 16, the 17th qword of the constants at *0x118bff4.
        const uint32_t consts = word(0x118BFF4u) & 0x0FFFFFFFu;
        const float eye[3] = {consts ? real(consts + 0x100u) : 0.0f, consts ? real(consts + 0x104u) : 0.0f, consts ? real(consts + 0x108u) : 0.0f};
        auto side = [&](const float *p, const float *d, float half, float out[3])
        {
            const float r[3] = {p[0] - eye[0], p[1] - eye[1], p[2] - eye[2]};
            out[0] = r[1] * d[2] - r[2] * d[1];
            out[1] = r[2] * d[0] - r[0] * d[2];
            out[2] = r[0] * d[1] - r[1] * d[0];
            const float len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
            const float k = len > 0.0f ? half / len : 0.0f;
            for (int i = 0; i < 3; ++i)
                out[i] *= k;
        };
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint32_t q = a + i * 48u;
            const float p[3] = {real(q), real(q + 4u), real(q + 8u)};
            const float sz = real(q + 12u) * 0.70710677f;
            const float sn = real(q + 32u), cs = real(q + 36u);
            float A[3], B[3];
            mul3(A, e.k[0] * sn * sz, e.k[1] * cs * sz, A);
            mul3(B, -cs * sz, e.k[1] * sn * sz, B);
            native_renderer::Vertex v{};
            v.nz = 1.0f;
            // (uint8_t)clamp(x, 0, 255) without float compares (each a VFP
            // compare + flags transfer on the Vita): truncated to an int (NaN
            // gives 0 either way), then clamped as an int; the same bytes.
            const float cr = real(q + 16u) * 255.0f, cg = real(q + 20u) * 255.0f, cb = real(q + 24u) * 255.0f;
            auto byteOf = [](float x)
            {
#if defined(__arm__) && defined(__ARM_NEON)
                const int32_t i = vget_lane_s32(vcvt_s32_f32(vdup_n_f32(x)), 0); // saturating, NaN -> 0
#else
                const int32_t i = std::isnan(x) ? 0 : (x >= 2147483520.0f ? 255 : (x <= -2147483520.0f ? 0 : static_cast<int32_t>(x)));
#endif
                return static_cast<uint8_t>(i < 0 ? 0 : (i > 255 ? 255 : i));
            };
            const uint8_t ca = byteOf(real(q + 28u) * 128.0f);
            auto col = [&](native_renderer::Vertex &o, float scale)
            {
                o.r = byteOf(cr * scale);
                o.g = byteOf(cg * scale);
                o.b = byteOf(cb * scale);
                o.a = ca;
            };
            col(v, 1.0f); // every corner's colour (the lit ones set their own)
            auto at = [&](const float *o, float sign, float u, float vv)
            {
                native_renderer::Vertex c = v;
                c.x = p[0] + sign * o[0];
                c.y = p[1] + sign * o[1];
                c.z = p[2] + sign * o[2];
                c.u = u;
                c.v = vv;
                                return c;
            };
            if (e.type == 3u || e.type == 5u)
            {
                // A streak from p (q0, width in w) to p2 (q2): corners p +- a, p2 +- b.
                // Type 5 (microcode 7 at 0xba8) is the same streak drawn as type
                // 4's lit fan (routine 0xe48) around the corners' mean.
                const float p2[3] = {real(q + 32u), real(q + 36u), real(q + 40u)};
                const float d[3] = {p[0] - p2[0], p[1] - p2[1], p[2] - p2[2]};
                const float half = real(q + 12u) * 0.5f;
                float sa[3], sb[3];
                side(p, d, half, sa);
                side(p2, d, half, sb);
                auto corner = [&](const float *base, const float *o, float sign, float u, float vv)
                {
                    native_renderer::Vertex c = v;
                    c.x = base[0] + sign * o[0];
                    c.y = base[1] + sign * o[1];
                    c.z = base[2] + sign * o[2];
                    c.u = u;
                    c.v = vv;
                                        return c;
                };
                native_renderer::Vertex c16 = corner(p, sa, 1, 0, 0), c17 = corner(p, sa, -1, e.vec[0], 0), c18 = corner(p2, sb, 1, 0, e.vec[1]),
                                        c19 = corner(p2, sb, -1, e.vec[0], e.vec[1]);
                if (e.type == 3u)
                {
                    put(c16, c17, c18, c17, c19, c18);
                    continue;
                }
                native_renderer::Vertex c = v;
                c.x = (c16.x + c17.x + c18.x + c19.x) * 0.25f;
                c.y = (c16.y + c17.y + c18.y + c19.y) * 0.25f;
                c.z = (c16.z + c17.z + c18.z + c19.z) * 0.25f;
                c.u = e.vec[0] * 0.5f;
                c.v = e.vec[1] * 0.5f;
                auto shade = [&](native_renderer::Vertex &o, const float *n)
                {
                    const float dd = n[0] * e.light[0] + n[1] * e.light[1] + e.shade[3] * n[2] * e.light[2] + e.shade[3];
                    float t = std::min(dd * 0.5f, 1.0f);
                    t *= t;
                    col(o, t * e.shade[1] + e.shade[0]);
                };
                shade(c, e.axes[2]);
                for (native_renderer::Vertex *o : {&c16, &c17, &c18, &c19})
                {
                    float n[3] = {c.x - o->x, c.y - o->y, c.z - o->z};
                    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    for (int k = 0; k < 3; ++k)
                        n[k] = len > 0.0f ? n[k] / len : 0.0f;
                    shade(*o, n);
                }
                put(c, c16, c17, c, c17, c19, c, c19, c18, c, c18, c16);
                continue;
            }
            // Type 7: each particle's own texture cell offset (q2 z / w).
            const float u0 = e.type == 7u ? real(q + 40u) : 0.0f, v0 = e.type == 7u ? real(q + 44u) : 0.0f;
            const native_renderer::Vertex v16 = at(B, 1, u0, v0), v17 = at(A, 1, u0 + e.vec[0], v0), v18 = at(A, -1, u0, v0 + e.vec[1]),
                                          v19 = at(B, -1, u0 + e.vec[0], v0 + e.vec[1]);
            if (e.type == 4u)
            {
                // A lit fan (routine 0xe48): the centre's normal is the camera's
                // third axis, a corner's the way to the centre; with L = VU 26
                // and k = VU 27: s = min((n.x L.x + n.y L.y + k.w n.z L.z + k.w) / 2,
                // 1)^2, the colour times s k.y + k.x.
                auto lit = [&](native_renderer::Vertex &o, const float *n)
                {
                    const float d = n[0] * e.light[0] + n[1] * e.light[1] + e.shade[3] * n[2] * e.light[2] + e.shade[3];
                    float t = std::min(d * 0.5f, 1.0f);
                    t *= t;
                    col(o, t * e.shade[1] + e.shade[0]);
                };
                auto towardCentre = [&](const native_renderer::Vertex &o, float n[3])
                {
                    n[0] = p[0] - o.x;
                    n[1] = p[1] - o.y;
                    n[2] = p[2] - o.z;
                    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    for (int k = 0; k < 3; ++k)
                        n[k] = len > 0.0f ? n[k] / len : 0.0f;
                };
                native_renderer::Vertex c = v, f16 = v16, f17 = v17, f18 = v18, f19 = v19;
                c.x = p[0];
                c.y = p[1];
                c.z = p[2];
                c.u = e.vec[0] * 0.5f;
                c.v = e.vec[1] * 0.5f;
                lit(c, e.axes[2]);
                float n[3];
                for (native_renderer::Vertex *o : {&f16, &f17, &f18, &f19})
                {
                    towardCentre(*o, n);
                    lit(*o, n);
                }
                put(c, f16, f17, c, f17, f19, c, f19, f18, c, f18, f16);
            }
            else
                put(v16, v17, v18, v17, v19, v18);
        }
        if (room ? written == 0u : tris.empty())
        {
            if (room)
                native_renderer::cancelFrameMesh();
            return;
        }
        float camera[16];
        for (int i = 0; i < 16; ++i)
            camera[i] = real(g_cameraContext + 0x5A0u + i * 4u);
        const uint64_t mesh = (1ull << 58) | g_skinnedDraws++;
        if (room)
            native_renderer::commitFrameMesh(mesh, written);
        else
            native_renderer::uploadMesh(mesh, tris.data(), static_cast<uint32_t>(tris.size()), true);
        native_renderer::DrawState state;
        state.texture = texture(header);
        state.blend = g_ptclBlend == 1u ? native_renderer::Blend::Additive : (g_ptclBlend == 2u ? native_renderer::Blend::Subtract : native_renderer::Blend::Normal);
        state.clamp = g_ptclClamp;
        // The material's TEST_1 is 0x51011: ATST NEVER, AFAIL FB_ONLY,
        // with ZTE GEQUAL. Colour is drawn and depth is tested, but no
        // particle writes Z, including normal and subtractive materials.
        state.noDepthWrite = true;
        state.order = layer;
        state.fogged = false;
        native_renderer::draw(mesh, camera, state);
        ++g_frameDraws;
    }

    // ---- screenBlur (0x108a780) -------------------------------------------
    constexpr uint32_t kScreenBlur = 0x0108A780u;
    PS2Runtime::RecompiledFunction g_screenBlur = nullptr;
    void screenBlurHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        syncFrame(rdram);
        static int n = 0;
        if (std::getenv("SOTC_NATIVE_LOG") && n++ < 30)
            std::fprintf(stderr, "[sblur] frame %llu angle %g scale %g layer %u w %d a1 %d steps %d a3 %d t0 %d\n", (unsigned long long)g_frame, ctx->f[12], ctx->f[13],
                         GPR_U32(ctx, 4), static_cast<int32_t>(GPR_U32(ctx, 5)), static_cast<int32_t>(GPR_U32(ctx, 6)), static_cast<int32_t>(GPR_U32(ctx, 7)),
                         static_cast<int32_t>(GPR_U32(ctx, 8)), static_cast<int32_t>(GPR_U32(ctx, 9)));
        native_renderer::ScreenBlur b;
        b.angle = ctx->f[12];
        b.scale = ctx->f[13];
        b.order = GPR_U32(ctx, 4);
        b.steps = static_cast<int32_t>(GPR_U32(ctx, 7));
        // Draw pixels, as in the PAL hook (512 x 416 in progressive scan).
        b.dx = static_cast<float>(static_cast<int32_t>(GPR_U32(ctx, 8))) * (512.0f / static_cast<float>(g_viewport.drawWidth));
        b.dy = static_cast<float>(static_cast<int32_t>(GPR_U32(ctx, 9))) * (448.0f / static_cast<float>(g_viewport.drawHeight));
        if (native_renderer::tuning().screenBlur && b.steps > 0 && b.steps < 64)
            native_renderer::addScreenBlur(b);
        g_screenBlur(rdram, ctx, runtime);
    }

    PS2Runtime::RecompiledFunction g_palScreenBlur = nullptr;
    void palScreenBlurHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        syncFrame(rdram, runtime);
        native_renderer::ScreenBlur b;
        b.angle = ctx->f[12];
        b.scale = ctx->f[13];
        b.order = GPR_U32(ctx, 4);
        b.steps = static_cast<int32_t>(GPR_U32(ctx, 7));
        const auto dx = static_cast<int32_t>(GPR_U32(ctx, 8));
        const auto dy = static_cast<int32_t>(GPR_U32(ctx, 9));
        // The guest shifts in draw pixels. The native blur expects 512 x 448 units.
        b.dx = static_cast<float>(dx) * (512.0f / static_cast<float>(g_viewport.drawWidth));
        b.dy = static_cast<float>(dy) * (448.0f / static_cast<float>(g_viewport.drawHeight));
        // The renderers ignore turns below the guest's minimum angle.
        constexpr float minAngle = 0.01570796f;
        const bool identity = b.scale == 1.0f && b.dx == 0.0f && b.dy == 0.0f && std::fabs(b.angle) < minAngle;
        const bool validSteps = b.steps > 0 && b.steps < 64;
        static const bool log = std::getenv("SOTC_NATIVE_LOG") != nullptr;
        if (log)
        {
            static int idle = 24, moving = 12;
            int &budget = validSteps && !identity ? moving : idle;
            if (budget > 0)
            {
                --budget;
                std::fprintf(stderr, "[sblur] frame %llu angle %g scale %g layer %u w %d a1 %d steps %d a3 %d t0 %d caller %08x\n",
                             static_cast<unsigned long long>(g_frame), b.angle, b.scale, b.order,
                             static_cast<int32_t>(GPR_U32(ctx, 5)), static_cast<int32_t>(GPR_U32(ctx, 6)),
                             b.steps, dx, dy, GPR_U32(ctx, 31));
            }
        }
        if (native_renderer::tuning().screenBlur && validSteps && !identity)
            native_renderer::addScreenBlur(b);
        g_palScreenBlur(rdram, ctx, runtime);
    }

    void installPalScreenBlurHook(PS2Runtime &runtime)
    {
        if (runtime.hasFunction(kPalScreenBlur))
        {
            g_palScreenBlur = runtime.lookupFunction(kPalScreenBlur);
            runtime.registerFunction(kPalScreenBlur, palScreenBlurHook);
        }
    }

    // A 4 x 4 inverse (column-major); false when singular.
    bool invert4(const float *m, float *out)
    {
        float inv[16];
        inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
        inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
        inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
        inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
        inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
        inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
        inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
        inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
        inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
        inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
        inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
        inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
        inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
        inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
        inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
        inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
        const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
        if (det == 0.0f || !std::isfinite(det))
            return false;
        for (int i = 0; i < 16; ++i)
            out[i] = inv[i] / det;
        return true;
    }

    // modelDisp (0x1097118) without its display list: what it leaves in RAM
    // for the rest of the game, the VIF packets it links for VU1 (CALL tags
    // into each layer's chain: the instance's header, the microcode, every
    // packet of the LOD, the texture requests) left out. Nothing reads those
    // any more with the native renderer drawing, and walking them was most of
    // the VIF1 chain (Vif1Walker) besides modelDisp's own time. Kept:
    //   the parts' camera test results (LOD table node +0x2c),
    //   the instance packet's opacity (+0xdc) and +0xd0,
    //   setShadowEffect (0x1186294) for a drawn part with bit 24,
    //   the last surface per layer (*0x118bfc8, modelSetSurface reads it too).
    // Left out with the lists: texTransRequest (VRAM uploads for the GS that
    // draws nothing; native textures come from RAM) and iosDlLockObj (holds a
    // deletion until the frame's DMA is done; no DMA reads the model now).
    // SOTC_PS2_LISTS=1 / Debug "PS2 model lists": the recompiled modelDisp.
    // VU0 macro arithmetic as the recompiled code does it (PS2_VMUL /
    // PS2_VADD: operands and result with denormals flushed and infinities
    // clamped, a multiply and an add rounded apart) and its CLIP judgement.
    float vuNorm(float v)
    {
        uint32_t b;
        std::memcpy(&b, &v, 4);
        const uint32_t e = b & 0x7F800000u;
        if (e == 0u)
            b &= 0x80000000u;
        else if (e == 0x7F800000u)
            b = (b & 0x80000000u) | 0x7F7FFFFFu;
        std::memcpy(&v, &b, 4);
        return v;
    }
    // vmulax / vmadday / vmaddaz / vmaddw: m (4 columns) x (x, y, z, w),
    // every operand already through vuNorm (each product and sum is again).
    void vuTransform(const float m[16], float x, float y, float z, float w, float out[4])
    {
        for (int r = 0; r < 4; ++r)
        {
            const float a = vuNorm(vuNorm(m[r] * x) + vuNorm(m[4 + r] * y));
            const float b = vuNorm(a + vuNorm(m[8 + r] * z));
            out[r] = vuNorm(b + vuNorm(m[12 + r] * w));
        }
    }
    // ps2VuClipFlags(v, v): +x 0, -x 1, +y 2, -y 3, +z 4, -z 5 against |w|.
    uint32_t vuClipFlags(const float v[4])
    {
        uint32_t wBits;
        std::memcpy(&wBits, &v[3], 4);
        const int32_t limit = (wBits & 0x7F800000u) != 0u ? static_cast<int32_t>(wBits & 0x7FFFFFFFu) : 0x007FFFFF;
        uint32_t flags = 0u;
        for (int c = 0; c < 3; ++c)
        {
            uint32_t bits;
            std::memcpy(&bits, &v[c], 4);
            if (static_cast<int32_t>(bits) > limit)
                flags |= 1u << (2 * c);
            if (static_cast<int32_t>(bits ^ 0x80000000u) > limit)
                flags |= 2u << (2 * c);
        }
        return flags;
    }

    // vuClipFlags (bits as ordered integers against |w|) for four vectors at
    // once, one per lane of the result: no move to the ARM registers per vector.
    inline __m128i vuClipFlags4x(__m128 a, __m128 b, __m128 c, __m128 d)
    {
        _MM_TRANSPOSE4_PS(a, b, c, d); // a: the x of each, b: y, c: z, d: w
        const __m128i w = _mm_castps_si128(d);
        const __m128i expZero = _mm_cmpeq_epi32(_mm_and_si128(w, _mm_set1_epi32(0x7F800000)), _mm_setzero_si128());
        const __m128i lim = _mm_or_si128(_mm_andnot_si128(expZero, _mm_and_si128(w, _mm_set1_epi32(0x7FFFFFFF))),
                                         _mm_and_si128(expZero, _mm_set1_epi32(0x007FFFFF)));
        const __m128i sign = _mm_set1_epi32(static_cast<int>(0x80000000u));
        const auto lanes = [&](__m128 v, int plusBit)
        {
            const __m128i bits = _mm_castps_si128(v);
            return _mm_or_si128(_mm_and_si128(_mm_cmpgt_epi32(bits, lim), _mm_set1_epi32(1 << plusBit)),
                                _mm_and_si128(_mm_cmpgt_epi32(_mm_xor_si128(bits, sign), lim), _mm_set1_epi32(2 << plusBit)));
        };
        return _mm_or_si128(_mm_or_si128(lanes(a, 0), lanes(b, 2)), lanes(c, 4));
    }

    void modelDispState(R5900Context *ctx, uint32_t instance, const float model[16])
    {
        const uint32_t header = word(word(instance) + 0x20u);
        uint64_t lodWord;
        std::memcpy(&lodWord, g_ram + ((instance + 0x250u) & 0x1FFFFF8u), 8);
        // dsll 21, dsra32 29: bits 40-42, signed.
        uint32_t lod = static_cast<uint32_t>(static_cast<int64_t>(lodWord << 21) >> 61);
        const uint32_t flags18 = word(header + 0x18u) & 1u;
        const bool partCulled = flags18 == 0u && word(header + 0x54u) != 1u;
        if (word(header + 0x1Cu) <= lod && flags18 != 0u)
            lod = word(header + 0x1Cu) - 1u;
        const uint32_t table = word(header + 0x30u + lod * 4u);
        if (partCulled)
        {
            if (table == 0u)
                return;
            // camera context +0x5a0 x the model matrix, on VU0.
            float camera[16], clip[16];
            for (int i = 0; i < 16; ++i)
                camera[i] = vuNorm(real(g_cameraContext + 0x5A0u + i * 4u));
            for (int c = 0; c < 4; ++c)
                vuTransform(camera, vuNorm(model[c * 4]), vuNorm(model[c * 4 + 1]), vuNorm(model[c * 4 + 2]), vuNorm(model[c * 4 + 3]), clip + c * 4);
            // modelDisp / manager_sub_01099A08: the box's eight corners in this
            // order through vclipw, the CLIP register (24 bits, the last four
            // judgements) read after each: all of them sharing a plane -> 1
            // (out), the register 0 at every read (this box's corners and the
            // three judgements before them all inside) -> 2, else 0 (partly).
            uint32_t clipRegister = ctx->vu0_clip_flags & 0xFFFFFFu;
            // vuTransform four rows at a time (the same products and sums,
            // each through the same clamp: ps2VuNormalize is vuNorm by lane),
            // the products by each corner's x, y and z made once for the box.
            const __m128 col0 = _mm_loadu_ps(clip), col1 = _mm_loadu_ps(clip + 4), col2 = _mm_loadu_ps(clip + 8), col3 = _mm_loadu_ps(clip + 12);
            const __m128 byW = ps2VuNormalize(_mm_mul_ps(col3, _mm_set1_ps(1.0f)));
            const auto test = [&](uint32_t node) -> uint32_t
            {
                static constexpr uint8_t kCorners[8] = {0, 6, 5, 3, 4, 2, 1, 7}; // bit 0 x, 1 y, 2 z: max
                // the node's min (x, y, z at +0) and max (+0x10), clamped
                const __m128 lo = ps2VuNormalize(_mm_loadu_ps(reinterpret_cast<const float *>(g_ram + (node & 0x1FFFFFCu)))),
                             hi = ps2VuNormalize(_mm_loadu_ps(reinterpret_cast<const float *>(g_ram + ((node + 0x10u) & 0x1FFFFFCu))));
                const __m128 byX[2] = {ps2VuNormalize(_mm_mul_ps(col0, _mm_shuffle_ps(lo, lo, 0x00))), ps2VuNormalize(_mm_mul_ps(col0, _mm_shuffle_ps(hi, hi, 0x00)))};
                const __m128 byY[2] = {ps2VuNormalize(_mm_mul_ps(col1, _mm_shuffle_ps(lo, lo, 0x55))), ps2VuNormalize(_mm_mul_ps(col1, _mm_shuffle_ps(hi, hi, 0x55)))};
                const __m128 byZ[2] = {ps2VuNormalize(_mm_mul_ps(col2, _mm_shuffle_ps(lo, lo, 0xAA))), ps2VuNormalize(_mm_mul_ps(col2, _mm_shuffle_ps(hi, hi, 0xAA)))};
                __m128 v[8];
                for (int k = 0; k < 8; ++k)
                {
                    const uint8_t corner = kCorners[k];
                    v[k] = ps2VuNormalize(_mm_add_ps(byX[corner & 1], byY[(corner >> 1) & 1]));
                    v[k] = ps2VuNormalize(_mm_add_ps(v[k], byZ[(corner >> 2) & 1]));
                    v[k] = ps2VuNormalize(_mm_add_ps(v[k], byW));
                }
                // The corners' judgements f[3..10], after the register's last
                // three (f[0..2]); the register after corner k holds f[k..k+3]
                // (6 bits each, f[k+3] lowest). all = 0x3f AND the eight
                // registers (their low 6 bits: the corners' own), any = the OR
                // of the registers (every f).
                alignas(16) uint32_t f[11];
                f[0] = (clipRegister >> 12) & 0x3Fu;
                f[1] = (clipRegister >> 6) & 0x3Fu;
                f[2] = clipRegister & 0x3Fu;
                _mm_storeu_si128(reinterpret_cast<__m128i *>(f + 3), vuClipFlags4x(v[0], v[1], v[2], v[3]));
                _mm_storeu_si128(reinterpret_cast<__m128i *>(f + 7), vuClipFlags4x(v[4], v[5], v[6], v[7]));
                const uint32_t all = f[3] & f[4] & f[5] & f[6] & f[7] & f[8] & f[9] & f[10];
                const uint32_t any = f[0] | f[1] | f[2] | f[3] | f[4] | f[5] | f[6] | f[7] | f[8] | f[9] | f[10];
                clipRegister = f[10] | (f[9] << 6) | (f[8] << 12) | (f[7] << 18);
                return all ? 1u : (any ? 0u : 2u);
            };
            struct ClipBack // the register as modelDisp leaves it
            {
                R5900Context *ctx;
                uint32_t &value;
                ~ClipBack() { ctx->vu0_clip_flags = value; }
            } clipBack{ctx, clipRegister};
            const auto put = [](uint32_t addr, uint32_t value) { std::memcpy(const_cast<uint8_t *>(g_ram) + (addr & 0x1FFFFFCu), &value, 4); };
            // manager_sub_01099A08: a node takes its parent's result unless
            // that is 0 (partly inside), then it is tested; written at +0x2c.
            const auto visit = [&](auto &&self, uint32_t node, uint32_t inherited, int depth) -> void
            {
                if (depth > 64)
                    return;
                const uint32_t state = inherited ? inherited : test(node);
                put(node + 0x2Cu, state);
                for (uint32_t link : {0x20u, 0x24u})
                    if (word(node + link) != 0xFFFFFFFFu)
                        self(self, table + word(node + link) * 0x30u, state, depth + 1);
            };
            const uint32_t root = test(table);
            put(table + 0x2Cu, root);
            if (root == 1u)
                return;
            for (uint32_t link : {0x20u, 0x24u})
                if (word(table + link) != 0xFFFFFFFFu)
                    visit(visit, table + word(table + link) * 0x30u, root, 1);
        }
        const auto put = [](uint32_t addr, uint32_t value) { std::memcpy(const_cast<uint8_t *>(g_ram) + (addr & 0x1FFFFFCu), &value, 4); };
        uint64_t drawFlags;
        std::memcpy(&drawFlags, g_ram + ((instance + 0x260u) & 0x1FFFFF8u), 8);
        if ((drawFlags & 4u) == 0u)
        {
            float opacity = 1.0f - real(instance + 0x244u);
            if (word(header + 0xCu) != 0u)
                opacity *= 1.0f - real(instance + 0x248u);
            const uint32_t packet = word(instance + 0xCu);
            uint32_t bits;
            std::memcpy(&bits, &opacity, 4);
            if (flags18 == 0u)
            {
                if (!(1.0f <= opacity))
                    put(packet + 0xDCu, bits);
            }
            else
            {
                if (real(packet + 0xD0u) != real(instance + 0x24Cu))
                    put(packet + 0xD0u, word(instance + 0x24Cu));
                if (opacity < 1.0f)
                    put(packet + 0xDCu, bits);
            }
        }
        const bool fading = 0.0f < real(instance + 0x244u);
        const uint32_t boss = word(0x1186290u), cache = word(0x118BFC8u);
        for (uint32_t pk = word(header + 0x60u); word(pk) != 0u; pk += 32u)
        {
            if (word(pk + 4u) != lod)
                continue;
            const uint32_t s = word(pk + 8u) * 0x120u + word(header + 0x50u);
            uint64_t flags;
            std::memcpy(&flags, g_ram + ((s + 0x18u) & 0x1FFFFF8u), 8);
            if ((flags >> 29) & 1u)
                continue;
            if (partCulled && word(pk + 12u) != 0xFFFFFFFFu)
            {
                const uint32_t state = word(table + word(pk + 12u) * 0x30u + 0x2Cu);
                if (state != 0u && state != 2u)
                    continue;
            }
            if ((flags >> 17) & 1u)
                continue; // the boss effect's surfaces: no cached surface
            if ((flags >> 24) & 1u)
            {
                put(0x1186294u, 1u); // setShadowEffect
                if (!(boss & 2u))
                    continue;
            }
            if (((flags >> 26) & 1u) && word(0x1186328u) != 0u)
                continue;
            put(cache + surfaceLayer(header, s, fading) * 4u, s);
        }
    }

    // SOTC_MODELDISP_CHECK=1 (debugging): modelDispState against the
    // recompiled modelDisp on the same input, on what it leaves behind: the
    // values modelDispState writes are taken, put back, then modelDisp runs
    // to its return and its values are compared (a log line per mismatch).
    void modelDispCheck(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t instance, const float model[16])
    {
        static uint64_t checks = 0, mismatches = 0;
        std::vector<uint32_t> at;
        const uint32_t header = word(word(instance) + 0x20u);
        for (uint32_t i = 0; i < 32u; ++i)
            at.push_back(word(0x118BFC8u) + i * 4u);
        at.push_back(0x1186294u);
        at.push_back(word(instance + 0xCu) + 0xD0u);
        at.push_back(word(instance + 0xCu) + 0xDCu);
        for (uint32_t lod = 0; lod < 4u; ++lod)
        {
            const uint32_t table = word(header + 0x30u + lod * 4u);
            if (!table || (word(header + 0x18u) & 1u) || word(header + 0x54u) == 1u)
                continue;
            std::vector<uint32_t> todo{0u};
            std::set<uint32_t> seen;
            while (!todo.empty() && seen.size() < 4096u)
            {
                const uint32_t node = todo.back();
                todo.pop_back();
                if (!seen.insert(node).second)
                    continue;
                at.push_back(table + node * 0x30u + 0x2Cu);
                for (uint32_t link : {0x20u, 0x24u})
                    if (word(table + node * 0x30u + link) != 0xFFFFFFFFu)
                        todo.push_back(word(table + node * 0x30u + link));
            }
        }
        std::vector<uint32_t> before(at.size()), mine(at.size());
        for (size_t i = 0; i < at.size(); ++i)
            before[i] = word(at[i]);
        const uint32_t clipBefore = ctx->vu0_clip_flags;
        modelDispState(ctx, instance, model);
        const uint32_t clipMine = ctx->vu0_clip_flags;
        ctx->vu0_clip_flags = clipBefore;
        for (size_t i = 0; i < at.size(); ++i)
        {
            mine[i] = word(at[i]);
            std::memcpy(rdram + (at[i] & 0x1FFFFFCu), &before[i], 4);
        }
        // modelDisp to its return (it can leave on a continuation).
        const uint32_t ra = GPR_U32(ctx, 31), sp = GPR_U32(ctx, 29);
        g_modelDisp(rdram, ctx, runtime);
        runtime->eeScheduler().leaveIfTransferred();
        while (!(ctx->pc == ra && GPR_U32(ctx, 29) == sp))
        {
            PS2Runtime::RecompiledFunction next = runtime->hasFunction(ctx->pc) ? runtime->lookupFunction(ctx->pc) : nullptr;
            if (!next)
                break;
            next(rdram, ctx, runtime);
            runtime->eeScheduler().leaveIfTransferred();
        }
        ++checks;
        if ((ctx->vu0_clip_flags & 0xFFFFFFu) != (clipMine & 0xFFFFFFu))
        {
            ++mismatches;
            if (mismatches < 200u)
                std::fprintf(stderr, "[modeldisp-check] header %08x CLIP recompiled %06x native %06x\n", header, ctx->vu0_clip_flags & 0xFFFFFFu, clipMine & 0xFFFFFFu);
        }
        for (size_t i = 0; i < at.size(); ++i)
            if (word(at[i]) != mine[i])
            {
                ++mismatches;
                if (mismatches < 200u)
                    std::fprintf(stderr, "[modeldisp-check] header %08x at %08x (#%zu) recompiled %08x native %08x before %08x\n", header, at[i], i, word(at[i]), mine[i], before[i]);
            }
        if ((checks & (checks - 1u)) == 0u || checks % 10000u == 0u)
            std::fprintf(stderr, "[modeldisp-check] %llu checks, %llu mismatched values\n", (unsigned long long)checks, (unsigned long long)mismatches);
    }

    // spriteTexFast (0x1c5548): a textured sprite of the screen effects
    // (reflection, bloom, refraction copies...) written as GS registers
    // straight into the gsReg packet, never through gsReg (the 2D hooks do
    // not see it; the native renderer makes those effects itself). Nothing
    // else is changed: left out with the PS2 lists.
    constexpr uint32_t kSpriteTexFast = 0x001C5548u;
    PS2Runtime::RecompiledFunction g_spriteTexFast = nullptr;

    void spriteTexFastHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (native_renderer::tuning().ps2Lists || !GS::skipRaster())
        {
            g_spriteTexFast(rdram, ctx, runtime);
            return;
        }
        ctx->pc = GPR_U32(ctx, 31); // jr ra
    }

    // A model packet's mesh made on the async worker (native_renderer::buildAsync)
    // from a copy of its bytes: read and triangulated there (a skinned one
    // made into its bind pose), taken up at a later frame's start. False:
    // no worker, build it here.
    bool buildPacketAsync(uint64_t id, uint32_t data, uint32_t size, bool twoPasses)
    {
        struct Job
        {
            std::vector<uint8_t> bytes;
            uint32_t base = 0;
            bool ok = false, skinned = false, lit = false;
            std::vector<native_renderer::Vertex> vertices, second;
            SkinnedPacket packet;
        };
        // A packet's bytes grow about eight times on the way to triangles.
        if (native_renderer::buildInline(static_cast<uint64_t>(size) * 8u))
            return false;
        auto job = std::make_shared<Job>();
        job->base = data & ~3u;
        const uint32_t bytes = (data - job->base) + size + 64u; // and a little after (read as the game's would be)
        try
        {
            job->bytes.resize(bytes);
        }
        catch (const std::bad_alloc &)
        {
            return false;
        }
        if ((job->base & 0x1FFFFFFu) + bytes <= 0x2000000u)
            std::memcpy(job->bytes.data(), g_ram + (job->base & 0x1FFFFFFu), bytes);
        else
            for (uint32_t i = 0; i + 4u <= bytes; i += 4u)
            {
                const uint32_t v = word(job->base + i);
                std::memcpy(&job->bytes[i], &v, 4);
            }
        std::vector<uint64_t> ids{id};
        if (twoPasses)
            ids.push_back(id ^ (1ull << 61));
        const auto work = [job, data, size, twoPasses]
        {
            try
            {
                std::vector<Strip> strips;
                readBatchesFrom(CopyMem{job->base, &job->bytes}, data, size, strips);
                job->skinned = skinned(strips);
                job->lit = lit(strips);
                if (job->skinned)
                    job->packet = makeSkinnedPacket(std::move(strips));
                else
                {
                    const auto place = [](const BatchVertex &v, native_renderer::Vertex &o)
                    {
                        o.x = v.x;
                        o.y = v.y;
                        o.z = v.z;
                        o.nx = v.nx;
                        o.ny = v.ny;
                        o.nz = v.nz;
                    };
                    triangulate(strips, place, job->vertices);
                    if (twoPasses) // two textures: the second pass's mesh, with the second coordinates
                        triangulate(strips, place, job->second, true);
                }
                job->ok = true;
            }
            catch (const std::bad_alloc &)
            {
                job->ok = false; // asked for again at its next draw
            }
            std::vector<uint8_t>().swap(job->bytes);
        };
        const auto finish = [job, id, twoPasses]
        {
            if (!job->ok)
                return;
            if (job->lit)
                g_litPackets.insert(id);
            if (job->skinned)
            {
                if (g_skinnedPackets.find(id) == g_skinnedPackets.end())
                {
                    g_skinnedPacketBytes += job->packet.bytes;
                    g_skinnedPackets.emplace(id, std::move(job->packet));
                    g_skinnedIds.insert(id);
                }
                return;
            }
            noteQuadPacket(id, job->vertices);
            native_renderer::uploadMesh(id, job->vertices.data(), static_cast<uint32_t>(job->vertices.size()));
            if (twoPasses)
                native_renderer::uploadMesh(id ^ (1ull << 61), job->second.data(), static_cast<uint32_t>(job->second.size()));
        };
        return native_renderer::buildAsync(std::move(ids), work, finish);
    }

    // modelDispHook's debugging switches, read once: a function-local static
    // costs a guard check with a memory barrier (dmb) at every use on the
    // Vita, and the packet loop used seven of them per packet.
    struct ModelDispEnv
    {
        bool logPasses = std::getenv("SOTC_NATIVE_LOG") != nullptr;
        bool logMat = std::getenv("SOTC_NATIVE_LOGMAT") != nullptr;
        bool sceneryTrace = std::getenv("SOTC_SCENERY_TRACE") != nullptr;
        uint32_t skipLayers = [] // debugging: SOTC_NATIVE_SKIPLAYERS=12,18
        {
            uint32_t mask = 0;
            if (const char *env = std::getenv("SOTC_NATIVE_SKIPLAYERS"))
                for (const char *p = env; *p;)
                {
                    mask |= 1u << (std::strtoul(p, const_cast<char **>(&p), 10) & 31u);
                    if (*p)
                        ++p;
                }
            return mask;
        }();
        int logLayer = std::getenv("SOTC_LOG_LAYER") ? std::atoi(std::getenv("SOTC_LOG_LAYER")) : -1;
        // Debugging: who drew what. SOTC_NATIVE_IDCOLOR=1 every model, =<n> > 1
        // only surfaces in layers >= n (the rest drawn as usual).
        int idFrom = std::getenv("SOTC_NATIVE_IDCOLOR") ? std::max(1, std::atoi(std::getenv("SOTC_NATIVE_IDCOLOR"))) : 0;
        float tintAlpha = std::getenv("SOTC_REFLECT_ALPHA") ? static_cast<float>(std::atof(std::getenv("SOTC_REFLECT_ALPHA"))) : 1.0f;
        float refractAlpha = std::getenv("SOTC_REFRACT_ALPHA") ? static_cast<float>(std::atof(std::getenv("SOTC_REFRACT_ALPHA"))) : 1.0f;
        bool showRefraction = std::getenv("SOTC_REFRACT_SHOW") != nullptr; // debugging: where it lands, in red
    };

    // The victory tunnel's black backdrop and the old film look over the
    // colossi in the ending are quads that face the camera and cover the 4:3
    // frame, with some margin. A wider picture shows past their left and
    // right edges, so they get back the coverage they had in 4:3.
    bool screenQuadProjection(uint64_t mesh, const float *clip, float *out)
    {
        if (g_palNativeCompare)
            return false;

        // The guest stores the ratio to 4:3, times 0.75 in progressive scan.
        const float baseRatio = word(0x011DF760u) ? 0.75f : 1.0f;
        const float scale = real(0x0118FE64u) / baseRatio;
        if (!(scale > 1.0f) || !std::isfinite(scale))
            return false;
        const auto quad = g_quadPackets.find(mesh);
        if (quad == g_quadPackets.end())
            return false;

        std::array<float, 6> x, y, w;
        for (uint32_t i = 0; i < 6u; ++i)
        {
            const float *v = &quad->second[i * 3u];
            const auto row = [&](uint32_t r)
            { return clip[r] * v[0] + clip[4u + r] * v[1] + clip[8u + r] * v[2] + clip[12u + r]; };
            w[i] = row(3u);
            if (!(w[i] > 0.0f))
                return false;
            x[i] = row(0u) / w[i];
            y[i] = row(1u) / w[i];
        }
        const auto [left, right] = std::minmax_element(x.begin(), x.end());
        const auto [bottom, top] = std::minmax_element(y.begin(), y.end());
        const auto [nearest, farthest] = std::minmax_element(w.begin(), w.end());
        if (*left * scale > -1.0f || *right * scale < 1.0f || *bottom > -1.0f || *top < 1.0f)
            return false; // it never covered the frame
        constexpr float kSlack = 0.01f;
        if (*farthest - *nearest > kSlack * *nearest)
            return false; // it is part of the scene
        for (uint32_t i = 0; i < 6u; ++i)
            if (std::min(x[i] - *left, *right - x[i]) > kSlack || std::min(y[i] - *bottom, *top - y[i]) > kSlack)
                return false;

        std::copy_n(clip, 16, out);
        for (uint32_t i = 0; i < 16; i += 4)
            out[i] *= scale;
        return true;
    }

    void modelDispHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        syncFrame(rdram, runtime);
        static const ModelDispEnv env;
        const uint32_t instance = GPR_U32(ctx, 4), matrix = GPR_U32(ctx, 5);
        if (g_palNativeCompare && (!palComparisonSpan(instance, 0x258u) || !palComparisonSpan(matrix, 64u)))
        {
            g_modelDisp(rdram, ctx, runtime);
            return;
        }
        float model[16];
        for (int i = 0; i < 16; ++i)
            model[i] = real(matrix + i * 4u);
        // The lists are built while the GS draws (the emulated picture shown).
        const bool ps2Lists = g_palNativeCompare || native_renderer::tuning().ps2Lists || !GS::skipRaster();
        static const bool checkEnabled = std::getenv("SOTC_MODELDISP_CHECK") != nullptr;
        const bool check = !g_palNativeCompare && checkEnabled;
        if (g_palNativeCompare)
            g_cameraContext = 0u; // The PAL getter must supply this model's camera.
        if (ps2Lists && !check)
            g_modelDisp(rdram, ctx, runtime); // the emulated drawing goes on as before
        else
        {
            // iosgluGetCameraContext -> get_cur_camera_context, as modelDisp asks.
            g_cameraContext = word(0x0122A8F0u + word(0x0118FE4Cu) * 4u);
            if (!check)
                ctx->pc = GPR_U32(ctx, 31); // jr ra
        }
        HookTimer hookTimer;
        if (!g_cameraContext || (g_palNativeCompare && !palComparisonSpan(g_cameraContext, 0x5E0u)))
            return;

        float camera[16], clip[16];
        for (int i = 0; i < 16; ++i)
            camera[i] = real(g_cameraContext + 0x5A0u + i * 4u);
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
            {
                float sum = 0.0f;
                for (int k = 0; k < 4; ++k)
                    sum += camera[k * 4 + r] * model[c * 4 + k];
                clip[c * 4 + r] = sum;
            }
        if (check)
            modelDispCheck(rdram, ctx, runtime, instance, model);
        else if (!ps2Lists)
            modelDispState(ctx, instance, model);

        const uint32_t modelObject = word(instance);
        if (g_palNativeCompare && !palComparisonSpan(modelObject, 0x24u))
            return;
        const uint32_t header = word(modelObject + 0x20u);
        if (g_palNativeCompare && !palComparisonSpan(header, 0x64u))
            return;
        static const uint32_t skipHeader = std::getenv("SOTC_NATIVE_SKIP") ? static_cast<uint32_t>(std::strtoul(std::getenv("SOTC_NATIVE_SKIP"), nullptr, 16)) : 0u; // debugging
        if (header == skipHeader)
            return;
        const bool fading = real(instance + 0x244u) > 0.0f; // modelDisp: param_1[0x91]
        const uint32_t packets = word(header + 0x60u), count = 0x10000u;
        const uint32_t surfaceBase = word(header + 0x50u);
        SceneryTrace *trace = env.sceneryTrace && !g_palNativeCompare && g_frame != 0 &&
                              g_frame % kSceneryTraceInterval == 0 && g_sceneryTraceLines < kSceneryTraceLimit ? &g_sceneryTrace : nullptr;
        if (trace && !trace->camera)
        {
            trace->camera = g_cameraContext;
            constexpr uint32_t camPos = 0x01465990u; // GAMECORE getCameraPosOnMap
            for (uint32_t axis = 0; axis < 3; ++axis)
            {
                trace->position[axis] = real(camPos + axis * 4u);
                trace->forward[axis] = camera[axis * 4u + 3u]; // W row
            }
        }
        const auto backdropPacket = [&](uint32_t pk)
        {
            return surfaceLayer(header, surfaceBase + word(pk + 8u) * 0x120u, fading) == 1u;
        };
        const auto backdropPackets = [&](uint32_t level)
        {
            uint32_t selected = 0, total = 0;
            for (uint32_t k = 0; k < count; ++k)
            {
                const uint32_t pk = packets + k * 32u;
                if (word(pk) == 0u)
                    break;
                if (backdropPacket(pk))
                {
                    ++total;
                    selected += word(pk + 4u) == level;
                }
            }
            return std::pair{selected, total};
        };
        // modelDisp's instance opacity (the microcode's, at its packet + 0xdc).
        float opacity = 1.0f - real(instance + 0x244u);
        if (word(header + 0xCu) != 0u)
            opacity *= 1.0f - real(instance + 0x248u);
        if (!(opacity > 0.0f))
        {
            if (trace)
                trace->note(SceneryTrace::Hidden, header, backdropPackets(0u).second);
            static const bool log = std::getenv("SOTC_NATIVE_LOG") != nullptr;
            static uint64_t logged = 0;
            if (log && g_frame >= logged + 120u)
            {
                logged = g_frame;
                std::fprintf(stderr, "[native-hidden] frame %llu header %08x f91 %g f92 %g hc %08x\n", (unsigned long long)g_frame, header,
                             real(instance + 0x244u), real(instance + 0x248u), word(header + 0xCu));
            }
            return;
        }
        opacity = std::min(opacity, 1.0f);
        uint64_t lodWord;
        std::memcpy(&lodWord, rdram + ((instance + 0x250u) & 0x1FFFFF8u), 8);
        uint32_t lod = static_cast<uint32_t>((lodWord >> 40) & 7u);
        const bool lodModel = (word(header + 0x18u) & 1u) != 0u;
        const bool partCulled = !lodModel && word(header + 0x54u) != 1u;
        if (lodModel && lod >= word(header + 0x1Cu) && word(header + 0x1Cu) != 0u)
            lod = word(header + 0x1Cu) - 1u;
        // The 32-byte packet list ends at a packet of size 0.
        if (g_palNativeCompare && !palComparisonSpan(packets, 32u))
            return;
        const auto partTable = [&](uint32_t level) { return word(header + 0x30u + level * 4u); };
        const bool noReflect = (g_palNativeCompare && !g_palNativePreview) || !native_renderer::tuning().reflections;
        const auto packetSurfaceDrawn = [&](uint32_t surface)
        {
            const uint32_t s = surfaceBase + surface * 0x120u;
            if (!g_palNativeCompare)
                return surfaceDrawn(s);
            if (!palComparisonSpan(surfaceBase, 0x120u) || surface >= word(header + 0x54u) ||
                surface > (PS2_RAM_SIZE - (surfaceBase & 0x1FFFFFFFu) - 0x120u) / 0x120u)
                return false;
            // Special surfaces rely on region-specific effect state and passes.
            const uint32_t flags = word(s + 0x18u);
            // PAL's modelGetDlLayer may also send bit 6 to layer 22.
            constexpr uint32_t effects = (1u << 6) | (1u << 17) | (1u << 24) | (1u << 26) | (1u << 29);
            const uint32_t maxTextureMode = g_palNativeSkinCompare ? 2u : 1u;
            if (flags & effects || word(s + 0x1Cu) > maxTextureMode)
                return false;
            return g_palNativePreview || (!(flags & (1u << 25)) && (flags & 0x2200u) != 0x2200u);
        };
        const uint32_t gameLod = lod;
        if (const int finer = static_cast<int>(native_renderer::tuning().modelDetail + 0.5f); finer > 0 && lod > 0u)
        {
            const uint32_t finest = finer >= 2 ? 0u : lod - 1u;
            // A streamed model can have valid fine packets in the world pass
            // but no fine packets in the separate backdrop pass. Keep the
            // game's layer coverage when selecting a finer resident level.
            constexpr uint8_t world = 1u, backdrop = 2u;
            uint8_t coverage[8]{};
            for (uint32_t k = 0; k < count; ++k)
            {
                const uint32_t pk = packets + k * 32u;
                if ((g_palNativeCompare && !palComparisonSpan(pk, 32u)) || word(pk) == 0u)
                    break;
                const uint32_t level = word(pk + 4u);
                if (level < finest || level > gameLod)
                    continue;
                if (packetSurfaceDrawn(word(pk + 8u)))
                    coverage[level] |= backdropPacket(pk) ? backdrop : world;
            }
            const uint8_t required = coverage[gameLod];
            for (uint32_t level = finest; level < gameLod; ++level)
            {
                if (!coverage[level] || (coverage[level] & required) != required)
                    continue;
                if (partCulled)
                {
                    const uint32_t table = partTable(level);
                    if (table == 0u || (g_palNativeCompare && !palComparisonSpan(table, 0x30u)))
                        continue;
                }
                lod = level;
                break;
            }
        }
        const uint32_t table = partTable(lod);
        uint32_t backdropCount = 0;
        if (trace)
        {
            const auto [selected, total] = backdropPackets(lod);
            backdropCount = selected;
            trace->note(SceneryTrace::Candidate, header, backdropCount);
            if (backdropCount)
                trace->candidatesHash ^= (instance + lod) * 2654435761u ^ header;
            else
                trace->note(SceneryTrace::MissingLod, header, total);
        }
        // modelDisp (0x1097118) tests the parts against the camera only when
        // the model has bit 0 of +0x18 clear and +0x54 != 1; otherwise every
        // packet of the LOD is drawn. The test is made here again rather than
        // read from the parts' +0x2c: the recompiled modelDisp can come back
        // to this hook before its test has run (a checkpoint inside
        // manager_sub_01099A08 returns with pc there, the rest of modelDisp
        // runs after), so +0x2c still held another instance's or an earlier
        // frame's result (on-screen parts skipped, off-screen ones drawn).
        if (partCulled && (table == 0u || (g_palNativeCompare && !palComparisonSpan(table, 0x30u))))
        {
            if (trace)
                trace->note(SceneryTrace::MissingTable, header, backdropCount);
            return; // modelDisp returns too (bVar4 stays set): nothing drawn
        }
        static std::vector<uint8_t> partVisible;
        if (partCulled)
        {
            partVisible.clear();
            // The box (node +0 min, +0x10 max) through camera x model, VCLIP
            // against |w|: 1 every corner out past one plane, 2 all inside, 0 partly.
            // Without the PS2 lists modelDispState has made the game's own
            // test already (left at +0x2c, as modelDisp would): taken as is.
            const auto test = [&](uint32_t node) -> uint32_t
            {
                if (!ps2Lists && !check && lod == gameLod)
                    return word(node + 0x2Cu); // modelDispState's (the game's own) result
                uint32_t all = 0x3Fu, any = 0u;
                for (int c = 0; c < 8; ++c)
                {
                    const float x = real(node + ((c & 1) ? 0x10u : 0u)), y = real(node + ((c & 2) ? 0x14u : 4u)), z = real(node + ((c & 4) ? 0x18u : 8u));
                    float v[4];
                    for (int r = 0; r < 4; ++r)
                        v[r] = clip[r] * x + clip[4 + r] * y + clip[8 + r] * z + clip[12 + r];
                    const float w = std::fabs(v[3]);
                    const uint32_t flags = (v[0] > w ? 1u : 0u) | (v[0] < -w ? 2u : 0u) | (v[1] > w ? 4u : 0u) | (v[1] < -w ? 8u : 0u) | (v[2] > w ? 16u : 0u) |
                                           (v[2] < -w ? 32u : 0u);
                    all &= flags;
                    any |= flags;
                }
                return all ? 1u : (any ? 0u : 2u);
            };
            // manager_sub_01099A08: a node takes its parent's result unless
            // that is 0 (partly inside), then it is tested; +0x20 / +0x24 the
            // two nodes under it.
            const auto visit = [&](auto &&self, uint32_t index, uint32_t inherited, int depth) -> void
            {
                if (index >= 4096u || depth > 64)
                    return;
                const uint32_t node = table + index * 0x30u;
                if (g_palNativeCompare && !palComparisonSpan(node, 0x30u))
                    return;
                const uint32_t state = inherited ? inherited : test(node);
                if (partVisible.size() <= index)
                    partVisible.resize(index + 1u, 0u); // not reached: drawn
                partVisible[index] = static_cast<uint8_t>(state);
                for (uint32_t link : {0x20u, 0x24u})
                    if (word(node + link) != 0xFFFFFFFFu)
                        self(self, word(node + link), state, depth + 1);
            };
            const uint32_t root = test(table);
            if (root == 1u)
            {
                if (trace)
                    trace->note(SceneryTrace::RootCulled, header, backdropCount);
                return; // modelDisp returns: nothing of the model is drawn
            }
            partVisible.assign(1u, static_cast<uint8_t>(root));
            for (uint32_t link : {0x20u, 0x24u})
                if (word(table + link) != 0xFFFFFFFFu)
                    visit(visit, word(table + link), root, 1);
        }
        static std::vector<native_renderer::Vertex> vertices;
        static std::vector<Strip> strips;
        static VuPalette palette;
        const bool hasPalette = (!g_palNativeCompare || g_palNativeSkinCompare) && readPalette(instance, palette);
        const bool fast = native_renderer::tuning().fastHooks;
        uint32_t paletteHandle = 0, paletteLo = 0, paletteHi = 0; // this instance's palette as last sent
        bool sampledPalette = false;
        const auto rememberSkinDraw = [&](const SkinDraw &draw)
        {
            if (palette.hi <= palette.lo)
                return;
            if (!sampledPalette)
            {
                g_pendingSkinPalettes.push_back({word(instance + 0xCu), palette.lo, palette.hi,
                                                g_pendingSkinDraws.size(), g_skinPaletteSamples.size()});
                g_skinPaletteSamples.insert(g_skinPaletteSamples.end(), palette.data() + palette.lo * 4u,
                                            palette.data() + palette.hi * 4u);
                sampledPalette = true;
            }
            g_pendingSkinDraws.push_back(draw);
        };
        float projection[16];
        for (int i = 0; i < 16; ++i)
            projection[i] = real(g_cameraContext + 0x40u + i * 4u);
        const auto placeRigid = [](const BatchVertex &v, native_renderer::Vertex &o)
        {
            o.x = v.x, o.y = v.y, o.z = v.z;
            o.nx = v.nx, o.ny = v.ny, o.nz = v.nz;
        };
        const float specularOpacity = g_palNativeCompare ? 0.0f : real(0x0118BA60u);
        for (uint32_t k = 0; k < count; ++k)
        {
            const uint32_t pk = packets + k * 32u;
            if ((g_palNativeCompare && !palComparisonSpan(pk, 32u)) || word(pk) == 0u)
                break;
            if (word(pk + 4u) != lod)
                continue;
            const uint32_t part = word(pk + 12u);
            if (partCulled && part != 0xFFFFFFFFu && part < partVisible.size() && partVisible[part] == 1u)
            {
                if (trace && backdropPacket(pk))
                    trace->note(SceneryTrace::PartCulled, header);
                continue;
            }
            const uint32_t surface = word(pk + 8u);
            if (!packetSurfaceDrawn(surface))
            {
                if (trace && backdropPacket(pk))
                    trace->note(SceneryTrace::MaterialSkipped, header);
                continue;
            }
            const uint32_t s = surfaceBase + surface * 0x120u;
            const uint32_t size = word(pk), data = word(pk + 16u);
            if (g_palNativeCompare && (!palComparisonSpan(data, size) || size % 4u != 0u))
                continue;
            const uint64_t id = packetId(data, size, fast);
            const bool changedInPlace = g_packetChangedInPlace;
            auto skinnedPacket = g_skinnedIds.count(id) ? g_skinnedPackets.find(id) : g_skinnedPackets.end();
            const uint32_t textureMode = word(s + 0x1Cu);
            const bool twoPasses = textureMode == 2u;
            SpecularPass specular;
            uint64_t specularTexture = 0;
            if (textureMode == 1u && specularOpacity > 0.0f && (word(s + 0x18u) & (1u << 5)))
            {
                const uint32_t mscal = word(word(pk + 0x1Cu) + 0x18u);
                if (mscal == 0x14000020u || mscal == 0x14000026u || mscal == 0x14000028u)
                {
                    specularTexture = surfaceTexture(header, surface, 0x3Cu);
                    if (specularTexture)
                    {
                        specular.uv = mscal == 0x14000026u ? SpecularUv::ViewNormal : SpecularUv::NormalXY;
                        specular.opacity = specularOpacity;
                        for (uint32_t c = 0; c < 3; ++c)
                            specular.rgb[c] = static_cast<uint8_t>(std::fmin(std::fmax(real(s + 0xF0u + c * 4u), 0.0f), 255.0f));
                    }
                }
            }
            const bool needsBuild = skinnedPacket == g_skinnedPackets.end() &&
                                    (!native_renderer::hasMesh(id) || (twoPasses && !native_renderer::hasMesh(id ^ (1ull << 61))));
            if (needsBuild && !specularTexture && !g_palNativeCompare && !changedInPlace && buildPacketAsync(id, data, size, twoPasses))
                ; // on the worker: this packet is left out until it is taken up
            else if (needsBuild)
            {
                strips.clear();
                readBatches(data, size, strips);
                const bool hasSkin = skinned(strips);
                if (g_palNativeCompare && (hasSkin ? !g_palNativeSkinCompare : twoPasses && !g_palNativePreview))
                    continue;
                if (hasSkin && lit(strips))
                    g_litPackets.insert(id);
                if (hasSkin)
                {
                    try
                    {
                        skinnedPacket = g_skinnedPackets.emplace(id, makeSkinnedPacket(std::move(strips))).first;
                        g_skinnedIds.insert(id);
                    }
                    catch (const std::bad_alloc &)
                    {
                        continue; // no room in the heap: not drawn this time
                    }
                    g_skinnedPacketBytes += skinnedPacket->second.bytes;
                }
                else
                {
                    vertices.clear();
                    if (lit(strips))
                        g_litPackets.insert(id);
                    triangulate(strips, placeRigid, vertices);
                    noteQuadPacket(id, vertices);
                    native_renderer::uploadMesh(id, vertices.data(), static_cast<uint32_t>(vertices.size()));
                    if (twoPasses) // two textures: the second pass's mesh, with the second coordinates
                    {
                        vertices.clear();
                        triangulate(strips, placeRigid, vertices, true);
                        native_renderer::uploadMesh(id ^ (1ull << 61), vertices.data(), static_cast<uint32_t>(vertices.size()));
                    }
                }
            }
            uint64_t mesh = id, secondMesh = id ^ (1ull << 61);
            const float *transform = clip;
            bool posed = false;                         // skinned: camera space
            uint32_t skinPalette = 0, skinPaletteCount = 0; // posed by the GPU: its palette
            if (skinnedPacket != g_skinnedPackets.end())
            {
                skinnedPacket->second.used = g_frame;
                SkinnedPacket &packet = skinnedPacket->second;
                if (!hasPalette || (g_palNativeCompare && (packet.lo < palette.lo || packet.hi > palette.hi)))
                    continue;
                posed = true;
                // Both passes need identical projected depth. Pose these
                // few packets on the CPU for the generated coordinates.
                if (!g_palNativeCompare && !specularTexture && fast && packet.gpu && native_renderer::gpuSkinning())
                {
                    // Posed by the GPU: the bind pose kept under the packet's
                    // id, this instance's matrices sent with the draw.
                    if (!native_renderer::hasMesh(id))
                        uploadSkinned(id, packet);
                    if (twoPasses && !native_renderer::hasMesh(secondMesh))
                        uploadSkinned(secondMesh, packet, true);
                    if (!paletteHandle || paletteLo != packet.lo || paletteHi != packet.hi)
                    {
                        paletteHandle = native_renderer::framePalette(palette.data() + packet.lo * 4u, packet.hi - packet.lo);
                        paletteLo = packet.lo;
                        paletteHi = packet.hi;
                        if (paletteHandle)
                            rememberSkinDraw({&packet, 0, paletteHandle, false, true});
                    }
                    if (!paletteHandle)
                        continue;
                    skinPalette = paletteHandle;
                    skinPaletteCount = packet.hi - packet.lo;
                    transform = projection;
                }
                else
                {
                    // Posed on the CPU in camera space. Keep both passes tied
                    // to the same pose when the palette is refreshed.
                    mesh = (1ull << 63) | g_skinnedDraws++;
                    const bool samePose = poseCpuMesh(mesh, packet, palette.data(), false, fast);
                    rememberSkinDraw({&packet, mesh, 0, false, fast});
                    if (twoPasses || specularTexture)
                    {
                        secondMesh = (1ull << 63) | g_skinnedDraws++;
                        poseCpuMesh(secondMesh, packet, palette.data(), twoPasses, fast, specular, samePose);
                        rememberSkinDraw({&packet, secondMesh, 0, twoPasses, fast, specular});
                    }
                    transform = projection;
                }
            }
            else if (specularTexture && (hasPalette || readChainPalette(word(instance + 0xCu), palette, true)) &&
                     palette.lo == 0u && palette.hi >= 4u)
            {
                // Rigid materials (e.g. the sword) keep their base mesh in
                // model space. Transform only the inputs to the UV formula.
                strips.clear();
                readBatches(data, size, strips);
                vertices.clear();
                triangulate(strips, placeRigid, vertices);
                for (auto &v : vertices)
                {
                    float point[3], normal[3];
                    for (uint32_t c = 0; c < 3; ++c)
                    {
                        point[c] = palette[c] * v.x + palette[4u + c] * v.y + palette[8u + c] * v.z + palette[12u + c];
                        normal[c] = palette[c] * v.nx + palette[4u + c] * v.ny + palette[8u + c] * v.nz;
                    }
                    shadeSpecular(v, specular, point[0], point[1], point[2], normal);
                }
                secondMesh = (1ull << 63) | g_skinnedDraws++;
                native_renderer::uploadMesh(secondMesh, vertices.data(), static_cast<uint32_t>(vertices.size()), true);
            }
            else
                specularTexture = 0;
            const bool logPasses = env.logPasses;
            if (logPasses)
            {
                uint64_t f;
                std::memcpy(&f, g_ram + ((s + 0x18u) & 0x1FFFFF8u), 8);
                static std::set<uint64_t> seen;
                if ((f & 0x2000200u) && seen.insert((static_cast<uint64_t>(header) << 32) | surface).second)
                {
                    uint32_t alphaReg = 0;
                    for (uint32_t q = s + 0x60u; q < s + 0xC0u; q += 16u)
                        if (word(q + 8u) == 0x42u)
                            alphaReg = word(q);
                    std::fprintf(stderr, "[native-pass] header %08x surface %u flags %016llx alpha %02x layer %u texmode %u opacity %g\n", header, surface,
                                 (unsigned long long)f, alphaReg & 0xFFu, surfaceLayer(header, s, fading), word(s + 0x1Cu), opacity);
                }
            }
            const uint32_t skipLayers = env.skipLayers;
            // Layers 12/13 fill the reflection buffer. The guest environment
            // uses the +0x520 clip-to-256-pixel transform for these layers.
            // The native target applies its own viewport to the same clip space.
            const uint32_t layer = surfaceLayer(header, s, fading);
            const int logLayer = env.logLayer;
            if (static_cast<int>(layer) == logLayer)
            {
                static std::set<uint64_t> told;
                if (told.insert((static_cast<uint64_t>(header) << 16) | surface).second)
                {
                    std::string regs;
                    char item[40];
                    for (uint32_t q = s + 0x20u; q < s + 0x100u; q += 16u)
                    {
                        std::snprintf(item, sizeof(item), " %02x:%08x%08x", word(q + 8u) & 0xFFu, word(q + 4u), word(q));
                        regs += item;
                    }
                    std::fprintf(stderr, "[layer %u model] header %08x surface %u flags %08x texmode %u frame %u regs%s\n", layer, header, surface,
                                 word(s + 0x18u), word(s + 0x1Cu), g_frame, regs.c_str());
                }
            }
            if ((layer == 12u || layer == 13u) && noReflect)
                continue;
            if ((skipLayers >> (layer & 31u)) & 1u)
            {
                if (trace && layer == 1u)
                    trace->note(SceneryTrace::Filtered, header);
                continue;
            }
            native_renderer::DrawState state;
            state.skinPalette = skinPalette;
            state.skinPaletteCount = skinPaletteCount;
            state.texture = surfaceTexture(header, surface);
            state.blend = surfaceBlend(s);
            state.clamp = surfaceClamp(s);
            // Repeat the horizon across U and stop the opaque bottom row
            // from wrapping into the transparent border at the top.
            if (state.texture == kIntroHorizonTexture)
                state.clamp |= 2u;
            state.order = layer; // surfaceLayer above (pure)
            state.opacity = opacity;
            const bool noMips = g_palNativeCompare || !native_renderer::tuning().mipmaps;
            if (!noMips)
                surfaceLod(header, surface, state);
            if (logPasses && state.maxLod > 0.0f)
            {
                static std::set<uint64_t> told;
                if (told.insert((static_cast<uint64_t>(header) << 16) | surface).second && told.size() < 30)
                    std::fprintf(stderr, "[mip] header %08x surface %u levels %g L x%g K %g\n", header, surface, state.maxLod + 1.0f, state.lodScale, state.lodK);
            }
            const bool noRow = !native_renderer::tuning().textureScroll;
            if (!noRow && surfaceRow(header, surface, state.uvOffset) && logPasses)
            {
                static std::set<uint64_t> told;
                if (told.insert((static_cast<uint64_t>(header) << 16) | surface).second)
                    std::fprintf(stderr, "[row] header %08x surface %u layer %u offset %g %g\n", header, surface, surfaceLayer(header, s, fading), state.uvOffset[0], state.uvOffset[1]);
            }
            const int idFrom = env.idFrom; // SOTC_NATIVE_IDCOLOR
            if (idFrom && (idFrom == 1 || static_cast<int>(state.order) >= idFrom) && state.blend != native_renderer::Blend::Additive) // glows keep their look
            {
                uint32_t h = (header ^ (surface * 0x9E37u)) * 2654435761u;
                h ^= h >> 13;
                state.debugColour = (h & 0xFFFFFFu) | 0x101010u;
                state.blend = native_renderer::Blend::Opaque;
                static std::set<uint64_t> told;
                if (told.insert((static_cast<uint64_t>(header) << 16) | surface).second)
                    std::fprintf(stderr, "[native-id] %06x header %08x layer %u blend %d tex %08llx surface %u flags %08x\n", state.debugColour & 0xFFFFFFu, header, state.order,
                                 static_cast<int>(surfaceBlend(s)), static_cast<unsigned long long>(state.texture), surface, word(s + 0x18u));
            }
            state.background = state.order == 1u;
            if (!g_palNativeCompare && (state.background || layer == 18u))
            {
                constexpr uint32_t pre = 1u << 14, fge = 1u << 20;
                const uint32_t tag = word(s + 0xD4u);
                // Layer 1 opts in for fogged scenery. Layer 18 opts out for
                // materials such as the defeated-colossus beams. Other layer-18
                // submitters keep default fog because they do not set the flag.
                state.backgroundVertexFog = state.background
                    ? (tag & (pre | fge)) == (pre | fge)
                    : (tag & (pre | fge)) == pre;
            }
            const float nearClip = state.background && !g_palNativeCompare ?
                usaBackdropNearClip() : native_renderer::detail::kDefaultNearClip;
            // modelDisp binds the off-screen boss mask for bit-17 surfaces,
            // not the placeholder texture carried by the material.
            uint64_t bossMask = 0;
            uint64_t effectFlags;
            std::memcpy(&effectFlags, g_ram + ((s + 0x18u) & 0x1FFFFF8u), 8);
            if (!g_palNativeCompare)
                diagnoseWeakSurface(header, surface, s, effectFlags, state.texture);
            if (((effectFlags >> 17) & 1u) && bossMaskOn())
            {
                bossMask = bossMaskTexture();
                if (!bossMask)
                    continue; // an empty mask contributes no pixels
                if (!state.debugColour)
                {
                    state.texture = bossMask;
                    state.blend = native_renderer::Blend::Normal;
                }
                state.maxLod = state.lodK = 0.0f;
                state.lodScale = 1.0f;
                state.uvOffset[0] = state.uvOffset[1] = 0.0f;
            }
            const bool logMat = env.logMat;
            if (logMat && k == 0u)
            {
                static int n = 0;
                const uint32_t own = word(instance + 0xCu), ret = word(own + 4u);
                if (n++ < 200 && (word(ret) & 0xFFFFu) == 5u)
                    std::fprintf(stderr, "[mat] layer %u header %08x mine %g %g %g %g | %g %g %g %g || vu %g %g %g %g | %g %g %g %g\n", state.order, header,
                                 clip[0], clip[1], clip[3], clip[12], clip[5], clip[13], clip[14], clip[15],
                                 real(ret + 16u), real(ret + 20u), real(ret + 28u), real(ret + 64u), real(ret + 36u), real(ret + 68u), real(ret + 72u), real(ret + 76u));
            }
            state.fogged = false; // zFog is a pass over the picture (layer 4), as the game does it
            if (g_litPackets.count(id))
            {
                // The instance's lights (its own 15 qwords, unpacked to VU1
                // 0x3d8): the light matrix, then colours and ambient.
                state.lit = true;
                const uint32_t own = word(instance + 0xCu);
                for (uint32_t i = 0; i < 32u; ++i)
                    state.light[i] = real(own + 0x10u + i * 4u);
                if (posed) // skinned: its lights are in camera space
                {
                    std::memcpy(g_viewLights, state.light, sizeof(g_viewLights));
                    g_haveViewLights = true;
                }
            }
            state.reflectionSource = layer == 12u || layer == 13u;
            // Reflecting surfaces (the water): the world's TEST (0x5140b: AREF 0x40,
            // AFAIL FB_ONLY) keeps their colour but not their Z, their vertex alpha
            // being 0x20; the splash rings drawn after on the surface stay visible.
            if ((word(s + 0x18u) & 0x2200u) == 0x2200u)
                state.noDepthWrite = true;
            const bool surfaceDepthMask = state.noDepthWrite;
            const bool twoTextures = twoPasses && !state.debugColour;
            if (twoTextures)
                state.writeDepth = true;
            if (!bossMask && !state.debugColour && state.texture)
                surfaceAlphaTest(header, surface, state);
            float screenClip[16];
            if (!posed && screenQuadProjection(id, clip, screenClip))
                transform = screenClip;
            const bool traceDraw = trace && state.background;
            const auto *counters = traceDraw ? &native_renderer::frameCounters() : nullptr;
            const uint32_t before = counters ? counters->draws : 0u, held = counters ? counters->heldDraws : 0u;
            native_renderer::detail::drawWithNearClip(mesh, transform, state, nearClip);
            if (traceDraw)
            {
                if (counters->heldDraws != held)
                    trace->note(SceneryTrace::Pending, header);
                else if (counters->draws == before)
                    trace->note(SceneryTrace::Filtered, header);
                else
                {
                    trace->note(SceneryTrace::Submitted, header);
                    trace->submittedHash ^= (instance + k) * 2654435761u ^ header;
                    const uint32_t node = table && part < 4096u ? table + part * 0x30u : table;
                    trace->noteBounds(posed ? 0u : node, transform, nearClip);
                }
            }
            if (g_palNativePreview && state.reflectionSource)
                logPalWaterDraw(layer);
            ++g_frameDraws;
            ++g_modelDraws;
            if (twoTextures || (specularTexture && !state.debugColour && !bossMask))
            {
                // Context 2 blends the second texture using ALPHA_2.
                native_renderer::DrawState second = state;
                second.texture = specularTexture ? specularTexture : surfaceTexture(header, surface, 0x3Cu);
                if (specularTexture)
                {
                    second.lit = false;
                    // The global VU specular strength is baked into RGBAQ.a.
                    second.opacity = 1.0f;
                }
                // Context 2 has its own NTO2 TEST and keeps the surface mask.
                second.noDepthWrite = surfaceDepthMask;
                second.framebufferOnlyAlphaFail = false;
                second.alphaReference = 0;
                if (!bossMask && !second.debugColour && second.texture)
                    surfaceAlphaTest(header, surface, second, 0x3Cu);
                second.uvOffset[0] = second.uvOffset[1] = 0.0f; // the second pair takes ROW z / w (0)
                second.maxLod = 0.0f;
                if (!noMips)
                    surfaceLod(header, surface, second, 0x3Cu);
                second.blend = surfaceBlend(s, 0x43u);
                second.clamp = surfaceClamp(s, 0x09u);
                if (bossMask)
                {
                    second.texture = bossMask;
                    second.blend = native_renderer::Blend::Normal;
                    second.maxLod = 0.0f;
                }
                second.writeDepth = false;
                second.overlay = true;
                native_renderer::detail::drawWithNearClip(secondMesh, transform, second, nearClip);
                ++g_frameDraws;
            }
            // Reflecting surfaces (flags 0x2200, modelDisp): their pass packet
            // (header +0x14 [1] + s x 0x40 + 0x20, a CALL to the constants
            // unpacked to VU 0x3f3) and their vertices again, in layer 9
            // (microcode 2) over waterRefractionBegin's blurred copy and in
            // layer 15 (microcode 1) over reflectionBegin's rippled mirror;
            // surfaces with bit 25 go to layer 14 instead (unrippled mirror,
            // ALPHA 0x8000000064: written as is).
            const bool layer14 = ((effectFlags >> 25) & 1u) != 0;
            if ((layer14 || (effectFlags & 0x2200u) == 0x2200u) && !noReflect && !state.debugColour)
            {
                // The PAL constructor and modelReInitialize point the DMA CALL
                // to this surface's +0xc0, within the validated surface record.
                uint32_t constants = s + 0xC0u;
                if (!g_palNativePreview)
                {
                    const uint32_t rec = word(word(header + 0x14u) + 4u) + surface * 0x40u + 0x20u;
                    constants = word(rec + 4u);
                }
                native_renderer::DrawState refl = state;
                // These extra passes sample a rendered target with their own
                // microcode/TEST contract, rather than the NTO2 material.
                refl.noDepthWrite = surfaceDepthMask;
                refl.framebufferOnlyAlphaFail = false;
                refl.alphaReference = 0;
                refl.reflectionSource = false;
                refl.reflectionSample = true;
                refl.overlay = true;
                refl.writeDepth = false;
                refl.lit = false;
                refl.maxLod = 0.0f;
                refl.blend = native_renderer::Blend::Normal;
                refl.order = layer14 ? 14u : 15u;
                // Microcode 1 (VU1 image 98a396b7, routine 0x648): ST from the
                // screen position, RGB the vertex colour as is, alpha = vertex
                // alpha x (VU 0x3f3 w / 128) x (0.2 + 0.8 (1 - |n . v|)), v the
                // normalised camera-space position, n the model's up axis in
                // camera space (VU 972-975, the part's model-view matrix).
                refl.fresnel = true;
                const float *mv = nullptr;
                float modelView[16];
                if (transform == clip && invert4(projection, modelView))
                {
                    float m[16];
                    for (int c = 0; c < 4; ++c)
                        for (int r = 0; r < 4; ++r)
                        {
                            float sum = 0.0f;
                            for (int k = 0; k < 4; ++k)
                                sum += modelView[k * 4 + r] * clip[c * 4 + k];
                            m[c * 4 + r] = sum;
                        }
                    std::memcpy(modelView, m, sizeof(m));
                    mv = modelView;
                }
                static const float identity4[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
                std::memcpy(refl.light, mv ? mv : identity4, 16 * sizeof(float));
                const float tintAlpha = env.tintAlpha;
                refl.reflectionTint[0] = refl.reflectionTint[1] = refl.reflectionTint[2] = 1.0f;
                refl.reflectionTint[3] = std::clamp(real(constants + 0x3Cu) / 128.0f, 0.0f, 2.0f) * tintAlpha;
                // reflectionBegin's ripple: the mirror copied to fbp + 0x20 in 32
                // bands of 8 rows, band i shifted by (sin(2 (12 i + t) x 24 pi / H)
                // + 1) (0.8 x 8 i / H + 0.2) texels. H is a signed integer.
                refl.mirrorRipple[0] = real(g_palNativePreview ? 0x01195A90u : 0x0118C030u);
                refl.mirrorRipple[1] = static_cast<float>(static_cast<int32_t>(word(g_palNativePreview ? 0x0119BE80u : 0x01192090u)));
                if (layer14)
                {
                    refl.mirrorRipple[1] = 0.0f;
                    refl.blend = native_renderer::Blend::Opaque;
                }
                native_renderer::draw(mesh, transform, refl);
                if (g_palNativePreview)
                    logPalWaterDraw(refl.order);
                ++g_frameDraws;
                // Microcode 2 in layer 9: the copy's colour as is (RGB 128), the
                // vertex alpha under PABE (below 0x80 not blended): opaque.
                const bool noRefract = !native_renderer::tuning().refraction;
                const float refractAlpha = env.refractAlpha;
                if (!noRefract && !layer14)
                {
                    native_renderer::DrawState refr = refl;
                    refr.reflectionSample = false;
                    refr.refractionSample = true;
                    refr.fresnel = false;
                    refr.blend = native_renderer::Blend::Normal;
                    refr.order = 9;
                    refr.reflectionTint[0] = refr.reflectionTint[1] = refr.reflectionTint[2] = 1.0f;
                    refr.reflectionTint[3] = refractAlpha;
                    const bool showRefraction = env.showRefraction; // debugging: where it lands, in red
                    if (showRefraction)
                    {
                        refr.reflectionTint[0] = 4.0f;
                        refr.reflectionTint[1] = refr.reflectionTint[2] = 0.0f;
                    }
                    native_renderer::draw(mesh, transform, refr);
                    if (g_palNativePreview)
                        logPalWaterDraw(refr.order);
                    ++g_frameDraws;
                }
            }
        }
    }
}

namespace sotc_native {
    struct NativeState {
        uint32_t camera = 0; uint64_t counter = 0, frame = 0; uint32_t frameDraws = 0, modelDraws = 0; uint64_t skinnedDraws = 0;
        bool bloom = false; uint32_t requested = 0; bool haveLights = false; float lights[32]{};
        ParticleEnv particles{}; uint32_t blend = 0; uint8_t clamp = 0;
        native_renderer::Fog fog; std::vector<uint32_t> layers;
        Assembler assembler; std::vector<native_renderer::Vertex> volume; // no longer used: kept in the format, empty
        std::vector<uint8_t> system, gpu;
    };
    template<class A> void nativeCodec(A &a, NativeState &s) {
        a.pod(s.camera); a.pod(s.counter); a.pod(s.frame); a.pod(s.frameDraws); a.pod(s.modelDraws); a.pod(s.skinnedDraws);
        a.pod(s.bloom); a.pod(s.requested); a.pod(s.haveLights); a.pod(s.lights);
        a.pod(s.particles); a.pod(s.blend); a.pod(s.clamp);
        a.pod(s.fog.enabled);
        a.pod(s.fog.start);
        a.pod(s.fog.width);
        a.pod(s.fog.steps);
        a.pod(s.fog.order);
        a.pod(s.fog.vertexFog);
        a.pod(s.fog.base);
        a.pod(s.fog.scale);
        a.pod(s.fog.colour);
        a.pod(s.assembler.prim);
        a.pod(s.assembler.rgbaq);
        a.pod(s.assembler.alpha);
        a.pod(s.assembler.s);
        a.pod(s.assembler.t);
        a.pod(s.assembler.u);
        a.pod(s.assembler.v);
        a.pod(s.assembler.header);
        a.pod(s.assembler.layer);
        a.pod(s.assembler.batchKey);
        a.pod(s.assembler.batchPrim);
        a.pod(s.assembler.batchAlpha);
        a.pod(s.assembler.batchHeader);
        a.pod(s.assembler.batchLayer);
        a.vector(s.layers, 256); a.vector(s.assembler.strip, 65536); a.vector(s.assembler.batch, 1u<<20); a.vector(s.volume, 1u<<20); a.vector(s.system,65536); a.vector(s.gpu,32u<<20);
    }
    bool captureNativeState(PS2Runtime &, std::vector<uint8_t> &out, std::string &error) {
        if (!g_ram) { error="The native scene is not ready yet."; return false; }
        if (!syncLayersFromSdk(g_ram, &error)) return false;
        // Boss mask is a derived texture; rebuild it from restored guest data.
        NativeState s; s.counter=ps2_stats::vif1Chains.load(); s.camera=g_cameraContext; s.frame=g_frame; s.frameDraws=g_frameDraws; s.modelDraws=g_modelDraws;
        s.skinnedDraws=g_skinnedDraws; s.bloom=g_bloomRan; s.requested=g_requested; s.haveLights=g_haveViewLights;
        std::memcpy(s.lights,g_viewLights,sizeof(s.lights)); s.particles=g_ptclEnvState; s.blend=g_ptclBlend; s.clamp=g_ptclClamp;
        s.fog=g_fog; s.layers=g_layers; s.assembler=g_2d;
        if (!captureSotcSystemState(s.system,error) || !native_renderer::captureState(s.gpu,error)) return false;
        ps2state::Writer w(out,error); w.pod(uint32_t{0x31544f53}); nativeCodec(w,s); return w.finish();
    }
    bool decodeNativeState(PS2Runtime &runtime, const std::vector<uint8_t> &blob, bool apply, std::string &error) {
        NativeState s; ps2state::Reader r(blob,error); uint32_t magic=0; r.pod(magic); nativeCodec(r,s);
        if (!r.finish() || magic!=0x31544f53 || s.camera>=PS2_RAM_SIZE || s.layers.size()>256) { error="Invalid native scene state."; return false; }
        if (!validateSotcSystemState(s.system,error) || !native_renderer::validateState(s.gpu,error)) return false;
        if (apply) {
            if (!native_renderer::resetStateFrame(error)) return false;
            if (!native_renderer::restoreState(s.gpu,error) || !restoreSotcSystemState(s.system,error)) return false;
            ++g_stateEpoch; for (auto &memo:g_textureMemo) memo={}; g_packetMemo={};
            sampleButtonPrompts();
            clearPendingSkin();
            g_packetChangedInPlace=false; g_skinnedPackets.clear(); g_skinnedPacketBytes=0; g_litPackets={}; g_quadPackets.clear(); g_skinnedIds={};
            g_bossMask.id.store(0); g_bossMask.frame.store(~0ull); g_bossMask.hash=0; g_bossMask.slot=0; g_bossMask.rgba.clear();
            ps2_stats::vif1Chains.store(s.counter);
            g_ram=runtime.memory().getRDRAM(); g_cameraContext=s.camera; g_frame=s.frame; g_frameDraws=s.frameDraws; g_modelDraws=s.modelDraws;
            g_skinnedDraws=s.skinnedDraws; g_bloomRan=s.bloom; g_requested=s.requested; g_haveViewLights=s.haveLights;
            g_meshMaterial = {};
            g_titleBackdropDrawn = false;
            std::memcpy(g_viewLights,s.lights,sizeof(g_viewLights)); g_ptclEnvState=s.particles; g_ptclBlend=s.blend; g_ptclClamp=s.clamp;
            g_fog=s.fog; g_layers.swap(s.layers); g_2d=std::move(s.assembler);
            native_renderer::noteFrontendMemory(0);
        }
        return true;
    }
    bool validateNativeState(PS2Runtime &r,const std::vector<uint8_t> &b,std::string &e) { return decodeNativeState(r,b,false,e); }
    bool restoreNativeState(PS2Runtime &r,const std::vector<uint8_t> &b,std::string &e) { return decodeNativeState(r,b,true,e); }

    bool installPalModelHooks(PS2Runtime &runtime, bool skin)
    {
        // SCES-53326 GAMECORE. The PAL model uses the same packet and part
        // records and calls the PAL camera getter before building its GS lists.
        constexpr uint32_t modelDisp = 0x01092470u, cameraContext = 0x0108A810u;
        if (!runtime.hasFunction(modelDisp) || !runtime.hasFunction(cameraContext) || !native_renderer::available())
            return false;
        const auto model = runtime.lookupFunction(modelDisp);
        if (model == modelDispHook)
            return false;
        g_palNativeCompare = true;
        g_palNativeSkinCompare = skin;
        g_modelDisp = model;
        g_getCameraContext = runtime.lookupFunction(cameraContext);
        runtime.registerFunction(modelDisp, modelDispHook);
        runtime.registerFunction(cameraContext, getCameraContextHook);
        return true;
    }
}

void installSotcPalNativeComparison(PS2Runtime &runtime)
{
    using namespace sotc_native;
    const char *compare = std::getenv("SOTC_PAL_NATIVE_COMPARE");
    const char *mode = std::getenv("SOTC_NATIVE");
    if (!compare || std::strcmp(compare, "1") != 0 || !mode || std::strcmp(mode, "2") != 0 ||
        std::getenv("PS2X_MODULE_CAPTURE") || GS::skipRaster())
        return;

    const char *skin = std::getenv("SOTC_PAL_NATIVE_SKIN_COMPARE");
    if (!installPalModelHooks(runtime, skin && std::strcmp(skin, "1") == 0))
        return;
    native_renderer::setShown(false);
    if (g_palNativeSkinCompare)
        ps2_stats::kickHook = refreshSkinnedDrawsAtKick;
    std::cerr << "[sotc:pal-native] " << (g_palNativeSkinCompare ? "CPU skin comparison enabled\n" : "static model comparison enabled\n");
}

bool installSotcPalNativePreview(PS2Runtime &runtime)
{
    using namespace sotc_native;
    if (std::getenv("PS2X_MODULE_CAPTURE") || GS::skipRaster() ||
        !runtime.hasFunction(kPalGsReg) || !runtime.hasFunction(kPalTexTransRequest) || !runtime.hasFunction(kPalZFog) ||
        !installPalModelHooks(runtime, true))
        return false;

    g_ram = runtime.memory().getRDRAM();
    samplePalViewport(runtime);
    g_palNativePreview = true;
    g_palPreviewFrameSubmitted = onSotcPalNativePreviewFrame;
    installMeshHooks(runtime);
    installPalFontHooks(runtime);
    installPalShadowHook(runtime);
    installPalScreenBlurHook(runtime);
    if (runtime.hasFunction(kPalSolarSprite))
    {
        g_palSolarSprite = runtime.lookupFunction(kPalSolarSprite);
        runtime.registerFunction(kPalSolarSprite, palSolarSpriteHook);
    }
    g_gsReg = runtime.lookupFunction(kPalGsReg);
    runtime.registerFunction(kPalGsReg, palPreviewGsRegHook);
    g_texTransRequest = runtime.lookupFunction(kPalTexTransRequest);
    runtime.registerFunction(kPalTexTransRequest, palPreviewTexTransRequestHook);
    g_zFog = runtime.lookupFunction(kPalZFog);
    runtime.registerFunction(kPalZFog, zFogHook);
    ps2_stats::kickHook = finishPalPreviewDrawsAtKick;
    return true;
}

void installSotcNative(PS2Runtime &runtime)
{
    using namespace sotc_native;
    if (!std::getenv("SOTC_NATIVE") || !runtime.hasFunction(kModelDisp) || !runtime.hasFunction(kGetCameraContext))
        return;
    if (!native_renderer::available())
    {
        std::cerr << "[sotc:native] no native renderer on this platform" << std::endl;
        return;
    }
    runtime.setStateHooks(captureNativeState, validateNativeState, restoreNativeState);
    g_modelDisp = runtime.lookupFunction(kModelDisp);
    runtime.registerFunction(kModelDisp, modelDispHook);
    g_getCameraContext = runtime.lookupFunction(kGetCameraContext);
    runtime.registerFunction(kGetCameraContext, getCameraContextHook);
    if (runtime.hasFunction(kGsReg) && runtime.hasFunction(kTexTransRequest) && runtime.hasFunction(kPushLayer) && runtime.hasFunction(kPopLayer))
    {
        g_gsReg = runtime.lookupFunction(kGsReg);
        runtime.registerFunction(kGsReg, gsRegHook);
        g_texTransRequest = runtime.lookupFunction(kTexTransRequest);
        runtime.registerFunction(kTexTransRequest, texTransRequestHook);
        g_pushLayer = runtime.lookupFunction(kPushLayer);
        runtime.registerFunction(kPushLayer, pushLayerHook);
        g_popLayer = runtime.lookupFunction(kPopLayer);
        runtime.registerFunction(kPopLayer, popLayerHook);
        if (runtime.hasFunction(kGlEnd))
        {
            g_glEnd = runtime.lookupFunction(kGlEnd);
            runtime.registerFunction(kGlEnd, glEndHook);
        }
    }
    if (runtime.hasFunction(kSpriteTexFast))
    {
        g_spriteTexFast = runtime.lookupFunction(kSpriteTexFast);
        runtime.registerFunction(kSpriteTexFast, spriteTexFastHook);
    }
    if (runtime.hasFunction(kPtclEnv) && runtime.hasFunction(kPtclVtx))
    {
        g_ptclEnv = runtime.lookupFunction(kPtclEnv);
        runtime.registerFunction(kPtclEnv, ptclEnvHook);
        g_ptclVtx = runtime.lookupFunction(kPtclVtx);
        runtime.registerFunction(kPtclVtx, ptclVtxHook);
        g_ptclMat = runtime.lookupFunction(kPtclMat);
        runtime.registerFunction(kPtclMat, ptclMatHook);
    }
    if (runtime.hasFunction(kScreenBlur))
    {
        g_screenBlur = runtime.lookupFunction(kScreenBlur);
        runtime.registerFunction(kScreenBlur, screenBlurHook);
    }
    installMeshHooks(runtime);
    if (runtime.hasFunction(kZFog))
    {
        g_zFog = runtime.lookupFunction(kZFog);
        runtime.registerFunction(kZFog, zFogHook);
    }
    ps2_stats::kickHook = finishUsaDrawsAtKick;
    std::cerr << "[sotc:native] models drawn by the native renderer" << std::endl;
}

// Guest code wrote new pixels into a loaded texture (the title menu's
// Multiplayer lettering): hash every texture again at its next draw instead
// of trusting the sparse sample for up to 16 frames.
void sotcNativeTexturesRewritten()
{
    ++sotc_native::g_stateEpoch;
}
