// blood-nds-split *.group : link the rewritten shards in order. Write the live program as
// numbered bitcode files, each with everything opt and llc need to build one object.
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Module.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Linker/Linker.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/xxhash.h>
#include <llvm/Transforms/IPO/GlobalDCE.h>
#include <llvm/Transforms/IPO/Internalize.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <sys/wait.h>
#include <unistd.h>
using namespace llvm;

static constexpr unsigned parts = 24;
static constexpr unsigned small = 80;
using Owners = DenseMap<const GlobalValue *, unsigned>;

static int writePart(const Module &m, unsigned p) {
    std::error_code ec;
    raw_fd_ostream out(std::to_string(p) + ".bc", ec);
    if (ec) {
        errs() << "blood-nds-split: " << ec.message() << "\n";
        return 1;
    }
    WriteBitcodeToFile(m, out);
    out.close();
    return out.has_error();
}

// The DS stack needs LLVM to know which calls let a pointer escape. Without the
// callee's attributes, even a copy of a whole game can survive in the caller.
static void inferAttributes(Module &m, PassBuilder &pb) {
    LoopAnalysisManager loops;
    FunctionAnalysisManager functions;
    CGSCCAnalysisManager calls;
    ModuleAnalysisManager modules;
    pb.registerModuleAnalyses(modules);
    pb.registerLoopAnalyses(loops);
    pb.registerFunctionAnalyses(functions);
    pb.registerCGSCCAnalyses(calls);
    pb.crossRegisterProxies(loops, functions, calls, modules);
    ModulePassManager pm;
    cantFail(pb.parsePassPipeline(pm, "cgscc(function-attrs)"));
    pm.run(m, modules);
}

// A Blood name starts with blood$package_namespace. Keep medium-sized namespaces
// together so LLVM can inline their loops and specialize helpers for constant
// arguments. Reserve at least half the parts for the rest, hashed by symbol.
static Owners assign(Module &m) {
    Owners part;
    DenseMap<StringRef, unsigned> sizes, ids;
    for (auto &f : m)
        if (!f.isDeclaration()) sizes[f.getName().split('.').first] += f.getInstructionCount();
    unsigned used = 0;
    for (auto &f : m) {
        auto name = f.getName().split('.').first;
        if (!f.isDeclaration() && sizes[name] >= 3000 && sizes[name] < 16384 &&
            !ids.count(name) && used < parts / 2)
            ids[name] = used++;
    }
    for (auto &g : m.global_values()) {
        if (g.isDeclaration()) continue;
        auto name = g.getName();
        auto it = ids.find(name.split('.').first);
        if (!isa<Function>(g)) part[&g] = xxHash64(name) % parts;
        else if (it != ids.end()) part[&g] = it->second;
        else part[&g] = used + xxHash64(name) % (parts - used);
    }
    // Keep small single-use helpers near the caller, even across namespaces.
    // Bound both size and chain length to avoid enormous stack frames.
    for (int depth = 0; depth < 12; ++depth) {
        for (auto &f : m) {
            if (f.isDeclaration() || !f.hasOneUse() || f.getInstructionCount() >= 160 ||
                f.hasFnAttribute(Attribute::NoInline)) continue;
            if (auto *u = dyn_cast<Instruction>(*f.user_begin())) part[&f] = part[u->getFunction()];
        }
    }
    // A reference in a constant or in a small function copied for inlining can
    // travel to another part too. Hide and prefix exports: Blood defines malloc!
    for (auto &g : m.global_values()) {
        if (!g.hasLocalLinkage()) continue;
        for (auto *u : g.users()) {
            auto *i = dyn_cast<Instruction>(u);
            if (!i || i->getFunction()->getInstructionCount() < small || part[i->getFunction()] != part[&g]) {
                g.setName("__nds_" + g.getName());
                g.setLinkage(GlobalValue::ExternalLinkage);
                g.setVisibility(GlobalValue::HiddenVisibility);
                break;
            }
        }
    }
    return part;
}

static int emit(Module &m, const Owners &part, unsigned p) {
    DenseSet<const GlobalValue *> keep;
    SmallVector<Function *> todo;
    for (auto &f : m)
        if (!f.isDeclaration() && part.lookup(&f) == p) todo.push_back(&f);
    while (!todo.empty()) {
        auto *f = todo.pop_back_val();
        if (!keep.insert(f).second) continue;
        for (auto &i : instructions(f)) {
            auto *call = dyn_cast<CallBase>(&i);
            auto *callee = call ? call->getCalledFunction() : nullptr;
            if (callee && !callee->isDeclaration() && !callee->hasLocalLinkage() &&
                !callee->hasFnAttribute(Attribute::NoInline) && callee->getInstructionCount() < small)
                todo.push_back(callee);
        }
    }
    ValueToValueMapTy map;
    auto mod = CloneModule(m, map, [&](const GlobalValue *g) { return part.lookup(g) == p || keep.contains(g); });
    // Copies can be inlined but must never supply a second symbol. Omit unused
    // declarations too, so unrelated signature changes leave the cache key alone.
    for (auto *g : keep)
        if (part.lookup(g) != p) cast<Function>(map[g])->setLinkage(GlobalValue::AvailableExternallyLinkage);
    for (auto &f : make_early_inc_range(*mod))
        if (f.isDeclaration() && f.use_empty()) f.eraseFromParent();
    for (auto &g : make_early_inc_range(mod->globals()))
        if (g.isDeclaration() && g.use_empty()) g.eraseFromParent();
    return writePart(*mod, p);
}

int main(int argc, char **argv) {
    LLVMContext ctx;
    Module m("blood", ctx);
    for (int i = 1; i < argc; ++i) {
        SMDiagnostic err;
        auto src = parseIRFile(argv[i], err, ctx);
        if (!src) {
            err.print(argv[0], errs());
            return 1;
        }
        if (Linker::linkModules(m, std::move(src))) return 1;
    }
    internalizeModule(m, [](const GlobalValue &g) { return g.getName() == "blood_main"; });
    PassBuilder pb;
    ModuleAnalysisManager am;
    pb.registerModuleAnalyses(am);
    GlobalDCEPass().run(m, am);
    // Keep whole-program inlining when there is little work per part. Splitting
    // small programs slowed down 3D and file reads on the emulated DS.
    if (m.getInstructionCount() < 96 * 1024) return writePart(m, 0);

    inferAttributes(m, pb);
    auto part = assign(m);
    // LLVMContext is mutable. Fork so each worker has its own copy on write.
    constexpr unsigned workers = 8;
    unsigned started = 0;
    for (; started < workers; ++started) {
        pid_t pid = fork();
        if (pid < 0) { perror("blood-nds-split: fork"); break; }
        if (!pid) {
            for (unsigned p = started; p < parts; p += workers)
                if (emit(m, part, p)) _exit(1);
            _exit(0);
        }
    }
    bool failed = started != workers;
    for (unsigned i = 0; i < started; ++i) {
        int status;
        if (wait(&status) < 0 || status) failed = true;
    }
    return failed;
}
