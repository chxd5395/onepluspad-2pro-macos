// SPDX-License-Identifier: BSD-2-Clause-Patent
// LLVM IR as Metal's compiler service hands it over, into NIR. LLVM's blocks become NIR gotos, pointers become derefs, and Mesa
// restructures and lowers both. Functions are inlined where they are called.
#pragma once
#include "air.h"
#include "simdgroups.h"

#include <llvm/IR/DataLayout.h>
#include <llvm/IR/InstrTypes.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Operator.h>
#include <llvm/Support/MathExtras.h>
#include <map>
#include <unordered_map>

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"

namespace compiler {

// A scalar, vector or pointer in def, an aggregate's members in members. A pointer to memory of the shader itself is a 32-bit
// deref or offset, one to a buffer a 64-bit deref or address; a texture or sampler is its heap slot, widened to 64 bits.
struct Value {
    nir_def *def = nullptr;
    std::vector<Value> members;
};

inline unsigned heldBits(unsigned bits) { return bits == 1 ? 1 : std::max(8u, unsigned(llvm::PowerOf2Ceil(bits))); }     // of an integer's width

// An 8x8 matrix is a vector of 64 lanes, of which a thread holds the first two: matrix.cpp says which elements those are.
inline bool isMatrix(const llvm::Type *t) {
    auto *v = llvm::dyn_cast<llvm::FixedVectorType>(t);
    auto *lane = v && v->getNumElements() == 64 ? v->getElementType() : nullptr;
    return lane && (lane->isFloatTy() || lane->isHalfTy() || lane->isBFloatTy() || lane->isIntegerTy(1));
}

enum AddressSpace { Private = 0, Device = 1, Constant = 2, Threadgroup = 3, Imageblock = 4, Resources = 8 };

// So many words of a stage's argument record, more bytes past offset.
nir_def *loadRecord(nir_builder *, shader::Stage, uint32_t offset, unsigned words, nir_def *more = nullptr);

nir_def *loadInstance(nir_builder *, nir_def *base);   // Metal's instance_id, which counts from the base instance

// What precedes a post-tessellation vertex function, in tessellation.cpp: Vulkan's vertex and control stages. They hand it the patch
// and the instance it belongs to at patchLocation.
std::vector<nir_shader *> patchStages(const shader::Tessellation &, const shader::Arguments &, const nir_shader_compiler_options *);
constexpr unsigned patchLocation = VARYING_SLOT_PATCH0;

struct Translation {
    std::vector<nir_shader *> stages;                  // the caller frees them with ralloc_free
    shader::CompiledStage stage;                       // all but codeBytes and threadExecutionWidth
};

class Translator {
public:
    Translator(const EntryPoint &, const llvm::Module &, const shader::CompileKey &, const nir_shader_compiler_options *);
    ~Translator();
    Translation run();

    // What builtin emitters use.
    nir_builder b{};
    const EntryPoint &entry;
    const shader::CompileKey &key;
    const llvm::DataLayout &layout;
    shader::CompiledStage stage{};

    Value get(const llvm::Value *);
    nir_def *def(const llvm::Value *value) { return get(value).def; }
    Value zero(llvm::Type *type) { return filled(type, true); }
    nir_def *fit(nir_def *, llvm::Type *, bool isSigned = false);        // to the type's width, and the number of its components

    // memory.cpp
    const glsl_type *type(llvm::Type *);
    const glsl_type *stored(llvm::Type *);             // as memory holds it
    static bool inBuffers(unsigned space) { return space == Device || space == Constant || space == Resources; }
    static unsigned pointerBits(const llvm::Type *t) { return inBuffers(t->getPointerAddressSpace()) ? 64 : 32; }
    nir_deref_instr *deref(const llvm::Value *pointer, llvm::Type *pointee, unsigned align = 0);
    unsigned access(const llvm::Value *pointer, uint64_t bytes);          // what is known of all memory it leads to
    Value load(nir_deref_instr *, llvm::Type *, unsigned access);
    void store(nir_deref_instr *, llvm::Type *, const Value &, unsigned access);
    void copy(const llvm::Value *to, const llvm::Value *from, uint64_t bytes, unsigned toAlign, unsigned fromAlign, bool overlapping);
    void fill(const llvm::Value *to, uint8_t byte, uint64_t bytes, unsigned align);

    // stage_io.cpp
    nir_def *heapSlot(const llvm::Value *resource) { return nir_u2u32(&b, def(resource)); }
    nir_def *recordWords(uint32_t offset, unsigned words) { return loadRecord(&b, entry.stage, offset, words); }
    nir_def *systemValue(llvm::StringRef kind);        // null when no such kind exists in this stage
    nir_def *attachment(unsigned index, llvm::Type *);
    std::optional<unsigned> codedTexture(const llvm::Value *);            // its index, for one that TextureCodes describes
    nir_def *samplerSlot(const llvm::Value *sampler, bool integers);      // for a texture of integers or not
    nir_def *plainSampler(VkFilter);                                      // one that assignArguments foresaw
    void when(nir_def *condition, llvm::function_ref<void()> then);
    nir_def *choose(nir_def *condition, llvm::function_ref<nir_def *()> then, nir_def *otherwise);       // vectors of 32-bit floats

private:
    using Frame = std::unordered_map<const llvm::Value *, Value>;
    using Leaves = std::vector<nir_variable *>;

    // translator.cpp
    Value filled(llvm::Type *, bool zero);
    Value constant(const llvm::Constant *);
    Value call(const llvm::Function &, std::vector<Value> arguments);
    Value callLinked(const llvm::CallInst &);
    Value invoke(const llvm::CallInst &);
    Value instruction(const llvm::Instruction &);
    Value emit(const llvm::Instruction &);
    void branch(const llvm::Instruction *terminator, std::unordered_map<const llvm::BasicBlock *, nir_block *> &, nir_block *after);
    nir_def *compare(const llvm::CmpInst &, nir_def *x, nir_def *y);
    Value select(nir_def *condition, const Value &, const Value &, llvm::Type *);
    nir_block *block();
    void addLeaves(llvm::Type *, bool inShader, Leaves &);
    void put(const Value &, const Leaves &, unsigned &at);
    Value take(llvm::Type *, const Leaves &, unsigned &at);
    void finish();

    // memory.cpp
    nir_def *global(const llvm::GlobalVariable *);
    nir_variable *variableOf(const llvm::GlobalVariable *);
    nir_def *address(const llvm::GEPOperator &);
    nir_def *bytes(const llvm::Value *index, uint64_t stride);
    bool inShader(const llvm::Value *pointer);         // whether it leads to the shader's own memory
    nir_variable_mode mode(const llvm::Value *pointer);
    nir_constant *initializer(const llvm::Constant *);
    void repeat(unsigned count, llvm::function_ref<void(nir_def *)>);
    void lowerMemory();
    bool readTable(nir_builder *, nir_intrinsic_instr *);

    // stage_io.cpp
    void assignArguments();
    Value argument(const Input &);
    std::optional<unsigned> varying(const Item &);
    nir_def *patchInput(unsigned lane);
    Value slots(const Input &, llvm::Type *, unsigned index);
    nir_def *added(nir_def *base, uint32_t offset);    // what a command adds to a first vertex or instance, from that push constant
    uint32_t recordOffset(const Input &, unsigned index);
    std::optional<unsigned> tableElement(nir_def *slot);
    nir_def *shaderInput(unsigned location, llvm::Type *, const Item *);
    nir_def *vertexWeights(bool perspective);
    void numberVertex();
    void output(const Item &, const Value &, llvm::Type *);
    void outputVariable(unsigned location, glsl_base_type, nir_def *, unsigned index = 0);
    nir_def *constantSampler(const shader::SamplerState &);                // one that assignArguments foresaw

    const llvm::Module &module;
    nir_shader *shader = nullptr;
    nir_variable *patch = nullptr;
    nir_function_impl *impl = nullptr;
    Frame *frame = nullptr;
    std::vector<const llvm::Function *> calls;         // the functions being inlined
    std::unordered_map<const llvm::GlobalVariable *, nir_variable *> globals;
    unsigned tableBytes = 16;                          // of the constant tables so far; none is at zero, the null pointer
    bool addressesInTables = false;
    std::unordered_map<const llvm::Type *, const glsl_type *> types;
    std::unordered_map<const nir_def *, unsigned> codedSlots;             // of the coded textures, by the value that holds the slot
    struct Table { uint32_t offset; unsigned first; bool addresses; };
    std::unordered_map<const nir_variable *, Table> tables;               // resource arrays, which stay in the record: variables of nir_var_uniform
    bool privateResources = false;                     // whether pointers to resources may lead to the function's own memory
    const Table *tableOf(nir_deref_instr *);
    const Table *tableOf(nir_def *place) { return nir_def_instr(place)->type == nir_instr_type_deref ? tableOf(nir_def_as_deref(place)) : nullptr; }
    nir_def *tableEntry(nir_builder *, const Table &, nir_def *at);
    nir_def *tableAddress(nir_def *place);
    nir_def *kept(nir_def *pointer, llvm::Type *);     // a pointer as memory holds it
    nir_def *readResource(nir_def *address);
};

}  // namespace compiler
