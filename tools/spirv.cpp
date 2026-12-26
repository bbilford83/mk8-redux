// glslang and SPIRV-Tools as one function, so that their start-up is paid once and not for every shader: what
// "glslangValidator -V" and, with -DSMALL, "spirv-opt --strip-debug -Os" make, word for word. For tools/makeshaders.c.
#include "SPIRV/GlslangToSpv.h"
#include "glslang/Public/ResourceLimits.h"
#include "glslang/Public/ShaderLang.h"
#ifdef SMALL
#include "spirv-tools/optimizer.hpp"
#endif
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" void spirv_start(void) { glslang::InitializeProcess(); }
extern "C" void spirv_end(void) { glslang::FinalizeProcess(); }
// From many threads at once. small: also what spirv-opt does. NULL: it doesn't compile. The caller frees it.
extern "C" uint32_t *spirv_make(const char *text, bool pixel, bool small, uint32_t *bytes) {
    const EShLanguage stage = pixel ? EShLangFragment : EShLangVertex;
    const EShMessages rules = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
    std::vector<unsigned int> code;
    {
        glslang::TShader shader(stage);
        glslang::TProgram program;
        shader.setStrings(&text, 1);
        shader.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 100);
        shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
        shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
        if (!shader.parse(GetDefaultResources(), 100, false, rules)) { fprintf(stderr, "%s\n", shader.getInfoLog()); return nullptr; }
        program.addShader(&shader);
        if (!program.link(rules) || !program.mapIO()) { fprintf(stderr, "%s\n", program.getInfoLog()); return nullptr; }
        glslang::SpvOptions options;
        options.disableOptimizer = true;
        glslang::GlslangToSpv(*program.getIntermediate(stage), code, &options);
    }
#ifdef SMALL
    if (small) {
        spvtools::Optimizer optimizer(SPV_ENV_UNIVERSAL_1_6);
        optimizer.RegisterPass(spvtools::CreateStripDebugInfoPass()).RegisterSizePasses(true);
        spvtools::OptimizerOptions options; options.set_run_validator(false);
        std::vector<uint32_t> less;
        if (optimizer.Run(code.data(), code.size(), &less, options)) code.swap(less);
    }
#else
    if (small) { fprintf(stderr, "this one can't make small shaders\n"); return nullptr; }
#endif
    *bytes = static_cast<uint32_t>(code.size() * 4);
    uint32_t *out = static_cast<uint32_t *>(malloc(*bytes));
    if (out) memcpy(out, code.data(), *bytes);
    return out;
}
