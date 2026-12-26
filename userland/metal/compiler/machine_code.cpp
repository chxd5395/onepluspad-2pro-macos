// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "machine_code.h"

#include <algorithm>
#include <mutex>
#include <utility>

#include "tu_descriptor_set.h"
#include "tu_shader.h"
#include "util/blob.h"
#include "vk_alloc.h"

namespace compiler {

struct CodeGenerator::State {
    struct fd_dev_id id{};
    struct fd_dev_info info{};
    tu_compiler compiler{};
};

CodeGenerator::CodeGenerator() : state(std::make_unique<State>()) {
    state->id.chip_id = shader::chipID;
    state->info = fd_dev_info(&state->id);
    tu_compiler_options options{};
    options.no_multi_pos = true;                       // or the most views allowed would be what every draw has
    if (tu_compiler_init(&state->compiler, &state->id, &state->info, &options, state->info.props.max_sets - 1, state->info.props.supports_double_threadsize, shader::ucheTrapBase,
                         vk_default_allocator()) != VK_SUCCESS)
        throw Refusal("The GPU's compiler does not start");
    // Turnip's is Vulkan's limit, and numbers known to be that small are multiplied as 16 bits. Metal and the GPU go on beyond it.
    std::ranges::fill(state->compiler.ir3->nir_options.max_workgroup_count, 0);
}

CodeGenerator::~CodeGenerator() { tu_compiler_finish(&state->compiler); }

const nir_shader_compiler_options *CodeGenerator::options() const { return ir3_get_compiler_options(state->compiler.ir3); }

namespace {

// Slots of the argument record lead to descriptors that exist whether or not the code that uses them runs.
bool fromRecord(nir_def *slot) {
    auto scalar = nir_scalar_resolved(slot, 0);
    while (nir_scalar_is_alu(scalar) && (nir_scalar_alu_op(scalar) == nir_op_u2u32 || nir_scalar_alu_op(scalar) == nir_op_u2u64 || nir_scalar_alu_op(scalar) == nir_op_iadd))
        scalar = nir_scalar_chase_alu_src(scalar, 0);
    return nir_scalar_is_intrinsic(scalar) && nir_scalar_intrinsic_op(scalar) == nir_intrinsic_load_deref &&
           (nir_intrinsic_access(nir_instr_as_intrinsic(nir_def_instr(scalar.def))) & ACCESS_CAN_SPECULATE);
}

nir_def *descriptor(nir_builder *b, nir_def *slot) {
    return nir_bindless_resource_ir3(b, 32, slot, .desc_set = 0, .access = fromRecord(slot) ? ACCESS_CAN_SPECULATE : gl_access_qualifier(0));
}

bool useDescriptors(nir_builder *b, nir_instr *instruction, void *) {
    b->cursor = nir_before_instr(instruction);
    if (instruction->type == nir_instr_type_tex) {
        auto *tex = nir_instr_as_tex(instruction);
        bool progress = false;
        for (unsigned i = 0; i < tex->num_srcs; ++i) {
            const auto kind = tex->src[i].src_type;
            if (kind != nir_tex_src_texture_heap_offset && kind != nir_tex_src_sampler_heap_offset) continue;
            nir_src_rewrite(&tex->src[i].src, descriptor(b, tex->src[i].src.ssa));
            tex->src[i].src_type = kind == nir_tex_src_texture_heap_offset ? nir_tex_src_texture_handle : nir_tex_src_sampler_handle;
            progress = true;
        }
        return progress;
    }
    if (instruction->type != nir_instr_type_intrinsic) return false;
    auto *image = nir_instr_as_intrinsic(instruction);
    switch (image->intrinsic) {
    case nir_intrinsic_image_heap_load: case nir_intrinsic_image_heap_store: case nir_intrinsic_image_heap_atomic: case nir_intrinsic_image_heap_atomic_swap:
        nir_rewrite_image_intrinsic(image, descriptor(b, image->src[0].ssa), nir_image_intrinsic_type_bindless);
        return true;
    default: return false;
    }
}

struct Compiled {
    tu_shader *stages[MESA_SHADER_STAGES]{};
    bool failed;

    // Consumes the shaders. THREADS are the most that a threadgroup of variable size may have.
    Compiled(tu_compiler &compiler, nir_shader **shaders, const tu_shader_key *keys, uint32_t pushConstantBytes, unsigned threads) {
        tu_pipeline_layout layout{};
        layout.push_constant_size = pushConstantBytes;
        VkPipelineCreationFeedback feedback[MESA_SHADER_STAGES]{};
        compiler.ir3->max_variable_workgroup_size = threads;
        failed = tu_compile_nir(&compiler, shaders, keys, &layout, nullptr, false, stages, nullptr, feedback) != VK_SUCCESS;
    }
    void free(tu_compiler &compiler) const {
        for (auto *s : stages)
            if (s) tu_shader_free(s, compiler.alloc);
    }
    // The accesses to private memory, for want of registers or not, of a compute function that a smaller threadgroup gives more registers.
    unsigned spills() const { return stages[MESA_SHADER_COMPUTE]->variant->has_barrier ? privateAccesses() : 0; }
    unsigned privateAccesses() const {
        unsigned sum = 0;
        for (auto *s : stages)
            if (s) sum += s->variant->info.ldp_count + s->variant->info.stp_count;
        return sum;
    }
};

}  // namespace

unsigned CodeGenerator::generate(std::vector<nir_shader *> shaders, const shader::CompileKey &key, unsigned maxTotalThreads, shader::CompiledStage &stage, std::vector<uint8_t> &code) {
    auto &compiler = state->compiler;
    nir_shader *nir[MESA_SHADER_STAGES]{};
    tu_shader_key keys[MESA_SHADER_STAGES]{};
    for (auto *s : shaders) {
        const auto which = s->info.stage;
        nir[which] = s;
        auto &k = keys[which];
        if (key.amplification > 1) k.multiview_mask = (1u << key.amplification) - 1;
        if (which == MESA_SHADER_FRAGMENT) {           // as Turnip fills it for dynamic rendering with colour input attachments only
            k.dynamic_renderpass = true;
            k.read_only_input_attachments = uint16_t(~BITFIELD_MASK(TU_DYN_INPUT_ATT_OFFSET + MAX_RTS));
        }
        tu_shader_key_subgroup_size(&k, false, false, nullptr, &compiler);
        const unsigned width = state->info.threadsize_base * (k.real_wavesize == IR3_DOUBLE_ONLY ? 2 : 1);
        s->info.api_subgroup_size = s->info.min_subgroup_size = s->info.max_subgroup_size = width;
        if (stage.threadExecutionWidth) splitWaves(s, width, stage.threadExecutionWidth);
        else stage.threadExecutionWidth = width;
        if (which == MESA_SHADER_COMPUTE) orderThreads(s);
        NIR_PASS(_, s, nir_shader_instructions_pass, useDescriptors, nir_metadata_control_flow, nullptr);
        tu_preprocess_nir(&compiler, s, &k);
    }

    // All waves of a threadgroup that has barriers are on the core at once: with 1024 threads each has 12 registers, with 256 the 48 that code
    // can name. What does not fit goes to private memory, which is many times slower. So a function that leaves the limit open and does not
    // fit gets the registers it needs, and its limit is the threads that leaves room for. The driver compiles it again for a program that
    // dispatches more all the same.
    const unsigned most = maxTotalThreads ? std::min(maxTotalThreads, shader::mostThreads) : shader::mostThreads;
    nir_shader *&compute = nir[MESA_SHADER_COMPUTE];
    nir_shader *spare = compute && compute->info.workgroup_size_variable && !maxTotalThreads ? nir_shader_clone(nullptr, compute) : nullptr;
    const uint32_t pushConstantBytes = shader::pushConstantBytes(key.takesCommands);
    Compiled best(compiler, nir, keys, pushConstantBytes, most);
    if (spare && (best.failed || best.spills())) {
        compute = std::exchange(spare, nullptr);
        Compiled roomy(compiler, nir, keys, pushConstantBytes, 256);
        if (!roomy.failed && (best.failed || roomy.spills() < best.spills())) std::swap(best, roomy);
        roomy.free(compiler);
    }
    ralloc_free(spare);

    unsigned written = 0;
    for (auto *s : best.stages) {
        if (!s) continue;
        if (!best.failed) {
            blob bytes;
            blob_init(&bytes);
            tu_shader_write(s, &bytes);
            stage.codeBytes[written++] = bytes.size;
            code.insert(code.end(), bytes.data, bytes.data + bytes.size);
            blob_finish(&bytes);
            if (s->variant->type == MESA_SHADER_COMPUTE)
                stage.maxTotalThreads = s->variant->has_barrier ? std::min<unsigned>(most, s->variant->info.max_waves * s->variant->info.subgroup_size) : most;
        }
    }
    const unsigned accesses = best.failed ? 0 : best.privateAccesses();
    best.free(compiler);
    if (best.failed) throw Refusal("The GPU's compiler does not take this function");
    return accesses;
}

}  // namespace compiler
