#include "../../PS2Recomp/ps2xRuntime/src/lib/native/native_gl_memory_policy.h"

#include <cstdlib>

using namespace native_renderer::detail;

static_assert(androidGlCanStageUpload(32, 16, 48));
static_assert(!androidGlCanStageUpload(32, 17, 48));
static_assert(!androidGlCanStageUpload(48, 1, 48));
static_assert(androidGlCanStageUpload(0, 96, 48));
static_assert(!androidGlCanStageUpload(96, 1, 48));
static_assert(androidGlCanStageUpload(0, 1, 0));
static_assert(!androidGlCanStageUpload(1, 1, 0));
static_assert(!androidGlCanStageUpload(kGlCacheUnlimited - 1, 2, kGlCacheUnlimited));

int main()
{
    constexpr uint64_t fourGiB = 4096u * kGlMemoryMiB;
    const auto small = androidGlMemoryPolicy(fourGiB, nullptr, nullptr);
    const auto unknown = androidGlMemoryPolicy(0, nullptr, nullptr);
    const auto larger = androidGlMemoryPolicy(fourGiB + 1u, nullptr, nullptr);
    const auto overridden = androidGlMemoryPolicy(fourGiB, "0", "2.5");
    const auto explicitBudget = androidGlMemoryPolicy(fourGiB * 2u, "384", "0");
    const auto invalid = androidGlMemoryPolicy(fourGiB, "-1", "inf");
    const bool ok = small.cacheBudget == 192u * kGlMemoryMiB && small.uploadBatchBytes == 16u * kGlMemoryMiB &&
                    small.uploadLimit == 48u * kGlMemoryMiB && unknown.cacheBudget == small.cacheBudget &&
                    unknown.uploadLimit == small.uploadLimit && larger.cacheBudget == kGlCacheUnlimited &&
                    larger.uploadBatchBytes == 64u * kGlMemoryMiB && larger.uploadLimit == 192u * kGlMemoryMiB &&
                    overridden.cacheBudget == kGlCacheUnlimited && overridden.uploadBatchBytes == 5u * kGlMemoryMiB / 2u &&
                    overridden.uploadLimit == 15u * kGlMemoryMiB / 2u && explicitBudget.cacheBudget == 384u * kGlMemoryMiB &&
                    explicitBudget.uploadBatchBytes == 0 && explicitBudget.uploadLimit == 0 &&
                    invalid.cacheBudget == small.cacheBudget && invalid.uploadLimit == small.uploadLimit;
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
