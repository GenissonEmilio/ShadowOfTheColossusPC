#include "gl_timer_pool.h"

#include <cassert>
#include <vector>

namespace
{
    unsigned active = 0, created = 0, deleted = 0;
    unsigned reads = 0, availabilityChecks = 0;
    bool ready[8]{};
    bool disjoint = false;
    void gen(int count, unsigned *names)
    {
        for (int i = 0; i < count; ++i) names[i] = ++created;
    }
    void del(int count, const unsigned *) { deleted += count; }
    void begin(unsigned target, unsigned name)
    {
        assert(!active && target == gl_profile::kTimeElapsed);
        active = name;
        ready[name] = false;
    }
    void end(unsigned target)
    {
        assert(active && target == gl_profile::kTimeElapsed);
        active = 0;
    }
    void available(unsigned name, unsigned target, unsigned *value)
    {
        assert(!active && target == gl_profile::kResultAvailable);
        ++availabilityChecks;
        *value = ready[name];
    }
    void result(unsigned name, unsigned target, uint64_t *value)
    {
        assert(!active && ready[name] && target == gl_profile::kResult);
        ++reads;
        *value = name * 100;
    }
    void integer(unsigned key, int *value)
    {
        assert(key == gl_profile::kGpuDisjoint);
        *value = std::exchange(disjoint, false);
    }
}

int main()
{
    using namespace gl_profile;
    Pool<2> pool("render");
    pool.initialize({});
    assert(!pool.available() && !pool.begin("unsupported"));
    pool.shutdown();
    pool.initialize(Api{gen, del, begin, end, available, result, integer, true});
    assert(pool.available() && created == 2);
    std::vector<Sample> samples;
    const auto emit = [&](const Sample &s) { samples.push_back(s); };
    pool.beginFrame({1, 20, 0}, emit);
    {
        Scope scope(pool, "geometry");
        assert(active == 1);
        { Scope nested(pool, "nested"); }
        assert(active == 1);
    }
    { Scope scope(pool, "shadow"); }
    assert(!pool.begin("full") && reads == 0 && availabilityChecks == 0);
    pool.beginFrame({2, 21, 6}, emit);
    assert(reads == 0 && samples.empty() && availabilityChecks == 2);
    assert(!pool.begin("still-full"));
    ready[2] = true;
    pool.beginFrame({3, 22, 7}, emit);
    assert(reads == 1 && samples.size() == 1);
    assert(samples[0].frame.id == 1 && samples[0].frame.vblank == 20 &&
           samples[0].frame.revision == 0 && samples[0].gpuNs == 200);
    assert(std::strcmp(samples[0].pass, "shadow") == 0);
    { Scope scope(pool, "bloom"); }
    // A disjoint GPU clock invalidates even completed-but-unread queries.
    ready[1] = ready[2] = true;
    disjoint = true;
    pool.beginFrame({4, 1, 8}, emit); // guest restore may rewind VBlank
    assert(reads == 1 && samples.size() == 1);
    { Scope scope(pool, "publish"); }
    ready[1] = ready[2] = true;
    pool.beginFrame({5, 2, 9}, emit);
    assert(reads == 2 && samples.back().frame.id == 4);
    assert(samples.back().frame.revision == 8 && samples.back().frame.vblank == 1);
    pool.shutdown();
    assert(deleted == created && !pool.available() && !pool.attempted());
    std::puts("PASS: bounded async GL timers, nested scope, disjoint and frame IDs");
}
