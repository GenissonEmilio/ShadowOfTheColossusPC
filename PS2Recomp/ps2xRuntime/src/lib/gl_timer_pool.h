#pragma once

// Opt-in, context-local OpenGL elapsed-time query pool. No dependency on GL
// headers here: the caller resolves the entry points in its current context.
// Reading an unfinished query would serialize the GPU/CPU, so drop new
// samples instead of waiting when the bounded pool is full.

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace gl_profile
{
    inline bool requested()
    {
        static const bool enabled = [] {
            const char *value = std::getenv("SOTC_GL_GPU_PROFILE");
            return value && std::strcmp(value, "1") == 0;
        }();
        return enabled;
    }

    inline bool frameTraceRequested()
    {
        static const bool enabled = [] {
            const char *value = std::getenv("SOTC_FRAME_TRACE");
            return value && std::strcmp(value, "1") == 0;
        }();
        return enabled;
    }

    // Windows OpenGL entry points use APIENTRY even in 32-bit builds. The
    // Linux fullscreen fixtures define _WIN32 without Windows headers.
#if defined(_WIN32) && !defined(__linux__)
#define PS2X_GL_PROFILE_CALL __stdcall
#else
#define PS2X_GL_PROFILE_CALL
#endif
    struct Api
    {
        using Gen = void (PS2X_GL_PROFILE_CALL *)(int, unsigned *);
        using Delete = void (PS2X_GL_PROFILE_CALL *)(int, const unsigned *);
        using Begin = void (PS2X_GL_PROFILE_CALL *)(unsigned, unsigned);
        using End = void (PS2X_GL_PROFILE_CALL *)(unsigned);
        using Available = void (PS2X_GL_PROFILE_CALL *)(unsigned, unsigned, unsigned *);
        using Result = void (PS2X_GL_PROFILE_CALL *)(unsigned, unsigned, uint64_t *);
        using GetInteger = void (PS2X_GL_PROFILE_CALL *)(unsigned, int *);
        using GetQuery = void (PS2X_GL_PROFILE_CALL *)(unsigned, unsigned, int *);
        using GetString = const unsigned char *(PS2X_GL_PROFILE_CALL *)(unsigned);
        using GetStringI = const unsigned char *(PS2X_GL_PROFILE_CALL *)(unsigned, unsigned);
        Gen gen{};
        Delete del{};
        Begin begin{};
        End end{};
        Available available{};
        Result result{};
        GetInteger integer{};
        bool disjoint = false;

        explicit operator bool() const
        {
            return gen && del && begin && end && available && result && (!disjoint || integer);
        }
    };
#undef PS2X_GL_PROFILE_CALL

    constexpr unsigned kTimeElapsed = 0x88BF, kCounterBits = 0x8864;
    constexpr unsigned kResult = 0x8866, kResultAvailable = 0x8867, kGpuDisjoint = 0x8FBB;

    template <class Load>
    Api loadApi(Load load, bool gles)
    {
        Api api;
        const auto getString = reinterpret_cast<Api::GetString>(load("glGetString"));
        const auto getStringI = reinterpret_cast<Api::GetStringI>(load("glGetStringi"));
        api.integer = reinterpret_cast<Api::GetInteger>(load("glGetIntegerv"));
        if (!getString || !api.integer)
            return {};
        const auto *version = reinterpret_cast<const char *>(getString(0x1F02)); // GL_VERSION
        int major = 0, minor = 0;
        if (!version || std::sscanf(version, gles ? "OpenGL ES %d.%d" : "%d.%d", &major, &minor) != 2)
            return {};
        const auto hasExtension = [&](const char *name) {
            if (major < 3 || !getStringI)
                return false; // the native and host contexts already require GL 3.x
            int count = 0;
            api.integer(0x821D, &count); // GL_NUM_EXTENSIONS
            for (int i = 0; i < count; ++i)
            {
                const auto *ext = reinterpret_cast<const char *>(getStringI(0x1F03, static_cast<unsigned>(i)));
                if (ext && std::strcmp(ext, name) == 0)
                    return true;
            }
            return false;
        };
        if (gles)
        {
            if (!hasExtension("GL_EXT_disjoint_timer_query"))
                return {};
            api.disjoint = true;
            api.gen = reinterpret_cast<Api::Gen>(load("glGenQueriesEXT"));
            api.del = reinterpret_cast<Api::Delete>(load("glDeleteQueriesEXT"));
            api.begin = reinterpret_cast<Api::Begin>(load("glBeginQueryEXT"));
            api.end = reinterpret_cast<Api::End>(load("glEndQueryEXT"));
            api.available = reinterpret_cast<Api::Available>(load("glGetQueryObjectuivEXT"));
            api.result = reinterpret_cast<Api::Result>(load("glGetQueryObjectui64vEXT"));
        }
        else
        {
            if (!(major > 3 || (major == 3 && minor >= 3)) && !hasExtension("GL_ARB_timer_query"))
                return {};
            api.gen = reinterpret_cast<Api::Gen>(load("glGenQueries"));
            api.del = reinterpret_cast<Api::Delete>(load("glDeleteQueries"));
            api.begin = reinterpret_cast<Api::Begin>(load("glBeginQuery"));
            api.end = reinterpret_cast<Api::End>(load("glEndQuery"));
            api.available = reinterpret_cast<Api::Available>(load("glGetQueryObjectuiv"));
            api.result = reinterpret_cast<Api::Result>(load("glGetQueryObjectui64v"));
        }
        const auto getQuery = reinterpret_cast<Api::GetQuery>(load(gles ? "glGetQueryivEXT" : "glGetQueryiv"));
        int bits = 0;
        if (!api || !getQuery)
            return {};
        getQuery(kTimeElapsed, kCounterBits, &bits);
        return bits > 0 ? api : Api{};
    }

    struct Frame
    {
        uint64_t id = 0;       // monotonic in this context (never restored)
        uint64_t vblank = 0;   // observed guest clock, may jump on load
        uint64_t revision = 0; // 0 when a native frame has not yet been published
        const char *source = "native";
    };

    struct Sample
    {
        Frame frame{};
        const char *pass = nullptr; // static strings only
        uint64_t gpuNs = 0;
    };

    template <size_t Capacity = 128>
    class Pool
    {
        static_assert(Capacity > 0);
        struct Slot
        {
            unsigned name = 0;
            Sample sample{};
            bool pending = false;
        };
        Api m_api;
        std::array<Slot, Capacity> m_slots{};
        Frame m_frame{};
        size_t m_cursor = 0, m_active = Capacity;
        uint64_t m_dropped = 0;
        bool m_attempted = false;
        const char *m_context;

        bool disjoint() const
        {
            int value = 0;
            if (m_api.disjoint)
                m_api.integer(kGpuDisjoint, &value);
            return value != 0;
        }

        void dropPending()
        {
            for (auto &slot : m_slots)
                if (std::exchange(slot.pending, false))
                    ++m_dropped;
        }

    public:
        explicit Pool(const char *context) : m_context(context) {}
        Pool(const Pool &) = delete;
        Pool &operator=(const Pool &) = delete;

        // Must be called on the GL thread after it has bound its own context.
        // The owning code explicitly calls shutdown() on that context.
        void initialize(Api api)
        {
            if (m_attempted)
                return;
            m_attempted = true;
            if (api)
            {
                std::array<unsigned, Capacity> names{};
                api.gen(static_cast<int>(Capacity), names.data());
                bool complete = true;
                for (size_t i = 0; i < Capacity; ++i)
                {
                    m_slots[i].name = names[i];
                    complete = complete && names[i] != 0;
                }
                if (complete)
                    m_api = api;
                else
                    for (unsigned name : names)
                        if (name) api.del(1, &name);
            }
        }

        bool attempted() const { return m_attempted; }
        bool available() const { return static_cast<bool>(m_api); }

        template <class Emit>
        void beginFrame(Frame frame, Emit emit)
        {
            if (!m_api)
                return;
            // Only here, before starting any query in the new frame, may
            // results be read. Query names still pending stay reserved.
            if (disjoint())
                dropPending();
            std::array<Sample, Capacity> completed{};
            size_t ready = 0;
            for (auto &slot : m_slots)
            {
                if (!slot.pending)
                    continue;
                unsigned available = 0;
                m_api.available(slot.name, kResultAvailable, &available);
                if (!available)
                    continue;
                m_api.result(slot.name, kResult, &slot.sample.gpuNs);
                completed[ready++] = slot.sample;
                slot.pending = false;
            }
            // GLES timer timestamps spanning a clock-disjoint event are not
            // trustworthy. Check before publishing the retrieved batch too.
            if (disjoint())
            {
                m_dropped += ready;
                ready = 0;
                dropPending();
            }
            for (size_t i = 0; i < ready; ++i)
                emit(completed[i]);
            if (m_dropped)
            {
                std::fprintf(stderr, "[gl-timer] context=%s dropped=%llu\n", m_context,
                             static_cast<unsigned long long>(m_dropped));
                m_dropped = 0;
            }
            m_frame = frame;
        }

        void beginFrame(Frame frame)
        {
            beginFrame(frame, [this](const Sample &sample) {
                std::fprintf(stderr, "[gl-timer] context=%s idKind=%s id=%llu vblank=%llu source=%s revision=%llu pass=%s gpuNs=%llu\n",
                             m_context, m_context,
                             static_cast<unsigned long long>(sample.frame.id),
                             static_cast<unsigned long long>(sample.frame.vblank), sample.frame.source,
                             static_cast<unsigned long long>(sample.frame.revision),
                             sample.pass, static_cast<unsigned long long>(sample.gpuNs));
            });
        }

        // GL_TIME_ELAPSED queries cannot nest. A nested pass is included in
        // its parent's time; we deliberately don't create per-draw queries.
        bool begin(const char *pass)
        {
            if (!m_api || m_active != Capacity)
                return false;
            for (size_t i = 0; i < Capacity; ++i)
            {
                const size_t index = (m_cursor + i) % Capacity;
                auto &slot = m_slots[index];
                if (slot.pending)
                    continue;
                slot.sample = {m_frame, pass, 0};
                m_api.begin(kTimeElapsed, slot.name);
                m_active = index;
                m_cursor = (index + 1) % Capacity;
                return true;
            }
            ++m_dropped;
            return false;
        }

        void end()
        {
            if (!m_api || m_active == Capacity)
                return;
            m_api.end(kTimeElapsed);
            m_slots[m_active].pending = true;
            m_active = Capacity;
        }

        // For a lost/replaced context; query names cannot be deleted in a
        // different context. The destroyed GL context owns their lifetime.
        void abandon()
        {
            if (m_api)
            {
                dropPending();
                if (m_active != Capacity) ++m_dropped;
                if (m_dropped)
                    std::fprintf(stderr, "[gl-timer] context=%s dropped=%llu\n", m_context,
                                 static_cast<unsigned long long>(m_dropped));
            }
            m_api = {};
            m_slots = {};
            m_frame = {};
            m_active = Capacity;
            m_cursor = 0;
            m_dropped = 0;
            m_attempted = false;
        }

        void shutdown()
        {
            if (m_api)
            {
                end();
                std::array<unsigned, Capacity> names{};
                for (size_t i = 0; i < Capacity; ++i)
                    names[i] = m_slots[i].name;
                // Never wait for tail samples at shutdown.
                m_api.del(static_cast<int>(Capacity), names.data());
            }
            abandon();
        }
    };

    template <size_t Capacity = 128>
    class Scope
    {
        Pool<Capacity> &m_pool;
        bool m_active;
    public:
        Scope(Pool<Capacity> &pool, const char *pass) : m_pool(pool), m_active(pool.begin(pass)) {}
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;
        ~Scope() { if (m_active) m_pool.end(); }
    };
}
