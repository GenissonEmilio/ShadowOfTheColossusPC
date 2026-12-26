// Synthetic VIF/material integration fixture. No game bytes, assets, save or GPU.
#ifndef SOTC_NATIVE_TEST_SOURCE
#define SOTC_NATIVE_TEST_SOURCE "../../game/overrides/sotc_native.cpp"
#endif
#include SOTC_NATIVE_TEST_SOURCE
#include <array>
#include <map>

extern const uint32_t g_ps2RecompiledFunctionTableBase = 0;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = 0x10000;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = 0x4000;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[0x4000] = {};

namespace {
    struct CapturedMesh {
        std::vector<native_renderer::Vertex> vertices;
        std::vector<native_renderer::SkinVertex> skin;
        std::vector<uint32_t> indices;
    };
    struct CapturedDraw {
        uint64_t mesh;
        std::array<float,16> transform;
        native_renderer::DrawState state;
        float nearClip;
    };
    std::map<uint64_t,CapturedMesh> meshes;
    std::vector<CapturedDraw> draws;
    std::vector<native_renderer::Vertex> frameVertices;
    std::vector<uint32_t> frameIndices;
    std::vector<float> palette;
    bool useGpu = false;
    unsigned failures = 0, checks = 0;
    void check(bool ok, const char *message) {
        ++checks;
        if (!ok) { ++failures; std::fprintf(stderr,"FAIL: %s\n",message); }
    }
    bool near(float a,float b) { return std::fabs(a-b)<0.0001f; }
    void originalModel(uint8_t *,R5900Context *,PS2Runtime *) {}
    constexpr uint32_t instance=0x1000, object=0x2000, header=0x3000;
    constexpr uint32_t surface=0x4000, packets=0x5000, data=0x6000;
    constexpr uint32_t own=0x8000, ret=0x9000, camera=0xa000, matrix=0xb000;
    constexpr uint32_t textureTable=0xc000, textureObjects=0xc100, textureHeaders=0xd000;
    const std::array<float,16> identity={1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    const std::array<float,16> bone={2,0,0,0, 0,3,0,0, 0,0,4,0, 10,20,30,1};
    // All coordinates and weights below are deliberately invented.
    const float positions[3][3]={{1,2,3},{2,2,3},{1,3,3}};
    const int16_t normals[3][4]={{0,0,4096,0},{0,0,4096,0},{0,0,4096,0}};
    const int16_t uv[3][4]={{0,0,2048,1024},{4096,0,3072,1024},{0,4096,2048,3072}};
    const float weights[3][4]={{0,0,0,0},{0.25f,1.75f,0,0},{1,0,0,0}};
    std::vector<uint8_t> ram(PS2_RAM_SIZE);
    template<class T> void put(uint32_t at,const T &value) { std::memcpy(ram.data()+at,&value,sizeof(value)); }
    template<class T> void append(std::vector<uint8_t> &out,const T &value) {
        const auto *p=reinterpret_cast<const uint8_t *>(&value);out.insert(out.end(),p,p+sizeof(value));
    }
    template<class T> void unpack(std::vector<uint8_t> &out,uint32_t command,uint32_t field,const T &payload) {
        append(out,(command<<24)|(3u<<16)|field);append(out,payload);
        while(out.size()%4)out.push_back(0);
    }
    uint32_t packet(bool skin,bool separateUv,bool signedWeight=false) {
        std::vector<uint8_t> bytes;
        append(bytes,0x01000606u); // STCYCL; parser consumes the following UNPACKs.
        unpack(bytes,0x68,1,positions);
        if(skin || separateUv) unpack(bytes,0x6d,2,normals);
        else {
            // Rigid lit packets carry a float normal beside packed ST1/ST2.
            const float floatNormals[3][3]={{0,0,1},{0,0,1},{0,0,1}};
            unpack(bytes,0x68,2,floatNormals);
        }
        if(separateUv) {
            const int16_t st[3][2]={{0,0},{4096,0},{0,4096}};
            unpack(bytes,0x65,3,st);
        } else unpack(bytes,0x6d,3,uv);
        const uint8_t colours[3][4]={{128,128,128,128},{128,128,128,128},{128,128,128,128}};
        unpack(bytes,0x6e,4,colours);
        if(skin) {
            std::array<std::array<uint32_t,4>,3> packed{};
            for(unsigned i=0;i<3;++i) {
                std::memcpy(packed[i].data(),weights[i],12);
                packed[i][3]=i==1 ? 2u:1u;
            }
            if (signedWeight) {
                const float negativeRootInfluence[3] = {-0.125f, 1.75f, 1.375f};
                std::memcpy(packed[1].data(), negativeRootInfluence, sizeof(negativeRootInfluence));
                packed[1][3] = 3;
            }
            unpack(bytes,0x6c,5,packed);
        }
        append(bytes,0x17000000u); // MSCNT ends the batch.
        std::memcpy(ram.data()+data,bytes.data(),bytes.size());
        return static_cast<uint32_t>(bytes.size());
    }
    void setup(bool skin,bool two,bool fast,bool gpu) {
        std::fill(ram.begin(),ram.end(),0);
        meshes.clear();draws.clear();frameVertices.clear();frameIndices.clear();palette.clear();useGpu=gpu;
        using namespace sotc_native;
        clearPendingSkin();
        g_ram=ram.data();g_frame=0;ps2_stats::vif1Chains.store(0);
        g_cameraContext=camera;g_layers={2};g_modelDisp=originalModel;g_skinnedDraws=0;
        g_skinnedPackets.clear();g_skinnedIds={};g_litPackets={};g_packetMemo={};g_skinnedPacketBytes=0;
        auto &t=native_renderer::tuning();t.fastHooks=fast;t.gpuSkinning=gpu;t.asyncBuilds=false;
        t.ps2Lists=true;t.modelDetail=0;t.packetQuickCheck=false;
        put(instance,object);put(instance+12,own);put(object+32,header);
        put(header+0x18,1u);put(header+0x1c,1u);put(header+0x50,surface);put(header+0x54,1u);put(header+0x60,packets);
        put(header+0x40,textureTable);put(header+0x44,2u);
        for(unsigned i=0;i<2;++i) {
            const uint32_t obj=textureObjects+i*0x40,nto=textureHeaders+i*0x200;
            put(textureTable+i*0x20+0x10,obj);put(obj+0x20,nto);
            put(nto,0x324f544eu);put(nto+0x14,0x100u);put(nto+0x1c,0x1000u); // one 1x1 RGBA level
            put(nto+0x100,0x80808080u);
            put(nto+0x80,5u);put(nto+0x84,i?193u:37u);put(nto+0x88,1u);put(nto+0x8c,0u);
        }
        put(surface+0x2c,0u);put(surface+0x3c,1u);
        for(auto &memo:g_textureMemo)memo={};
        put(surface+0x1c,two ? 2u:1u);
        // Different pass states make a duplicated first-pass draw fail.
        put(surface+0x60,0x48u);put(surface+0x68,0x42u); // ALPHA_1 additive
        put(surface+0x70,0x42u);put(surface+0x78,0x43u); // ALPHA_2 subtractive
        put(surface+0x80,5u);put(surface+0x88,8u);      // CLAMP_1 both
        put(surface+0x90,1u);put(surface+0x98,9u);      // CLAMP_2 U only
        put(matrix,identity);put(camera+0x40,identity);put(camera+0x5a0,identity);
        put(own,0x2000000fu);put(own+4,ret);put(ret,10u);
        put(ret+8,0x6c080000u); // Eight qwords: two synthetic palette matrices.
        put(ret+12,bone);put(ret+12+64,bone);
        put(packets,packet(skin,!two));put(packets+12,0xffffffffu);put(packets+16,data);
    }
    void verifyCase(const char *label,bool skin,bool two,bool fast,bool gpu,float opacity=1.0f) {
        setup(skin,two,fast,gpu);
        put(instance+0x244,1.0f-opacity);
        std::vector<sotc_native::Strip> decoded;
        sotc_native::readBatches(data,sotc_native::word(packets),decoded);
        check(decoded.size()==1 && decoded.front().size()==3,"one synthetic VIF strip decoded");
        if(decoded.empty())return;
        check(near(decoded[0][0].nz,1),"V4-16 normal survives a separate packed UV field");
        if(two)check(near(decoded[0][0].u2,0.5f)&&near(decoded[0][0].v2,0.25f),"packed ST2 stays distinct from ST1");
        R5900Context ctx{};SET_GPR_U32(&ctx,4,instance);SET_GPR_U32(&ctx,5,matrix);SET_GPR_U32(&ctx,31,0x1234);
        sotc_native::modelDispHook(ram.data(),&ctx,nullptr);
        check(draws.size()==(two?2u:1u),"material emits exactly its required number of passes");
        if(draws.size()!=(two?2u:1u)) {
            std::fprintf(stderr,"CASE: %s, draws=%zu\n",label,draws.size());return;
        }
        check(draws[0].state.framebufferOnlyAlphaFail && draws[0].state.alphaReference==37,"first texture forwards its dynamic GS alpha reference");
        check(near(draws[0].state.opacity,opacity),"first pass retains instance opacity");
        check(draws[0].state.blend==native_renderer::Blend::Additive && draws[0].state.clamp==3,"first pass preserves its blend and clamp");
        if(two) {
            check(draws[1].state.framebufferOnlyAlphaFail && draws[1].state.alphaReference==193,"second texture keeps its independent GS alpha reference");
            check(near(draws[1].state.opacity,opacity),"second pass retains instance opacity");
            check(draws[1].state.blend==native_renderer::Blend::Subtract && draws[1].state.clamp==1,"second pass uses its own blend and clamp");
            check(draws[0].state.writeDepth && !draws[1].state.writeDepth && draws[1].state.overlay,"second pass overlays the first without writing depth");
            check(draws[0].transform==draws[1].transform,"both passes use the same transform");
        }
        for(unsigned pass=0;pass<draws.size();++pass) {
            const auto &draw=draws[pass];const auto found=meshes.find(draw.mesh);
            check(found!=meshes.end(),"each draw references an uploaded mesh");if(found==meshes.end())continue;
            const auto &mesh=found->second;const float expectedU=pass?0.5f:0,expectedV=pass?0.25f:0;
            if(skin&&fast&&gpu) {
                check(!mesh.skin.empty() && draw.state.skinPalette!=0,"GPU path retains skinned mesh and palette");
                if(mesh.skin.empty())continue;const auto &v=mesh.skin[0];
                check(near(v.u,expectedU)&&near(v.v,expectedV),"GPU pass selects the correct UV pair");
                check(near(v.x,1)&&near(v.y,2)&&near(v.z,3)&&near(v.nz,1),"GPU bind pose and normal remain intact");
                check(palette.size()==32 && near(palette[12],10),"GPU palette contains both supplied matrices");
                if(two)check(draw.state.skinPalette==draws[0].state.skinPalette && draw.state.skinPaletteCount==draws[0].state.skinPaletteCount,"GPU passes share the same palette slice");
            } else {
                check(!mesh.vertices.empty(),"CPU/rigid path supplies vertices");if(mesh.vertices.empty())continue;
                const auto &v=mesh.vertices[0];
                check(near(v.u,expectedU)&&near(v.v,expectedV),"CPU/rigid pass selects the correct UV pair");
                check(near(v.x,skin?12:1)&&near(v.y,skin?26:2)&&near(v.z,skin?42:3),"CPU pose/rigid positions match synthetic matrix arithmetic");
                check(near(v.nz,skin?4:1),"CPU pose/rigid normal stays separate from UV data");
                check(draw.state.skinPalette==0,"CPU and rigid draws do not request a GPU palette");
            }
        }
    }
    void verifySignedSkinWeight(bool fast, bool gpu)
    {
        setup(true, false, fast, gpu);
        put(packets, packet(true, true, true));
        auto secondBone = bone;
        secondBone[12] = 30.0f;
        put(ret + 12 + 64, secondBone);

        R5900Context ctx{};
        SET_GPR_U32(&ctx, 4, instance);
        SET_GPR_U32(&ctx, 5, matrix);
        SET_GPR_U32(&ctx, 31, 0x1234);
        sotc_native::modelDispHook(ram.data(), &ctx, nullptr);
        check(draws.size() == 1, "signed skin influence keeps the mesh drawable");
        if (draws.size() != 1)
            return;
        const auto mesh = meshes.find(draws.front().mesh);
        check(mesh != meshes.end(), "signed skin influence keeps the mesh upload");
        if (mesh == meshes.end())
            return;

        if (gpu) {
            const auto &skin = mesh->second.skin;
            check(skin.size() == 3, "signed skin influence keeps all GPU vertices");
            if (skin.size() == 3)
                check(near(skin[1].bone[0], 0.0f) && near(skin[1].weight[0], -0.125f),
                      "GPU bind pose preserves the negative influence on matrix zero");
        } else {
            const auto &vertices = mesh->second.vertices;
            check(vertices.size() == 3, "signed skin influence keeps all CPU vertices");
            if (vertices.size() == 3)
                check(near(vertices[1].x, 36.5f) && near(vertices[1].y, 26.0f) && near(vertices[1].z, 42.0f),
                      "CPU pose applies the signed weight without adding a full matrix contribution");
        }
    }
    void verifyTitleFog()
    {
        setup(false, false, true, false);
        using namespace sotc_native;
        const auto previousGsReg = std::exchange(g_gsReg, originalModel);
        auto &tuning = native_renderer::tuning();
        constexpr float defaultAmount = native_renderer::Tuning{}.vertexFogAmount;
        const float previousAmount = std::exchange(tuning.vertexFogAmount, defaultAmount);
        const auto writeGsReg = [&](uint32_t caller, uint32_t reg, uint64_t value) {
            R5900Context ctx{};
            SET_GPR_U32(&ctx, 31, caller);
            SET_GPR_U32(&ctx, 4, reg);
            SET_GPR_U64(&ctx, 5, value);
            gsRegHook(ram.data(), &ctx, nullptr);
        };

        writeGsReg(0x010A4290u, 0x47u, 0x31001u);
        writeGsReg(0x01403470u, 0x47u, 0x31000u);
        check(near(consumeUsaVertexFogAmount(), defaultAmount), "ordinary GS writes keep the gameplay fog strength");

        writeGsReg(0x01403470u, 0x47u, 0x31001u);
        const float expectedTitleAmount = std::getenv("SOTC_FOG_AMOUNT") ? defaultAmount : 1.0f;
        check(near(consumeUsaVertexFogAmount(), expectedTitleAmount), "the title backdrop uses full guest fog by default");
        check(near(consumeUsaVertexFogAmount(), defaultAmount), "the title backdrop marker lasts one frame");

        tuning.vertexFogAmount = 0.25f;
        writeGsReg(0x01403470u, 0x47u, 0x31001u);
        check(near(consumeUsaVertexFogAmount(), 0.25f), "a custom fog strength still applies at the title");
        tuning.vertexFogAmount = previousAmount;
        g_gsReg = previousGsReg;
    }

    void verifyScreenQuad()
    {
        setup(false, false, true, false);
        using namespace sotc_native;
        // Clip coordinates of a camera at the origin: x and y as given, w = 1.
        const std::array<float, 16> clip = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0};
        std::array<float, 16> out{};
        const auto quad = [](float left, float right, float height, float tilt = 0.0f, float lean = 0.0f)
        {
            std::vector<native_renderer::Vertex> vertices(6);
            const float corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {0, 1}, {1, 1}};
            for (size_t i = 0; i < 6; ++i)
            {
                vertices[i].z = 1.0f + tilt * corner[i][0];
                vertices[i].x = (corner[i][0] ? right : left) + lean * corner[i][1];
                vertices[i].y = corner[i][1] ? height : -height;
            }
            return vertices;
        };
        noteQuadPacket(1u, quad(-0.94f, 0.94f, 1.2f));
        noteQuadPacket(2u, quad(-0.70f, 0.70f, 1.2f));
        noteQuadPacket(3u, quad(-0.94f, 0.94f, 0.9f));
        noteQuadPacket(4u, quad(-0.94f, 0.94f, 1.2f, 0.05f));
        noteQuadPacket(5u, quad(-0.94f, 0.94f, 1.2f, 0.0f, 0.1f));
        noteQuadPacket(6u, std::vector<native_renderer::Vertex>(9));

        put(0x0118FE64u, 1.0f);
        check(!screenQuadProjection(1u, clip.data(), out.data()), "a 4:3 screen quad keeps its projection");
        put(0x0118FE64u, 4.0f / 3.0f);
        check(screenQuadProjection(1u, clip.data(), out.data()), "widescreen restores a screen quad's horizontal coverage");
        for (size_t i = 0; i < clip.size(); ++i)
            check(near(out[i], i % 4 == 0 ? clip[i] * (4.0f / 3.0f) : clip[i]),
                  "the screen quad correction only changes the horizontal clip row");
        check(!screenQuadProjection(2u, clip.data(), out.data()), "a quad narrower than the 4:3 frame keeps its size");
        check(!screenQuadProjection(3u, clip.data(), out.data()), "a quad lower than the frame keeps its size");
        check(!screenQuadProjection(4u, clip.data(), out.data()), "a quad turned away from the camera belongs to the scene");
        check(!screenQuadProjection(5u, clip.data(), out.data()), "a leaning quad belongs to the scene");
        check(!screenQuadProjection(6u, clip.data(), out.data()), "larger packets keep the widescreen projection");
        put(0x011DF760u, 1u);
        put(0x0118FE64u, 0.75f);
        check(!screenQuadProjection(1u, clip.data(), out.data()), "a progressive 4:3 screen quad keeps its projection");
        put(0x0118FE64u, 1.0f);
        check(screenQuadProjection(1u, clip.data(), out.data()) && near(out[0], 4.0f / 3.0f),
              "progressive widescreen uses the same scale as interlaced");
        g_quadPackets.clear();
    }

    void verifySpecular(bool skin, bool fast, uint32_t program)
    {
        setup(skin, false, fast, true);
        constexpr uint32_t call = 0x7000u;
        put(packets + 0x1Cu, call);
        put(call + 0x18u, 0x14000000u | program);
        put(surface + 0x18u, skin ? 1u << 5 : 0x010000B7u);
        put(surface + 0x60u, 0x44u);
        put(surface + 0x70u, 0x44u);
        put(surface + 0xf0u, 192.0f);
        put(surface + 0xf4u, 128.0f);
        put(surface + 0xf8u, 64.0f);
        put(textureHeaders + 0x200u + 0x100u, 0x80402010u);
        put(0x0118BA60u, 0.3f);
        if (program == 0x20u || !skin)
        {
            auto tiltedBone = bone;
            tiltedBone[8] = 0.5f;
            tiltedBone[9] = -0.25f;
            if (skin)
                put(ret + 12, tiltedBone);
            else
            {
                // The sword's five-qword RET unpacks the rigid matrix at
                // relative offset zero before invoking MSCAL 6.
                put(0x01186290u, 2u);
                put(ret, 0x60000005u);
                put(ret + 8u, 0x01000101u);
                put(ret + 12u, 0x6C048000u);
                put(ret + 16u, tiltedBone);
                put(ret + 0x50u, 0u);
                put(ret + 0x54u, 0x14000006u);
                put(ret + 0x58u, 0u);
                put(ret + 0x5Cu, 0u);
            }
        }
        R5900Context ctx{};
        SET_GPR_U32(&ctx, 4, instance);
        SET_GPR_U32(&ctx, 5, matrix);
        sotc_native::modelDispHook(ram.data(), &ctx, nullptr);
        check(draws.size() == 2, "specular material emits base and generated-UV passes");
        if (draws.size() != 2)
            return;
        const auto &base = draws[0], &light = draws[1];
        check(base.state.lit && !light.state.lit && base.state.texture != light.state.texture &&
              light.state.clamp == 1 && light.state.alphaReference == 193 &&
              light.state.blend == native_renderer::Blend::Normal && light.state.overlay,
              "highlight keeps its own texture, blend, clamp and TEST without diffuse lighting");
        const auto shade = [&]() { return meshes.at(light.mesh).vertices.at(0); };
        const auto v = shade();
        const auto &p = meshes.at(base.mesh).vertices.at(0);
        check(near(v.x, p.x) && near(v.y, p.y) && near(v.z, p.z) &&
              base.transform == light.transform && base.state.order == light.state.order,
              "base and specular use the same depth and display layer");
        check(v.r == 192 && v.g == 128 && v.b == 64 && v.a == 38,
              "specular RGBA uses material RGB and truncates scaled vertex alpha");
        if (program == 0x26)
        {
            const float viewZ = 42.0f / std::sqrt(12.0f * 12.0f + 26.0f * 26.0f + 42.0f * 42.0f);
            check(near(v.u, (1.0f + viewZ) * 0.5f) && near(v.v, (1.0f + 4.0f * viewZ) * 0.5f),
                  "MSCAL 0x26 maps the camera vector and posed normal to UV");
        }
        else if (program == 0x20u || !skin)
            check(near(v.u, 0.75f) && near(v.v, 0.375f), "highlight UVs use the camera-space normal XY");
        else
            check(near(v.u, 0.5f) && near(v.v, 0.5f), "MSCAL 0x28 maps the posed normal XY to UV");

        if (skin)
        {
            put(ret + 12 + 12 * 4, 20.0f);
            sotc_native::refreshSkinnedDrawsAtKick();
            check(near(shade().x, v.x + 10.0f) && near(meshes.at(base.mesh).vertices.at(0).x, v.x + 10.0f),
                  "base and highlight both follow the final VIF pose");
            if (program == 0x26)
                check(shade().u < v.u, "generated UV follows late changes to the bone palette");
        }
        put(call + 0x18u, 0x14000010u);
        draws.clear();
        sotc_native::modelDispHook(ram.data(), &ctx, nullptr);
        check(draws.size() == 1, "unrelated MSCAL does not get a specular pass");
    }

    void verifySharedPaletteAtKick(bool fast, bool gpu) {
        setup(true, true, fast, gpu);
        const auto drawPart = [](uint32_t address) {
            R5900Context ctx{};
            SET_GPR_U32(&ctx, 4, address);
            SET_GPR_U32(&ctx, 5, matrix);
            sotc_native::modelDispHook(ram.data(), &ctx, nullptr);
        };
        const auto firstX = [](const CapturedDraw &draw) {
            if (draw.state.skinPalette) {
                const auto from = (draw.state.skinPalette - 1u) * 4u;
                return 2.0f + palette.at(from + 12u);
            }
            return meshes.at(draw.mesh).vertices.at(0).x;
        };

        drawPart(instance);
        constexpr uint32_t secondInstance = instance + 0x400u;
        put(secondInstance, object);
        put(secondInstance + 12, own);
        put(ret + 12 + 12 * 4, 20.0f);
        drawPart(secondInstance);
        check(draws.size() == 4, "two parts each emit both texture passes");
        if (draws.size() != 4) return;
        check(near(firstX(draws[0]), 12) && near(firstX(draws[2]), 22),
              "parts initially read different writes to the shared palette");

        // The guest completes its pose before the VIF1 DMA reads the chain.
        put(ret + 12 + 12 * 4, 30.0f);
        sotc_native::refreshSkinnedDrawsAtKick();
        for (size_t i = 0; i < draws.size(); ++i) {
            check(near(firstX(draws[i]), 32), "each texture pass uses the final shared pose");
            const float u = (i % 2) ? 0.5f : 0.0f;
            const auto &mesh = meshes.at(draws[i].mesh);
            check(near(gpu ? mesh.skin[0].u : mesh.vertices[0].u, u),
                  "pose refresh preserves first and second texture coordinates");
        }
        put(ret + 12 + 12 * 4, 40.0f);
        sotc_native::refreshSkinnedDrawsAtKick();
        check(near(firstX(draws[0]), 32), "a later kick cannot rewrite completed draws");
    }

    struct ModelDetailPacket {
        uint32_t lod;
        bool hidden = false;
        bool backdrop = false;
    };

    void verifyModelDetail(unsigned detail, uint32_t gameLod, std::initializer_list<ModelDetailPacket> detailPackets,
                           unsigned clipTables, uint32_t expectedLod, const char *message, bool partCulled = false) {
        setup(false, false, false, false);
        native_renderer::tuning().modelDetail = static_cast<float>(detail);
        if (partCulled) {
            put(header + 0x18, 0u);
            put(header + 0x54, 2u);
        }
        put(header + 0x1c, 4u);
        put(instance + 0x250, static_cast<uint64_t>(gameLod) << 40);
        put(surface + 0x120u + 0x18u, 1u << 29); // Second surface is never drawn by modelDisp.
        put(surface + 0x240u + 0x18u, 1u << 14); // Separately drawn backdrop.
        put(surface + 0x360u + 0x18u, (1u << 29) | (1u << 14));
        constexpr uint32_t clipTable = 0x7000u;
        put(clipTable + 0x20, 0xffffffffu);
        put(clipTable + 0x24, 0xffffffffu);
        for (uint32_t lod = 0; lod < 4; ++lod)
            if (clipTables & (1u << lod))
                put(header + 0x30 + lod * 4, clipTable);

        const uint32_t size = sotc_native::word(packets);
        uint32_t slot = packets;
        for (const auto &[lod, hidden, backdrop] : detailPackets) {
            const uint32_t vertices = data + 0x100u * (lod + 1u);
            std::memcpy(ram.data() + vertices, ram.data() + data, size);
            put(vertices + 8, 0.25f * (lod + 1u));
            put(slot, size);
            put(slot + 4, lod);
            put(slot + 8, (hidden ? 1u : 0u) + (backdrop ? 2u : 0u));
            put(slot + 12, 0xffffffffu);
            put(slot + 16, vertices);
            slot += 32;
        }
        put(slot, 0u);

        R5900Context ctx{};
        SET_GPR_U32(&ctx, 4, instance);
        SET_GPR_U32(&ctx, 5, matrix);
        sotc_native::modelDispHook(ram.data(), &ctx, nullptr);
        if (draws.size() != 1) {
            check(false, message);
            return;
        }
        const auto mesh = meshes.find(draws[0].mesh);
        const float expectedX = 0.25f * (expectedLod + 1u);
        check(mesh != meshes.end() && !mesh->second.vertices.empty() && near(mesh->second.vertices[0].x, expectedX), message);
    }

    void verifyAlphaMetadata() {
        setup(true,true,true,true);
        native_renderer::DrawState state;
        auto resolve=[&](uint32_t field=0x2cu) {
            state.framebufferOnlyAlphaFail=true;state.alphaReference=123;
            sotc_native::surfaceAlphaTest(header,0,state,field);
        };
        for(uint32_t reference:{0u,1u,64u,128u,255u}) {
            put(textureHeaders+0x84,reference);resolve();
            check(state.framebufferOnlyAlphaFail && state.alphaReference==reference,"all valid GS references survive without a fixed threshold");
        }
        const auto invalid=[&](uint32_t offset,uint32_t value,const char *message) {
            const uint32_t old=sotc_native::word(textureHeaders+offset);
            put(textureHeaders+offset,value);resolve();
            check(!state.noDepthWrite && !state.framebufferOnlyAlphaFail && state.alphaReference==0,message);
            put(textureHeaders+offset,old);
        };
        put(textureHeaders+0x84,254u);
        invalid(0x80,4,"EQUAL below the maximum cannot use a GEQUAL threshold");
        invalid(0x84,256,"out-of-range AREF cannot leak into AFAIL");
        invalid(0x88,0,"AFAIL KEEP is not treated as FB_ONLY");
        invalid(0x88,5,"raw AFAIL bits that enable DATE are rejected");
        invalid(0x8c,1,"Z ALWAYS override is not treated as GEQUAL");
        invalid(0,0,"invalid NTO2 signature retains legacy behavior");
        put(textureHeaders+0x80,0u);put(textureHeaders+0x84,127u);
        invalid(0x84,256,"NEVER with out-of-range AREF retains legacy behavior");
        invalid(0x88,0,"NEVER with AFAIL KEEP is not treated as FB_ONLY");
        invalid(0x8c,1,"NEVER with Z ALWAYS retains legacy behavior");
        resolve();
        check(state.noDepthWrite && state.framebufferOnlyAlphaFail && state.alphaReference==0,"NEVER FB_ONLY keeps colour and masks all depth writes");
        put(textureHeaders+0x80,5u);resolve();
        check(state.noDepthWrite && state.framebufferOnlyAlphaFail,"resolving GEQUAL preserves an existing depth mask");
        state.noDepthWrite=false;
        put(surface+0x18,1u<<17);resolve();
        check(!state.framebufferOnlyAlphaFail,"boss-mask TEST override cannot inherit placeholder NTO2 TEST");
        put(surface+0x18,0u);put(surface+0x2c,2u);resolve();
        check(!state.framebufferOnlyAlphaFail,"out-of-range texture index retains legacy behavior");
        put(surface+0x2c,0u);put(textureObjects+0x20,0x1fffffcu);resolve();
        check(!state.framebufferOnlyAlphaFail,"truncated NTO2 cannot wrap into RAM");
        put(textureObjects+0x20,textureHeaders);put(surface+0x1c,1u);resolve(0x3c);
        check(!state.framebufferOnlyAlphaFail,"single-texture mode has no second TEST");
        // Real modelDisp integration: a bad context-2 configuration must clear
        // the copied context-1 metadata, without losing either draw.
        setup(true,true,true,true);put(textureHeaders+0x200+0x84,256u);
        R5900Context ctx{};SET_GPR_U32(&ctx,4,instance);SET_GPR_U32(&ctx,5,matrix);
        sotc_native::modelDispHook(ram.data(),&ctx,nullptr);
        check(draws.size()==2 && draws[0].state.framebufferOnlyAlphaFail && !draws[1].state.framebufferOnlyAlphaFail && draws[1].state.alphaReference==0,"invalid second TEST cannot inherit the first pass threshold");
        setup(true,true,true,true);put(textureHeaders+0x88,0u);
        sotc_native::modelDispHook(ram.data(),&ctx,nullptr);
        check(draws.size()==2 && !draws[0].state.framebufferOnlyAlphaFail && draws[1].state.framebufferOnlyAlphaFail && draws[1].state.alphaReference==193,"valid second TEST is resolved independently of invalid first TEST");
        setup(true,true,true,true);put(textureHeaders+0x80,0u);
        sotc_native::modelDispHook(ram.data(),&ctx,nullptr);
        check(draws.size()==2 && draws[0].state.noDepthWrite && draws[0].state.framebufferOnlyAlphaFail && draws[0].state.alphaReference==0 && !draws[1].state.noDepthWrite && draws[1].state.overlay && draws[1].state.framebufferOnlyAlphaFail,"context 1 NEVER depth mask is local to its own pass");
        setup(true,true,true,true);put(textureHeaders+0x200+0x80,0u);
        sotc_native::modelDispHook(ram.data(),&ctx,nullptr);
        check(draws.size()==2 && !draws[0].state.noDepthWrite && draws[0].state.framebufferOnlyAlphaFail && draws[1].state.noDepthWrite && draws[1].state.framebufferOnlyAlphaFail && draws[1].state.alphaReference==0,"context 2 NEVER keeps its own depth mask");

        // USA op1_cut01's cloud material uses TEST_1 0x51ff9. Source
        // alpha 128 is fully blended yet fails the game's depth comparison.
        setup(false,true,true,false);
        put(textureHeaders+0x80,4u);put(textureHeaders+0x84,255u);
        put(surface+0x60,0x44u);
        sotc_native::modelDispHook(ram.data(),&ctx,nullptr);
        check(draws.size()==2 && draws[0].state.framebufferOnlyAlphaFail &&
              draws[0].state.alphaReference==255 && !draws[0].state.noDepthWrite &&
              draws[0].state.blend==native_renderer::Blend::Normal &&
              draws[1].state.framebufferOnlyAlphaFail && draws[1].state.alphaReference==193,
              "USA EQUAL 255 keeps cloud colour and requires full GS alpha before writing depth");
        put(textureHeaders+0x80,5u);put(textureHeaders+0x84,37u);
        put(textureHeaders+0x200+0x80,4u);put(textureHeaders+0x200+0x84,255u);
        draws.clear();
        sotc_native::modelDispHook(ram.data(),&ctx,nullptr);
        check(draws.size()==2 && draws[0].state.alphaReference==37 &&
              draws[1].state.framebufferOnlyAlphaFail && draws[1].state.alphaReference==255,
              "USA EQUAL 255 on context 2 keeps the first pass's own depth threshold");
        sotc_native::g_palNativeCompare=true;
        resolve(0x3cu);
        check(!state.framebufferOnlyAlphaFail && state.alphaReference==0,
              "PAL retains its existing EQUAL handling");
        sotc_native::g_palNativeCompare=false;
    }
    void verifyBackdropNearClip() {
        setup(false, true, true, false);
        put(surface + 0x18u, 1u << 14u);
        put(0x118C480u, 1000.0f); // Far distance
        put(0x118C474u, 200.0f);  // Far margin
        put(0x118C470u, 300.0f);  // Fog width
        put(0x118C478u, 100.0f);  // Scissor margin
        R5900Context ctx{};
        SET_GPR_U32(&ctx, 4, instance);
        SET_GPR_U32(&ctx, 5, matrix);
        sotc_native::modelDispHook(ram.data(), &ctx, nullptr);
        check(draws.size() == 2 && draws[0].state.background && draws[1].state.background &&
              near(draws[0].nearClip, 400.0f) && near(draws[1].nearClip, 400.0f),
              "both passes of a USA layer-1 material use the game's backdrop near plane");

        draws.clear();
        put(0x118C478u, 501.0f);
        sotc_native::modelDispHook(ram.data(), &ctx, nullptr);
        check(draws.size() == 2 && near(draws[0].nearClip, 10.0f) && near(draws[1].nearClip, 10.0f),
              "the backdrop near plane is at least ten world units");

        draws.clear();
        put(surface + 0x18u, 0u);
        sotc_native::modelDispHook(ram.data(), &ctx, nullptr);
        check(draws.size() == 2 && near(draws[0].nearClip, 0.1f) && near(draws[1].nearClip, 0.1f),
              "foreground geometry keeps the usual near plane");
    }

    void verifyLayer18VertexFog() {
        setup(false, false, false, false);
        put(surface + 0x18u, 1u << 15u);
        R5900Context ctx{};
        SET_GPR_U32(&ctx, 4, instance);
        SET_GPR_U32(&ctx, 5, matrix);
        const auto verify = [&](uint32_t gifTag, bool suppressFog, const char *message) {
            draws.clear();
            put(surface + 0xD4u, gifTag);
            sotc_native::modelDispHook(ram.data(), &ctx, nullptr);
            check(draws.size() == 1 && draws[0].state.order == 18u && !draws[0].state.background &&
                  draws[0].state.backgroundVertexFog == suppressFog, message);
        };
        verify(0x302EC000u, true, "layer-18 boss cloud material leaves vertex fog disabled");
        verify(0x303EC000u, false, "layer-18 material with FGE keeps vertex fog");
        verify(0x302E8000u, false, "layer-18 material without PRE keeps default vertex fog");
    }

    void verifySceneryTrace() {
        using namespace sotc_native;
        setup(false, false, false, false);
        g_sceneryTrace = {};
        g_frame = kSceneryTraceInterval;
        ps2_stats::vif1Chains.store(g_frame);
        put(surface + 0x18u, 1u << 14u);
        put(0x01465990u, 220.5f);
        R5900Context ctx{};
        SET_GPR_U32(&ctx, 4, instance);
        SET_GPR_U32(&ctx, 5, matrix);
        modelDispHook(ram.data(), &ctx, nullptr);
        check(g_sceneryTrace.camera == camera && g_sceneryTrace.position[0] == 220.5f &&
              g_sceneryTrace.stages[SceneryTrace::Candidate].count == 1u &&
              g_sceneryTrace.stages[SceneryTrace::Submitted].count == 1u,
              "scenery trace captures the sampled camera and submitted backdrop packet");

        put(header + 0x18u, 0u);
        put(header + 0x54u, 2u);
        constexpr uint32_t bounds = 0x12000u;
        put(header + 0x30u, bounds);
        put(bounds, 2.0f);
        put(bounds + 0x10u, 3.0f);
        put(bounds + 0x20u, 0xffffffffu);
        put(bounds + 0x24u, 0xffffffffu);
        modelDispHook(ram.data(), &ctx, nullptr);
        check(g_sceneryTrace.stages[SceneryTrace::RootCulled].header == header &&
              g_sceneryTrace.stages[SceneryTrace::RootCulled].count == 1u && draws.size() == 1u,
              "scenery trace distinguishes a model rejected by the frustum");
        logSceneryTrace();
        check(g_sceneryTrace.camera == 0u && g_sceneryTraceLines == 1u,
              "emitting the trace resets its per-frame sample");

        put(header + 0x18u, 1u);
        put(header + 0x54u, 1u);
        g_sceneryTraceLines = kSceneryTraceLimit;
        modelDispHook(ram.data(), &ctx, nullptr);
        check(g_sceneryTrace.camera == 0u && draws.size() == 2u,
              "the diagnostic limit leaves subsequent draws enabled");
        g_sceneryTraceLines = 0u;
    }

    void verifyClothMaterial() {
        using namespace sotc_native;
        constexpr uint32_t cloth = 0xe000u, buffer = 0xf000u;
        setup(false, false, false, false);
        g_meshDisp = originalModel;
        g_meshSetSurface = originalModel;
        g_meshMaterial = {};
        put(cloth + 8u, uint8_t{'#'});
        put(cloth + 0x20u, buffer);
        put(cloth + 0x28u, 2u);
        put(cloth + 0x2cu, 2u);
        put(buffer + 0x24u, 0x50u << 15u); // GIFtag TME and ABE
        put(buffer + 0x40u, identity);
        put(textureHeaders + 0x300u, 0x80332211u);

        R5900Context select{};
        select.pc = kMeshSetSurface;
        SET_GPR_U32(&select, 4, header);
        SET_GPR_U32(&select, 5, 0u);
        SET_GPR_U32(&select, 31, kMeshSetSurfaceReturn);

        R5900Context display{};
        display.pc = kMeshDisp;
        SET_GPR_U32(&display, 4, cloth);
        SET_GPR_U32(&display, 31, kClothMeshReturn);
        const uint64_t selectedTexture = texture(textureHeaders);
        const uint64_t unrelatedTexture = texture(textureHeaders + 0x200u);
        check(selectedTexture && unrelatedTexture && selectedTexture != unrelatedTexture,
              "cloth texture and last requested texture differ");

        // A cached modelSetSurface returns without submitting texTransRequest.
        g_requested = textureHeaders + 0x200u;
        meshSetSurfaceHook(ram.data(), &select, nullptr);
        meshDispHook(ram.data(), &display, nullptr);
        check(draws.size() == 1 && draws.back().state.texture == selectedTexture &&
              draws.back().state.alphaReference == 37u && draws.back().state.clamp == 3u &&
              draws.back().state.blend == native_renderer::Blend::Additive && draws.back().state.fogged,
              "USA cloth uses the cached surface's texture and state");

        draws.clear();
        put(buffer + 0x24u, 0u); // An untextured, opaque cloth packet.
        meshSetSurfaceHook(ram.data(), &select, nullptr);
        meshDispHook(ram.data(), &display, nullptr);
        check(draws.size() == 1 && draws.back().state.texture == 0u &&
              draws.back().state.blend == native_renderer::Blend::Opaque,
              "USA untextured cloth ignores the last requested texture");

        draws.clear();
        SET_GPR_U32(&display, 31, 0x0138310cu); // USA death tendril mesh.
        meshDispHook(ram.data(), &display, nullptr);
        check(draws.size() == 1 && draws.back().state.texture == unrelatedTexture,
              "other USA mesh callers still use the requested texture");

        // USA Agro's mane uses mode zero on two textured grids. Model
        // texture slot 0 is specular, while slot 7 holds the hair atlas.
        constexpr uint32_t mane = surface + 3u * 0x120u;
        constexpr char hairName[] = "horse_hair_mip";
        put(header + 0x54u, 4u);
        put(header + 0x44u, 8u);
        put(textureTable + 7u * 0x20u + 0x10u, textureObjects);
        put(textureHeaders - 0x1eu, hairName);
        put(mane + 0x18u, 0x2000009du);
        put(mane + 0x1cu, 0u);
        put(buffer + 0x24u, 0x50u << 15u);
        SET_GPR_U32(&display, 31, kClothMeshReturn);
        SET_GPR_U32(&select, 5, 3u);
        meshSetSurfaceHook(ram.data(), &select, nullptr);
        draws.clear();
        meshDispHook(ram.data(), &display, nullptr);
        check(draws.size() == 1 && draws.back().state.texture == selectedTexture &&
              draws.back().state.framebufferOnlyAlphaFail && draws.back().state.alphaReference == 37u,
              "USA mane grids use the verified hair atlas and its depth alpha test");

        put(textureHeaders - 0x1eu, char{'x'});
        draws.clear();
        meshDispHook(ram.data(), &display, nullptr);
        check(draws.size() == 1 && draws.back().state.texture == unrelatedTexture,
              "mode-zero grids from other models retain the requested texture");
    }
}

extern "C" bool __wrap__ZN2GS10skipRasterEv(){return true;}
extern "C" bool __wrap__ZN15native_renderer7hasMeshEm(uint64_t id){return meshes.count(id)!=0;}
extern "C" bool __wrap__ZN15native_renderer11gpuSkinningEv(){return useGpu;}
extern "C" void __wrap__ZN15native_renderer4drawEmPKfRKNS_9DrawStateE(uint64_t id,const float *m,const native_renderer::DrawState &s){
    CapturedDraw d{id,{},s,0.1f};std::copy(m,m+16,d.transform.begin());draws.push_back(d);
}
extern "C" void __wrap__ZN15native_renderer6detail16drawWithNearClipEmPKfRKNS_9DrawStateEf(
    uint64_t id, const float *matrix, const native_renderer::DrawState &state, float nearClip) {
    __wrap__ZN15native_renderer4drawEmPKfRKNS_9DrawStateE(id, matrix, state);
    draws.back().nearClip = nearClip;
    ++native_renderer::frameCounters().draws;
}
extern "C" void __wrap__ZN15native_renderer10uploadMeshEmPKNS_6VertexEjb(uint64_t id,const native_renderer::Vertex *v,uint32_t n,bool){meshes[id].vertices.assign(v,v+n);}
extern "C" void __wrap__ZN15native_renderer17uploadSkinnedMeshEmPKNS_10SkinVertexEjPKjj(uint64_t id,const native_renderer::SkinVertex *v,uint32_t n,const uint32_t *ix,uint32_t ni){
    meshes[id].skin.assign(v,v+n);meshes[id].indices.assign(ix,ix+ni);
}
extern "C" native_renderer::Vertex *__wrap__ZN15native_renderer9frameMeshEj(uint32_t n){frameVertices.resize(n);frameIndices.clear();return frameVertices.data();}
extern "C" uint32_t *__wrap__ZN15native_renderer16frameMeshIndicesEjRj(uint32_t n,uint32_t &base){base=0;frameIndices.resize(n);return frameIndices.data();}
extern "C" void __wrap__ZN15native_renderer15commitFrameMeshEmjj(uint64_t id,uint32_t n,uint32_t ni){
    meshes[id].vertices.assign(frameVertices.begin(),frameVertices.begin()+n);meshes[id].indices.assign(frameIndices.begin(),frameIndices.begin()+ni);
}
extern "C" uint32_t __wrap__ZN15native_renderer12framePaletteEPKfj(const float *v,uint32_t n){
    const auto handle = static_cast<uint32_t>(palette.size() / 4u) + 1u;
    palette.insert(palette.end(), v, v + n * 4u);
    return handle;
}
extern "C" void __wrap__ZN15native_renderer19rewriteFramePaletteEjPKfj(uint32_t handle, const float *v, uint32_t n){
    const size_t from = (handle - 1u) * 4u;
    check(handle && from + n * 4u <= palette.size(), "rewrite fits the submitted palette");
    if (handle && from + n * 4u <= palette.size())
        std::copy(v, v + n * 4u, palette.begin() + from);
}

int main(){
#ifdef _WIN32
    _putenv_s("SOTC_SCENERY_TRACE", "1");
#else
    setenv("SOTC_SCENERY_TRACE", "1", 1);
#endif
    verifyCase("GPU two textures",true,true,true,true);
    verifyCase("CPU fast two textures",true,true,true,false);
    verifyCase("CPU slow two textures",true,true,false,false);
    verifyCase("GPU single texture",true,false,true,true);
    verifyCase("CPU fast single texture",true,false,true,false);
    verifyCase("CPU slow single texture",true,false,false,false);
    verifyCase("rigid two textures",false,true,false,false);
    verifyCase("rigid single texture",false,false,false,false);
    verifyCase("GPU dual opacity",true,true,true,true,0.5f);
    verifyCase("CPU dual opacity",true,true,true,false,0.75f);
    verifyCase("single opacity",true,false,true,true,0.25f);
    verifySignedSkinWeight(true, true);
    verifySignedSkinWeight(true, false);
    verifySignedSkinWeight(false, false);
    verifyTitleFog();
    verifyScreenQuad();
    verifySpecular(true, true, 0x20);
    verifySpecular(true, true, 0x26);
    verifySpecular(true, false, 0x26);
    verifySpecular(true, true, 0x28);
    verifySpecular(false, true, 0x28);
    verifySharedPaletteAtKick(true, true);
    verifySharedPaletteAtKick(true, false);
    verifySharedPaletteAtKick(false, false);
    verifyModelDetail(0, 3, {{0}, {3}}, 1u << 3, 3, "original detail keeps the game's level");
    verifyModelDetail(2, 3, {{3}, {0}}, 1u << 3, 0, "a fine unculled packet does not need a clip table");
    verifyModelDetail(2, 3, {{3}, {1}, {2}}, 1u << 0, 1, "finest skips an empty level and picks the finest supplied packet");
    verifyModelDetail(1, 3, {{1}, {3}}, (1u << 2) | (1u << 3), 3, "finer keeps visible geometry if the next level is missing");
    verifyModelDetail(1, 3, {{0}, {2}, {3}}, 1u << 3, 2, "finer promotes one level even without a clip table");
    verifyModelDetail(2, 3, {{3}}, 1u << 0, 3, "finest keeps the game's level when no finer packet exists");
    verifyModelDetail(2, 3, {{0}, {1}, {3}}, (1u << 1) | (1u << 3), 1, "a culled model needs a clip table for the chosen packet", true);
    verifyModelDetail(1, 3, {{2, true}, {3}}, 0u, 3, "finer keeps the game's level if the next level's only surface is hidden");
    verifyModelDetail(2, 3, {{0, true}, {2}, {3}}, 0u, 2, "finest selects a drawable intermediate level when the highest detail is hidden");
    verifyModelDetail(2, 3, {{0, true}, {0}, {3}}, 0u, 0, "a hidden surface does not disqualify other packets at the same level");
    verifyModelDetail(2, 3, {{0}, {3, false, true}}, 0u, 3, "maximum detail keeps backdrop coverage when the finest model omits it");
    verifyModelDetail(2, 3, {{3, false, true}, {0}, {2, false, true}}, 0u, 2, "maximum detail chooses the finest resident backdrop");
    verifyModelDetail(2, 3, {{0, true, true}, {0}, {3, false, true}}, 0u, 3, "a disabled fine backdrop cannot satisfy the coverage check");
    verifyModelDetail(2, 3, {{0, false, true}, {3}}, 0u, 3, "maximum detail keeps coverage of the world pass as well");
    verifyAlphaMetadata();
    verifyBackdropNearClip();
    verifyLayer18VertexFog();
    verifySceneryTrace();
    verifyClothMaterial();
    std::printf("%s: %u checks; %u failures (synthetic skinned, rigid and cloth materials, no GPU)\n",failures?"FAIL":"PASS",checks,failures);
    return failures?1:0;
}
