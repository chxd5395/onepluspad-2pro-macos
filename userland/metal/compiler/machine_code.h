// SPDX-License-Identifier: BSD-2-Clause-Patent
// NIR into what the back end loads, by Turnip's compiler. No device is involved.
#pragma once
#include "translator.h"

struct tu_compiler;

namespace compiler {

class CodeGenerator {
public:
    CodeGenerator();
    ~CodeGenerator();
    const nir_shader_compiler_options *options() const;

    // Consumes the shaders of one Metal stage, in pipeline order: one, or vertex, tessellation control and evaluation. Appends the
    // code of each and completes the header. A maxTotalThreads of zero leaves the limit of a threadgroup open. Returns how often the code
    // reaches private memory.
    unsigned generate(std::vector<nir_shader *> shaders, const shader::CompileKey &, unsigned maxTotalThreads, shader::CompiledStage &, std::vector<uint8_t> &code);

private:
    struct State;
    std::unique_ptr<State> state;
};

}  // namespace compiler
