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
        double lastGuestView = -10.0; // a frame with the guest's camera arrived
    };
    inline HostCapture &hostCapture()
    {
        static HostCapture c;
        return c;
    }

    inline void sendPicture(const Texture2D &shown, int width, int height, bool flipY, float aspect);

    // Host: copy the game picture (before the menus and overlays) for the guest.
    inline void capture(const Texture2D &shown, int width, int height, bool flipY, float aspect)
    {
        HostCapture &c = hostCapture();
        // Frames drawn with the guest's camera are sent instead, while they come.
        if (coop::wantsVideo() && GetTime() - c.lastGuestView < 0.5)
            return;
        sendPicture(shown, width, height, flipY, aspect);
    }

    // Host: a frame drawn with the guest's camera, for the guest only.
    inline void captureGuestView(const Texture2D &frame, float aspect)
    {
        HostCapture &c = hostCapture();
        c.lastGuestView = GetTime();
        sendPicture(frame, frame.width, frame.height, false, aspect);
    }

    inline void sendPicture(const Texture2D &shown, int width, int height, bool flipY, float aspect)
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

    // Guest: the second player's gauges over the host's picture, at the
    // bottom right: the grip as a disc, the life as a ring around it, the
    // sword's charge as a bar under them while it builds.
    inline void drawGauges(const coop::Status &status, const Rectangle &area)
    {
        if (!status.shown || area.width <= 0.0f || area.height <= 0.0f)
            return;
        const auto share = [](float value, float most) { return most > 0.0f ? std::clamp(value / most, 0.0f, 1.0f) : 0.0f; };
        const float unit = area.height / 480.0f;
        const float radius = 26.0f * unit;
        const Vector2 centre{area.x + area.width - 52.0f * unit, area.y + area.height - 62.0f * unit};
        const float life = share(status.life, status.lifeMax), grip = share(status.grip, status.gripMax);
        DrawCircleV(centre, radius + 7.0f * unit, Color{0, 0, 0, 110});
        DrawRing(centre, radius + 1.5f * unit, radius + 5.5f * unit, 0.0f, 360.0f, 48, Color{70, 20, 20, 170});
        if (life > 0.0f)
            DrawRing(centre, radius + 1.5f * unit, radius + 5.5f * unit, -90.0f, -90.0f + 360.0f * life, 48,
                     Color{214, 48, 48, 230});
        DrawCircleV(centre, radius, Color{60, 30, 50, 170});
        if (grip > 0.0f)
            DrawCircleSector(centre, radius, -90.0f, -90.0f + 360.0f * grip, 48, Color{236, 128, 186, 220});
        const int size = std::max(10, static_cast<int>(14.0f * unit));
        DrawText("P2", static_cast<int>(centre.x - MeasureText("P2", size) * 0.5f), static_cast<int>(centre.y - size * 0.5f), size,
                 Color{255, 255, 255, 230});
        // The charge's full value is not sent: the bar is scaled by the
        // largest charge seen so far, at least 100.
        static float most = 100.0f;
        if (status.charge > 0.0f)
        {
            most = std::max(most, status.charge);
            const float width = 64.0f * unit, height = 5.0f * unit;
            const Rectangle bar{centre.x - width * 0.5f, centre.y + radius + 12.0f * unit, width, height};
            DrawRectangleRec(bar, Color{0, 0, 0, 140});
            DrawRectangleRec(Rectangle{bar.x, bar.y, width * share(status.charge, most), height}, Color{250, 226, 140, 230});
        }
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
        const Rectangle area{(sw - dw) * 0.5f, (sh - dh) * 0.5f, dw, dh};
        DrawTexturePro(v.texture, Rectangle{0.0f, 0.0f, static_cast<float>(v.texture.width), static_cast<float>(v.texture.height)},
                       area, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
        const coop::Status status = coop::latestStatus();
        drawGauges(status, area);
        // Development: with SOTC_COOP_VIEW_DUMP, also the picture with the
        // gauges as this window shows them, drawn again off screen.
        static const char *dump = std::getenv("SOTC_COOP_VIEW_DUMP");
        static uint32_t frames = 0;
        if (dump && *dump && ++frames % 120u == 0u)
        {
            const int w = v.texture.width, h = v.texture.height;
            RenderTexture2D target = LoadRenderTexture(w, h);
            if (target.id)
            {
                BeginTextureMode(target);
                ClearBackground(BLACK);
                const Rectangle whole{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)};
                DrawTexturePro(v.texture, whole, whole, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
                drawGauges(status, whole);
                EndTextureMode();
                Image image = LoadImageFromTexture(target.texture);
                ImageFlipVertical(&image);
                ExportImage(image, TextFormat("%s/window_%05u.png", dump, frames / 120u));
                UnloadImage(image);
                UnloadRenderTexture(target);
            }
        }
        return true;
    }
}
