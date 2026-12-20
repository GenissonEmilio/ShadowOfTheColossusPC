#pragma once
// The co-op picture on the presentation thread: the host copies its game
// picture for the guest, and a joined guest shows the host's picture in
// place of its own game.
#include "raylib.h"
#include "runtime/coop.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace coop_view
{
    inline constexpr int kWidth = 640;       // the guest's picture: 640 x 480 (4:3) or 640 x 360 (16:9)
    inline constexpr double kInterval = 1.0 / 30.0;

    struct HostCapture
    {
        RenderTexture2D target{};
        double last = -1.0;
    };
    inline HostCapture &hostCapture()
    {
        static HostCapture c;
        return c;
    }

    // Host: copy the game picture (before the menus and overlays) for the guest.
    inline void capture(const Texture2D &shown, int width, int height, bool flipY, float aspect)
    {
        HostCapture &c = hostCapture();
        if (!coop::wantsVideo())
        {
            if (c.target.id && coop::role() != coop::Role::Host)
            {
                UnloadRenderTexture(c.target);
                c.target = {};
            }
            return;
        }
        const double now = GetTime();
        if (!shown.id || width <= 0 || height <= 0 || now - c.last < kInterval)
            return;
        c.last = now;
        const int w = kWidth;
        const int h = std::clamp(static_cast<int>(kWidth / std::max(aspect, 0.5f) + 0.5f) & ~1, 240, 640);
        if (c.target.id && (c.target.texture.width != w || c.target.texture.height != h))
        {
            UnloadRenderTexture(c.target);
            c.target = {};
        }
        if (!c.target.id)
        {
            c.target = LoadRenderTexture(w, h);
            if (!c.target.id)
                return;
            SetTextureFilter(c.target.texture, TEXTURE_FILTER_BILINEAR);
        }
        BeginTextureMode(c.target);
        ClearBackground(BLACK);
        const Rectangle source{0.0f, 0.0f, static_cast<float>(width), flipY ? -static_cast<float>(height) : static_cast<float>(height)};
        DrawTexturePro(shown, source, Rectangle{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)}, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
        EndTextureMode();
        Image image = LoadImageFromTexture(c.target.texture);
        if (image.data && image.format == PIXELFORMAT_UNCOMPRESSED_R8G8B8A8)
        {
            // OpenGL keeps a render target's bottom row first.
            const auto *pixels = static_cast<const uint8_t *>(image.data);
            coop::submitVideo(pixels + static_cast<size_t>(h - 1) * w * 4u, w, h, -w * 4);
        }
        UnloadImage(image);
    }

    struct GuestView
    {
        Texture2D texture{};
        std::vector<uint8_t> rgba;
        uint64_t serial = 0;
        bool hasPicture = false;
        uint32_t dumped = 0; // pictures seen (SOTC_COOP_VIEW_DUMP)
    };
    inline GuestView &guestView()
    {
        static GuestView v;
        return v;
    }

    // Guest: the host's picture over the whole window. False when this
    // machine is not a joined guest (its own game is shown as usual).
    inline bool draw()
    {
        GuestView &v = guestView();
        if (coop::role() != coop::Role::Guest || !coop::connected())
        {
            if (v.texture.id)
                UnloadTexture(v.texture);
            v = {};
            return false;
        }
        int w = 0, h = 0;
        if (coop::latestVideo(v.rgba, w, h, v.serial) && w > 0 && h > 0)
        {
            if (v.texture.id && (v.texture.width != w || v.texture.height != h))
            {
                UnloadTexture(v.texture);
                v.texture = {};
            }
            if (!v.texture.id)
            {
                Image image{v.rgba.data(), w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
                v.texture = LoadTextureFromImage(image);
                SetTextureFilter(v.texture, TEXTURE_FILTER_BILINEAR);
            }
            else
                UpdateTexture(v.texture, v.rgba.data());
            v.hasPicture = v.texture.id != 0;
            // Development: SOTC_COOP_VIEW_DUMP=<folder> keeps every 60th
            // picture the host sent, as the guest received it (tests run in a
            // hidden window, where the presented picture cannot be seen).
            static const char *dump = std::getenv("SOTC_COOP_VIEW_DUMP");
            if (dump && *dump && ++v.dumped % 60u == 1u)
            {
                Image image{v.rgba.data(), w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
                ExportImage(image, TextFormat("%s/guest_%05u.png", dump, v.dumped / 60u));
            }
        }
        if (!v.hasPicture)
            return true; // black until the first picture arrives
        const float sw = static_cast<float>(GetScreenWidth()), sh = static_cast<float>(GetScreenHeight());
        const float aspect = static_cast<float>(v.texture.width) / static_cast<float>(v.texture.height);
        const float dw = std::min(sw, sh * aspect), dh = dw / aspect;
        DrawTexturePro(v.texture, Rectangle{0.0f, 0.0f, static_cast<float>(v.texture.width), static_cast<float>(v.texture.height)},
                       Rectangle{(sw - dw) * 0.5f, (sh - dh) * 0.5f, dw, dh}, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
        return true;
    }
}
