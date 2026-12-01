// Synthetic GIF packets and grid matrices; no ROM, guest functions or save.
#ifndef SOTC_NATIVE_TEST_SOURCE
#define SOTC_NATIVE_TEST_SOURCE "../../game/overrides/sotc_native.cpp"
#endif
#include SOTC_NATIVE_TEST_SOURCE
#include <array>
#include <memory>

extern const uint32_t g_ps2RecompiledFunctionTableBase = 0;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = 0x10000;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = 0x4000;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[0x4000] = {};

namespace {
    int failures = 0;
    void check(bool value, const char *message) {
        std::printf("%s: %s\n", value ? "PASS" : "FAIL", message);
        if (!value) ++failures;
    }
    struct Upload { uint64_t id; uint32_t width, height, levels; std::vector<uint8_t> rgba; };
    struct Draw { std::array<float,16> clip; native_renderer::DrawState state; };
    std::vector<Upload> uploads;
    std::vector<Draw> draws;
    unsigned guestTextureRequests = 0, guestFontCalls = 0;
    unsigned guestMeshDraws = 0, guestMeshSurfaceSelections = 0;
    void noop(uint8_t *, R5900Context *, PS2Runtime *) {}
    void countTextureRequest(uint8_t *, R5900Context *, PS2Runtime *) { ++guestTextureRequests; }
    void countFontCall(uint8_t *, R5900Context *, PS2Runtime *) { ++guestFontCalls; }
    void countMeshDraw(uint8_t *, R5900Context *, PS2Runtime *) { ++guestMeshDraws; }
    void countMeshSurface(uint8_t *, R5900Context *, PS2Runtime *) { ++guestMeshSurfaceSelections; }
}

// Observe the public renderer boundary without creating a GPU or modifying
// product code with test-only taps. GNU ld --wrap uses the platform's
// uint64_t mangling (unsigned long long on Windows, unsigned long on Linux).
#ifdef _WIN32
#define SOTC_TEST_UINT64_MANGLE "y"
#else
#define SOTC_TEST_UINT64_MANGLE "m"
#endif
extern "C" void wrapUploadTexture(uint64_t, uint32_t, uint32_t, const uint8_t *, uint32_t)
    asm("__wrap__ZN15native_renderer13uploadTextureE" SOTC_TEST_UINT64_MANGLE "jjPKhj");
extern "C" bool wrapHasTexture(uint64_t)
    asm("__wrap__ZN15native_renderer10hasTextureE" SOTC_TEST_UINT64_MANGLE);
extern "C" void wrapDraw(uint64_t, const float *, const native_renderer::DrawState &)
    asm("__wrap__ZN15native_renderer4drawE" SOTC_TEST_UINT64_MANGLE "PKfRKNS_9DrawStateE");
#undef SOTC_TEST_UINT64_MANGLE

extern "C" void wrapUploadTexture(uint64_t id, uint32_t w, uint32_t h, const uint8_t *pixels, uint32_t levels) {
    uploads.push_back({id,w,h,levels,std::vector<uint8_t>(pixels,pixels+size_t(w)*h*4u)});
}
extern "C" bool wrapHasTexture(uint64_t id) {
    return std::any_of(uploads.begin(),uploads.end(),[id](const auto &u){return u.id==id;});
}
extern "C" void wrapDraw(uint64_t, const float *clip, const native_renderer::DrawState &state) {
    Draw &draw = draws.emplace_back();
    std::copy_n(clip, draw.clip.size(), draw.clip.begin());
    draw.state = state;
}

int main() {
    using namespace sotc_native;
    std::vector<uint8_t> ram(PS2_RAM_SIZE);g_ram=ram.data();
    R5900Context ctx{};g_frame=0;ps2_stats::vif1Chains.store(0);
    auto put32=[&](uint32_t at,uint32_t value){std::memcpy(ram.data()+at,&value,4);};
    auto put64=[&](uint32_t at,uint64_t value){std::memcpy(ram.data()+at,&value,8);};
    auto matrix=[&](uint32_t at,const std::array<float,16> &m){std::memcpy(ram.data()+at,m.data(),64);};

    // A black square fan in the off-screen 256x256 boss buffer. In the old
    // path glEndHook discarded it; affected models kept placeholder colours.
    constexpr uint32_t start=0x3000;
    uint32_t q=start+0x20;
    auto reg=[&](uint32_t name,uint64_t value){put64(q,value);put32(q+8,name);q+=16;};
    auto xy=[](unsigned x,unsigned y){return uint64_t((1920u+x)*16u)|uint64_t((1920u+y)*16u)<<16;};
    reg(0,5);reg(1,0x80000000u); // fan, black at PS2 alpha 0x80
    reg(5,xy(128,128));reg(5,xy(32,32));reg(5,xy(224,32));
    reg(5,xy(224,224));reg(5,xy(32,224));reg(5,xy(32,32));
    put32(0x1186398,start);put32(0x1186394,q);
    g_glEnd=noop;SET_GPR_U32(&ctx,31,0x01085700u);
    glEndHook(ram.data(),&ctx,nullptr);
    check(uploads.size()==1,"boss fan reaches a host texture instead of being discarded");
    if (!uploads.empty()) {
        const auto &u=uploads.back();
        check(u.width==256 && u.height==256 && u.levels==1,"boss mask uses the game's buffer dimensions and no mip chain");
        auto at=[&](unsigned x,unsigned y,unsigned c){return u.rgba[(y*256u+x)*4u+c];};
        check(at(128,128,3)==128 && at(0,0,3)==0,"mask interior is opaque black and exterior transparent");
        check(std::all_of(u.rgba.begin(),u.rgba.end(),[i=size_t(0)](uint8_t c) mutable{return (++i%4u)==0u || c==0;}),"mask never samples placeholder rainbow RGB");
        glEndHook(ram.data(),&ctx,nullptr);
        check(uploads.size()==1,"unchanged mask reuses its texture");
        put64(start+0x20u+3u*16u,xy(64,32));
        const auto before=u.rgba;
        glEndHook(ram.data(),&ctx,nullptr);
        check(uploads.size()==2 && uploads[0].id!=uploads[1].id && before!=uploads[1].rgba,"fan animation refreshes a separate texture slot");
    }

    // A mesh grid whose view differs from the world's view. This models the
    // coordinate-space distinction of death tendrils, without game assets.
    constexpr uint32_t camera=0x5000,object=0x7000,buffer=0x8000;
    std::array<float,16> projection={2,0,0,0,0,3,0,0,0,0,4,0,0,0,0,1};
    std::array<float,16> view={1,0,0,0,0,1,0,0,0,0,1,0,3,4,5,1};
    std::array<float,16> world={1,0,0,0,0,1,0,0,0,0,1,0,100,200,-300,1};
    std::array<float,16> expected={2,0,0,0,0,3,0,0,0,0,4,0,6,12,20,1};
    matrix(camera+0x40,projection);matrix(camera+0x5a0,world);matrix(buffer+0x40,view);
    ram[object+8]='#';put32(object+0x20,buffer);put32(object+0x28,2);put32(object+0x2c,2);
    g_cameraContext=camera;g_meshDisp=noop;g_requested=0;g_layers={18};g_haveViewLights=false;
    native_renderer::tuning().fastHooks=false;SET_GPR_U32(&ctx,4,object);
    meshDispHook(ram.data(),&ctx,nullptr);
    check(draws.size()==1 && draws.back().clip==expected,"meshDisp draws the grid by projection times its own view");
    world=expected;world[12]=std::nextafter(world[12],100.0f);matrix(camera+0x5a0,world);
    meshDispHook(ram.data(),&ctx,nullptr);
    check(draws.size()==2 && draws.back().clip==world,"equivalent cape view preserves the body's exact camera bits");

    // spriteDrawSprite writes ALPHA_1 with 0x80 in FIX even when C = As.
    // Exercise the real GS register assembler and the renderer draw boundary.
    constexpr uint32_t textureHeader = 0x9000u, spriteLayer = 26u;
    put32(textureHeader, 0x324F544Eu);
    put32(textureHeader + 0x14u, 0xA0u);
    put32(textureHeader + 0x1Cu, 1u << 12u); // one 1x1 PSMCT32 mip level
    put32(textureHeader + 0xA0u, 0x80808080u);
    using native_renderer::Blend;
    struct SpriteCase {
        uint64_t alpha;
        uint64_t prim;
        Blend blend;
        uint8_t vertexAlpha;
        const char *message;
    };
    const SpriteCase cases[] = {
        {0x8000000042u, 0x56u, Blend::Subtract, 0x30u, "textured sprite ALPHA 0x42 uses source-alpha subtraction"},
        {0x8000000042u, 0x46u, Blend::Subtract, 0x30u, "untextured sprite ALPHA 0x42 uses source-alpha subtraction"},
        {0x8000000044u, 0x46u, Blend::Normal, 0x30u, "sprite ALPHA 0x44 keeps normal blending"},
        {0x8000000048u, 0x46u, Blend::Additive, 0x30u, "sprite ALPHA 0x48 keeps additive blending"},
        {0x8000000054u, 0x46u, Blend::Normal, 0x30u, "sprite ALPHA 0x54 keeps its existing blend fallback"},
        {0x4000000064u, 0x46u, Blend::Normal, 0x40u, "sprite ALPHA 0x64 keeps fixed-factor blending"},
        {0x8000000042u, 0x06u, Blend::Opaque, 0x30u, "sprite with ABE clear remains opaque"},
    };
    bool spriteVerticesPreserved = true;
    for (const SpriteCase &sprite : cases) {
        g_2d = {};
        const bool textured = (sprite.prim & 0x10u) != 0;
        g_requested = textured ? textureHeader : 0u;
        const auto write = [&](uint32_t address, uint64_t value) { feed2DAtLayer(address, value, spriteLayer, 0u); };
        write(0x00u, sprite.prim);
        write(0x42u, sprite.alpha);
        write(0x01u, 0x3F80000030306090u);
        write(0x05u, xy(48, 48));
        write(0x05u, xy(96, 96));
        spriteVerticesPreserved &= g_2d.batch.size() == 6 &&
            std::all_of(g_2d.batch.begin(), g_2d.batch.end(), [&](const native_renderer::Vertex &v) {
                return v.r == 0x90u && v.g == 0x60u && v.b == 0x30u && v.a == sprite.vertexAlpha;
            });
        const size_t before = draws.size();
        flush2D();
        check(draws.size() == before + 1 && draws.back().state.blend == sprite.blend &&
              draws.back().state.screen && draws.back().state.order == spriteLayer &&
              (draws.back().state.texture != 0) == textured, sprite.message);
    }
    check(spriteVerticesPreserved, "sprite expansion preserves vertex RGB, source alpha and fixed alpha");

    // The guest stretches the draw buffer to scanout in 50 Hz mode. Sprite
    // coordinates and fixed alpha still come from the original GS writes.
    auto runtime = std::make_unique<PS2Runtime>();
    auto paths = PS2Runtime::getIoPaths();
    paths.elfPath = "SCES_533.26";
    PS2Runtime::setIoPaths(paths);
    g_palNativeCompare = true;
    g_palNativePreview = true;
    g_gsReg = noop;
    g_requested = 0u;
    put32(kPalCurrentLayer, 27u);
    put32(kPalLayerCount, 32u);
    constexpr uint32_t palTestHeader = 0xA000u, palTestSurface = 0xB000u;
    put64(palTestSurface + 0x18u, (1ull << 6u) | (1ull << 15u));
    check(surfaceLayer(palTestHeader, palTestSurface, false) == 22u,
          "PAL layer 22 precedes the ordinary bit-15 effect layer");
    put64(palTestSurface + 0x18u, (1ull << 6u) | (1ull << 14u));
    check(surfaceLayer(palTestHeader, palTestSurface, false) == 1u,
          "PAL background layer precedes layer 22");
    g_palNativePreview = false;
    put64(palTestSurface + 0x18u, (1ull << 6u) | (1ull << 15u));
    check(surfaceLayer(palTestHeader, palTestSurface, false) == 18u,
          "USA and the legacy comparison keep their original layer rules");
    g_palNativePreview = true;

    constexpr uint32_t palMeshBuffer = 0xC000u, palMeshTextures = 0xD000u, palMeshResource = 0xE000u;
    put32(object + 0x24u, palMeshBuffer);
    put32(object + 0x30u, 1u);
    auto palMeshView = view, palMeshClip = expected;
    palMeshView[12] = 12.0f;
    palMeshClip[12] = 24.0f;
    matrix(palMeshBuffer + 0x40u, palMeshView);
    put32(palMeshBuffer + 0x24u, 0x7Du << 15u); // textured, alpha-blended
    put32(kPalCurrentLayer, 3u);
    put32(palTestHeader + 0x40u, palMeshTextures);
    put32(palTestHeader + 0x44u, 1u);
    put32(palTestHeader + 0x50u, palTestSurface);
    put32(palTestHeader + 0x54u, 1u);
    put32(palTestSurface + 0x1Cu, 1u); // one texture, index 0
    put32(palTestSurface + 0x60u, 0x48u);
    put32(palTestSurface + 0x68u, 0x42u); // additive ALPHA_1
    put32(palTestSurface + 0x70u, 5u);
    put32(palTestSurface + 0x78u, 0x08u); // CLAMP_1 on both axes
    put32(palMeshTextures + 0x10u, palMeshResource);
    put32(palMeshResource + 0x20u, textureHeader);
    put32(textureHeader + 0x80u, 5u); // alpha GEQUAL
    put32(textureHeader + 0x84u, 64u);
    put32(textureHeader + 0x88u, 1u); // FB_ONLY
    ctx.pc = kPalMeshSetSurface;
    SET_GPR_U32(&ctx, 31, kPalMeshSetSurfaceReturn);
    SET_GPR_U32(&ctx, 4, palTestHeader);
    SET_GPR_U32(&ctx, 5, 0u);
    g_palMeshSetSurface = countMeshSurface;
    palMeshSetSurfaceHook(ram.data(), &ctx, runtime.get());
    g_requested = 0u; // the guest can reuse a surface without a texture request
    g_meshDisp = countMeshDraw;
    SET_GPR_U32(&ctx, 4, object);
    SET_GPR_U32(&ctx, 31, kPalClothMeshReturn);
    ctx.pc = kPalMeshDisp;
    const size_t beforeCloth = draws.size();
    meshDispHook(ram.data(), &ctx, runtime.get());
    check(guestMeshSurfaceSelections == 1u && guestMeshDraws == 1u &&
          draws.size() == beforeCloth + 1u && draws.back().clip == palMeshClip && draws.back().state.order == 3u,
          "PAL cloth follows the current grid buffer and SDK layer and preserves the original calls");
    check(draws.size() == beforeCloth + 1u && draws.back().state.texture != 0u &&
          draws.back().state.blend == Blend::Additive && draws.back().state.clamp == 3u &&
          draws.back().state.framebufferOnlyAlphaFail && draws.back().state.alphaReference == 64u &&
          !draws.back().state.fogged,
          "PAL cloth captures the selected surface when the guest reuses its texture and applies zFog once");

    put32(kPalCurrentLayer, 18u);
    SET_GPR_U32(&ctx, 31, kPalTendrilMeshReturn);
    meshDispHook(ram.data(), &ctx, runtime.get());
    check(draws.size() == beforeCloth + 2u && draws.back().state.order == 18u &&
          draws.back().state.blend == Blend::Normal && draws.back().state.framebufferOnlyAlphaFail &&
          draws.back().state.noDepthWrite,
          "PAL tendrils retain depth testing and use the original framebuffer-only writes");

    put32(object + 0x24u, PS2_RAM_SIZE - 0x40u);
    meshDispHook(ram.data(), &ctx, runtime.get());
    put32(object + 0x24u, palMeshBuffer);
    put32(object + 0x30u, 2u);
    meshDispHook(ram.data(), &ctx, runtime.get());
    put32(object + 0x30u, 1u);
    put32(kPalCurrentLayer, 12u);
    meshDispHook(ram.data(), &ctx, runtime.get());
    put32(kPalCurrentLayer, 27u);
    ctx.pc = kPalMeshDisp + 0x20u;
    meshDispHook(ram.data(), &ctx, runtime.get());
    check(draws.size() == beforeCloth + 2u && guestMeshDraws == 6u,
          "PAL mesh skips invalid, reflected and resumed draws while still running the original guest");

    constexpr uint32_t shadowChain = 0xF000u, shadowRet = 0xF100u;
    constexpr uint32_t shadowModel = 0xF300u, shadowRef = 0xF400u, shadowBatch = 0xF500u;
    const std::array<float, 16> identity = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const std::array<float, 9> shadowTriangle = {0, 0, 2, 1, 0, 2, 0, 1, 2};
    put32(shadowChain, 0x20000003u); // NEXT and three light rows
    put32(shadowChain + 4u, shadowRet);
    put32(shadowChain + 0x3Cu, 0x3F800000u); // extrude along camera Z (+1)
    put32(shadowRet, 0x60000005u); // RET, one rigid matrix
    matrix(shadowRet + 0x10u, identity);
    put32(shadowModel + 0x1Cu, shadowRef);
    put32(shadowRef, 0x30000003u); // REF
    put32(shadowRef + 4u, shadowBatch);
    put32(shadowBatch, 0x68030001u); // UNPACK V3-32 positions
    std::memcpy(ram.data() + shadowBatch + 4u, shadowTriangle.data(), sizeof(shadowTriangle));
    put32(shadowBatch + 40u, 0x17000000u); // MSCNT
    put32(kPalShadowPending, 1u);
    ctx.pc = kPalShadowDisp;
    SET_GPR_U32(&ctx, 4, shadowChain);
    SET_GPR_U32(&ctx, 5, shadowModel);
    SET_GPR_U32(&ctx, 10, 0u);
    g_shadowDisp = countMeshDraw;
    const size_t beforeShadow = draws.size();
    const unsigned beforeShadowGuest = guestMeshDraws;
    shadowDispHook(ram.data(), &ctx, runtime.get());
    check(draws.size() == beforeShadow + 1u && g_volume.size() == 24u &&
          draws.back().clip == projection && draws.back().state.shadowVolume && draws.back().state.order == 7u,
          "PAL rigid shadows use the guest projection and layer 7 volume pass");

    put32(shadowRet, 0x60000008u); // RET, two palette matrices
    put32(shadowRet + 0xCu, 0x6C080000u);
    matrix(shadowRet + 0x50u, identity);
    put32(shadowRef, 0x30000006u);
    put32(shadowBatch + 40u, 0x6C030002u); // UNPACK V4-32 skin indices and weights
    for (uint32_t offset : {44u, 60u, 76u})
        put32(shadowBatch + offset, 0x3F400000u); // matrix 0, weight 0.75
    put32(shadowBatch + 92u, 0x17000000u);
    SET_GPR_U32(&ctx, 10, 1u);
    shadowDispHook(ram.data(), &ctx, runtime.get());
    check(draws.size() == beforeShadow + 2u && g_volume.size() == 24u && draws.back().state.shadowVolume,
          "PAL skinned shadows decode the palette and vertex weights");

    put32(kPalShadowPending, 0u);
    shadowDispHook(ram.data(), &ctx, runtime.get());
    put32(kPalShadowPending, 1u);
    put32(kPalShadowDebug, 1u);
    shadowDispHook(ram.data(), &ctx, runtime.get());
    put32(kPalShadowDebug, 0u);
    put32(shadowRef + 4u, PS2_RAM_SIZE - 0x20u);
    shadowDispHook(ram.data(), &ctx, runtime.get());
    put32(shadowRef + 4u, shadowBatch);
    ctx.pc = kPalShadowDisp + 0x20u;
    shadowDispHook(ram.data(), &ctx, runtime.get());
    check(draws.size() == beforeShadow + 2u && guestMeshDraws == beforeShadowGuest + 6u,
          "PAL inactive, debug, invalid and resumed shadows run the guest without drawing another native volume");

    struct PalMode {
        uint32_t videoMode, displayHeight, drawHeight, barHeight, fixedAlpha;
        const char *viewportMessage;
        const char *spriteMessage;
    };
    const PalMode palModes[] = {
        {3u, 512u, 416u, 64u, 128u, "PAL 50 Hz uses 512×416 draw and 512×512 display",
         "PAL 50 Hz bars preserve the guest's bounds and alpha across the display stretch"},
        {2u, 448u, 448u, 45u, 64u, "PAL 60 Hz uses 512×448 for draw and display",
         "PAL 60 Hz bars follow the guest's changed height and alpha"},
    };
    const auto gsVertex = [](uint32_t x, uint32_t y) {
        return uint64_t(x * 16u) | (uint64_t(y * 16u) << 16) | 0xFFFFFFFF00000000ull;
    };
    const auto vertexY = [](const native_renderer::Vertex &a, const native_renderer::Vertex &b) {
        return a.y < b.y;
    };
    for (const PalMode &mode : palModes) {
        runtime->eeScheduler().setGsVideoMode(mode.videoMode);
        put32(kPalDisplayWidth, 512u);
        put32(kPalDisplayWidth + 4u, mode.displayHeight);
        put32(kPalDrawWidth, 512u);
        put32(kPalDrawWidth + 4u, mode.drawHeight);
        samplePalViewport(*runtime);
        check(runtime->eeScheduler().palVideoMode() == (mode.videoMode == 3u) &&
              g_palViewport.width == 512u && g_palViewport.height == mode.displayHeight &&
              g_palViewport.drawWidth == 512u && g_palViewport.drawHeight == mode.drawHeight,
              mode.viewportMessage);

        g_2d = {};
        const auto writePal = [&](uint32_t address, uint64_t value) {
            SET_GPR_U32(&ctx, 31, 0x01085900u);  // drawDemoBar register write
            SET_GPR_U32(&ctx, 4, address);
            SET_GPR_U64(&ctx, 5, value);
            palPreviewGsRegHook(ram.data(), &ctx, runtime.get());
        };
        writePal(0x00u, 0x146u);
        writePal(0x42u, (uint64_t(mode.fixedAlpha) << 32) | 0x64u);
        writePal(0x01u, 0x3F80000080000000ull);
        const uint32_t top = 2048u - mode.drawHeight / 2u, bottom = 2048u + mode.drawHeight / 2u;
        writePal(0x04u, gsVertex(1792u, top));
        writePal(0x04u, gsVertex(2304u, top + mode.barHeight));
        writePal(0x04u, gsVertex(1792u, bottom - mode.barHeight));
        writePal(0x04u, gsVertex(2304u, bottom));

        const auto &vertices = g_2d.batch;
        bool correctBounds = false;
        if (vertices.size() == 12u) {
            const auto topY = std::minmax_element(vertices.begin(), vertices.begin() + 6, vertexY);
            const auto bottomY = std::minmax_element(vertices.begin() + 6, vertices.end(), vertexY);
            const float inner = 1.0f - 2.0f * mode.barHeight / mode.drawHeight;
            correctBounds = topY.second->y == 1.0f && std::fabs(topY.first->y - inner) < 1e-6f &&
                            bottomY.first->y == -1.0f && std::fabs(bottomY.second->y + inner) < 1e-6f &&
                            std::all_of(vertices.begin(), vertices.end(), [&](const native_renderer::Vertex &v) {
                                return std::fabs(v.x) == 1.0f && v.r == 0u && v.g == 0u && v.b == 0u &&
                                       v.a == mode.fixedAlpha;
                            });
        }
        const size_t before = draws.size();
        flush2D();
        check(correctBounds && draws.size() == before + 1u && draws.back().state.screen &&
              draws.back().state.order == 27u && draws.back().state.blend == Blend::Normal,
              mode.spriteMessage);
    }

    constexpr uint32_t spriteResource = 0xC000u;
    put32(spriteResource + 0x20u, textureHeader);
    g_texTransRequest = countTextureRequest;
    auto requestTexture = [&](uint32_t resource) {
        SET_GPR_U32(&ctx, 4, resource);
        palPreviewTexTransRequestHook(ram.data(), &ctx, runtime.get());
    };
    requestTexture(spriteResource);
    check(g_requested == textureHeader, "PAL preview keeps the requested NTO2 texture");
    requestTexture(PS2_RAM_SIZE - 0x20u);
    check(g_requested == 0u, "PAL preview clears an out-of-range texture binding");
    requestTexture(spriteResource);
    check(guestTextureRequests == 3u, "PAL texture requests still reach the guest function");

    auto drawPalSprite = [&](uint32_t caller, uint32_t layer, uint32_t prim) {
        g_2d = {};
        put32(kPalCurrentLayer, layer);
        const auto write = [&](uint32_t reg, uint64_t value) {
            SET_GPR_U32(&ctx, 31, caller);
            SET_GPR_U32(&ctx, 4, reg);
            SET_GPR_U64(&ctx, 5, value);
            palPreviewGsRegHook(ram.data(), &ctx, runtime.get());
        };
        write(0x00u, prim);
        write(0x01u, 0x3F80000080808080ull);
        write(0x05u, gsVertex(1920u, 1920u));
        write(0x05u, gsVertex(2176u, 2176u));
        flush2D();
    };
    const size_t beforePalMenu = draws.size();
    drawPalSprite(kPalPreviewUi[0].start + 4u, 25u, 0x116u);
    check(draws.size() == beforePalMenu + 1u && draws.back().state.texture != 0u,
          "PAL title sprite reuses the selected texture on the visible layer");
    drawPalSprite(kPalPreviewUi[0].start + 4u, 12u, 0x116u);
    check(draws.size() == beforePalMenu + 1u, "PAL preview leaves offscreen sprite layers to the GS");
    drawPalSprite(kPalPreviewUi[1].start + 4u, 25u, 0x106u);
    check(draws.size() == beforePalMenu + 2u && draws.back().state.texture == 0u,
          "PAL title backdrop emits its original untextured sprite");
    const size_t beforePalCaption = draws.size();
    drawPalSprite(0x0135C4C0u, 28u, 0x156u);
    check(draws.size() == beforePalCaption + 1u && draws.back().state.texture != 0u &&
          draws.back().state.order == 28u && draws.back().state.blend == Blend::Normal,
          "PAL opening captions use the guest texture, normal blend and layer 28");
    drawPalSprite(0x01406728u, 25u, 0x46u);
    drawPalSprite(0x0114D6FCu, 30u, 0x46u);
    check(draws.size() == beforePalCaption + 3u && draws[beforePalCaption + 1u].state.order == 25u &&
          draws.back().state.order == 30u, "PAL grip HUD and menu sprites retain their display-list order");

    // kInit uploads packed 4-bit font pages before kPrintf sends glyph quads.
    constexpr uint32_t fontPixels = 0x10000u, glyphPacket = 0x18000u;
    put32(fontPixels, 0x21u);
    put32(kPalFontPalettes + 64u + 4u, 0x60D0E0F0u);
    put32(kPalFontPalettes + 64u + 8u, 0x30403020u);
    g_palFontUpload = g_palChainTailCurrent = countFontCall;
    ctx.pc = kPalFontUpload;
    SET_GPR_U32(&ctx, 31, kPalFontUploadReturn);
    SET_GPR_U32(&ctx, 4, fontPixels);
    SET_GPR_U32(&ctx, 5, 0x400u);
    SET_GPR_U32(&ctx, 6, 256u);
    SET_GPR_U32(&ctx, 7, 256u);
    SET_GPR_U32(&ctx, 8, 0x2Cu);
    palFontUploadHook(ram.data(), &ctx, runtime.get());
    put32(fontPixels, 0u); // The guest may free the transfer's source now.
    SET_GPR_U32(&ctx, 31, kPalGlyphColorReturn);
    SET_GPR_U32(&ctx, 4, 0x01u);
    SET_GPR_U64(&ctx, 5, 0x3F8000007F8090A0ull);
    palPreviewGsRegHook(ram.data(), &ctx, runtime.get());

    put32(glyphPacket, 0x60000004u);
    put64(glyphPacket + 0x10u, 0x6400000000008001ull);
    put64(glyphPacket + 0x18u, 0x424260u);
    put64(glyphPacket + 0x20u, 0x10056u);
    put64(glyphPacket + 0x28u, 0x2007F72622C10400ull);
    put64(glyphPacket + 0x30u, 0u);
    put64(glyphPacket + 0x38u, gsVertex(2030u, 2030u));
    put64(glyphPacket + 0x40u, 0x3E8000003F000000ull);
    put64(glyphPacket + 0x48u, gsVertex(2046u, 2046u));
    ctx.pc = kPalChainTailCurrent;
    SET_GPR_U32(&ctx, 31, kPalGlyphPacketReturn);
    SET_GPR_U32(&ctx, 4, glyphPacket);
    put32(kPalCurrentLayer, 30u);
    const size_t beforeFont = draws.size(), beforeFontUpload = uploads.size();
    palFontChainHook(ram.data(), &ctx, runtime.get());
    check(g_2d.batch.size() == 6u && g_2d.batch.back().a == 0x7Fu &&
          g_2d.batch.back().u == 0.0f && g_2d.batch.back().v == 0.25f && g_requested == textureHeader,
          "PAL glyph sprites preserve the supplied texture coordinates and color without replacing the sprite binding");
    flush2D();
    const std::vector<uint8_t> fontColors = {0xF0u, 0xE0u, 0xD0u, 0x60u, 0x20u, 0x30u, 0x40u, 0x30u};
    check(uploads.size() == beforeFontUpload + 1u && uploads.back().width == 256u && uploads.back().height == 256u &&
          std::equal(fontColors.begin(), fontColors.end(), uploads.back().rgba.begin()) &&
          draws.size() == beforeFont + 1u && draws.back().state.texture == uploads.back().id &&
          draws.back().state.order == 30u, "PAL realtime text uses the uploaded font page and selected palette");
    put32(glyphPacket, 0x60000003u);
    palFontChainHook(ram.data(), &ctx, runtime.get());
    flush2D();
    check(draws.size() == beforeFont + 1u && guestFontCalls == 3u,
          "PAL text hooks preserve guest calls and ignore malformed packet lengths");

    // Sample the guest's fog at the real VIF1 handoff. Inputs are synthetic.
    const auto putFloat = [&](uint32_t at, float value) { std::memcpy(ram.data() + at, &value, sizeof(value)); };
    putFloat(kPalFogFactors, 4.0f);
    putFloat(kPalFogFactors + 4u, 12.0f);
    putFloat(kPalFogFactors + 8u, 200.0f);
    putFloat(kPalFogFactors + 12u, 40.0f);
    putFloat(kPalFogFactors + 16u, 0.5f);
    put32(kPalFogColour, 0x12340040u);
    put32(kPalFogColour + 4u, 128u);
    put32(kPalFogColour + 8u, 255u);
    native_renderer::tuning().vertexFog = true;
    native_renderer::tuning().vertexFogAmount = 1.0f;
    g_fog = {};
    g_modelDraws = 1u;
    finishPalPreviewDrawsAtKick();
    check(g_fog.vertexFog && g_fog.base + g_fog.scale / 4.0f == 200.0f &&
          g_fog.base + g_fog.scale / 12.0f == 40.0f &&
          g_fog.colour[0] == 64.0f / 255.0f && g_fog.colour[1] == 128.0f / 255.0f && g_fog.colour[2] == 1.0f,
          "PAL VIF1 handoff samples guest fog endpoints and normalizes the RGB bytes");

    constexpr uint32_t palCamera = 0xD000u;
    g_cameraContext = palCamera;
    putFloat(palCamera + 0x4C8u, 242.5f);
    putFloat(palCamera + 0x4D8u, 834987.0f);
    put32(kPalBloomParams, 350u);
    put32(kPalBloomParams + 0x3Cu, 255u);
    put32(kPalBloomParams + 0x40u, 192u);
    put32(kPalBloomParams + 0x44u, 128u);
    put32(kPalBloomParams + 0x98u, 118u);
    put32(kPalBloomParams + 0xACu, 175u);
    put32(kPalBloomParams + 0xB0u, 171u);
    put32(kPalBloomParams + 0xB4u, 165u);
    put32(kPalBloomParams + 0xB8u, 96u);
    native_renderer::tuning().bloom = true;
    native_renderer::tuning().bloomStrength = 1.0f;
    SET_GPR_U32(&ctx, 31, kPalBloomBegin + 8u);
    put32(kPalCurrentLayer, 19u);
    palPreviewGsRegHook(ram.data(), &ctx, runtime.get());
    check(!g_bloomRan, "PAL bloom waits for its layer 20 display list");
    put32(kPalCurrentLayer, 20u);
    palPreviewGsRegHook(ram.data(), &ctx, runtime.get());
    finishPalPreviewDrawsAtKick();
    check(g_palBloom.enabled && g_palBloom.order == 20u && g_palBloom.threshold == 350.0f &&
          g_palBloom.zA == 242.5f && g_palBloom.zB == 834987.0f &&
          g_palBloom.maskColor[0] == 1.0f && g_palBloom.maskColor[1] == 192.0f / 255.0f &&
          g_palBloom.maskColor[2] == 128.0f / 255.0f && g_palBloom.color[0] == 175.0f / 128.0f &&
          g_palBloom.color[1] == 171.0f / 128.0f && g_palBloom.color[2] == 165.0f / 128.0f &&
          g_palBloom.color[3] == 96.0f / 128.0f && g_palBloom.temporal == 118.0f / 128.0f,
          "PAL bloom uses the guest depth, mask, tint, strength and history at the VIF1 handoff");
    put32(kPalBloomParams + 0x98u, 0u);
    finishPalPreviewDrawsAtKick();
    check(g_palBloom.enabled && g_palBloom.temporal == 0.0f, "PAL skips bloom history at zero temporal alpha");
    native_renderer::tuning().bloom = false;
    finishPalPreviewDrawsAtKick();
    check(!g_palBloom.enabled, "PAL bloom respects the native effects setting");
    native_renderer::tuning().bloom = true;
    finishPalPreviewDrawsAtKick();
    check(g_palBloom.enabled, "PAL bloom can be reenabled before the next frame");
    ps2_stats::vif1Chains.fetch_add(1u, std::memory_order_relaxed);
    syncFrame(ram.data(), runtime.get());
    check(!g_bloomRan && !g_palBloom.enabled, "PAL bloom does not carry into a new frame without a guest pass");
    return failures ? 1 : 0;
}
