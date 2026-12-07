#include "MiniTest.h"
#include <cstdlib>
#include <iostream>

void register_code_generator_tests();
void register_compact_codegen_tests();
void register_compact_recompiler_tests();
void register_r5900_decoder_tests();
void register_elf_analyzer_tests();
void register_pad_input_tests();
void register_ps2_runtime_io_tests();
void register_ps2_runtime_kernel_tests();
void register_ps2_runtime_interrupt_tests();
void register_ps2_memory_tests();
void register_ps2_vu1_tests();
void register_ps2_vu_tests();
void register_ps2_gs_tests();
void register_ps2_iop_tests();
void register_ps2_sif_rpc_tests();
void register_ps2_sif_dma_tests();
void register_ps2_recompiler_tests();
void register_ps2_runtime_expansion_tests();
void register_pal_video_timing_tests();
void reset_ps2_test_function_table();
bool write_signed_branch_execution_fixture(const std::string &directory);

int main(int argc, char **argv)
{
    // Generate just the synthetic codegen fixture; avoid rerunning the full
    // runtime/VU/GS suite when CTest compiles and executes this emitted code.
    if (argc == 3 && std::string(argv[1]) == "--signed-branch-fixture")
        return write_signed_branch_execution_fixture(argv[2]) ? 0 : 1;

    if (argc == 2 && std::string(argv[1]) == "--compact-codegen")
    {
        register_compact_codegen_tests();
        register_compact_recompiler_tests();
        return MiniTest::Run();
    }

    MiniTest::BeforeEach(reset_ps2_test_function_table);
    if (argc == 2 && std::string(argv[1]) == "--vu1")
    {
        register_ps2_vu1_tests();
        const int result = MiniTest::Run();
        std::cout.flush();
        std::cerr.flush();
        std::_Exit(result);
    }
    register_pal_video_timing_tests();
    if (argc == 2 && std::string(argv[1]) == "--pal-video-timing")
        return MiniTest::Run();

    register_code_generator_tests();
    register_r5900_decoder_tests();
    register_elf_analyzer_tests();
    register_pad_input_tests();
    register_ps2_runtime_io_tests();
    register_ps2_runtime_kernel_tests();
    register_ps2_runtime_interrupt_tests();
    register_ps2_memory_tests();
    register_ps2_vu1_tests();
    register_ps2_vu_tests();
    register_ps2_gs_tests();
    register_ps2_iop_tests();
    register_ps2_sif_rpc_tests();
    register_ps2_sif_dma_tests();
    register_ps2_recompiler_tests();
    register_ps2_runtime_expansion_tests();
    int res = MiniTest::Run();
    std::cout.flush();
    std::cerr.flush();
    std::_Exit(res);
}
