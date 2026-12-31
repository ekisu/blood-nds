// Link Blood's rewritten shards in order. Write the live program as numbered
// bitcode files, each with everything opt and llc need to build one object.
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/DiagnosticInfo.h>
#include <llvm/IR/DiagnosticPrinter.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Module.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Linker/Linker.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/ThreadPool.h>
#include <llvm/Support/xxhash.h>
#include <llvm/Transforms/IPO/GlobalDCE.h>
#include <llvm/Transforms/IPO/Internalize.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
using namespace llvm;

static constexpr unsigned parts = 24;
static constexpr unsigned small = 80;
using Owners = DenseMap<const GlobalValue *, unsigned>;

static std::string writePart(const Module &m, unsigned p, StringRef dir) {
    auto path = (dir + "/" + Twine(p) + ".bc").str();
    std::error_code ec;
    raw_fd_ostream out(path, ec);
    if (ec) return path + ": " + ec.message();
    WriteBitcodeToFile(m, out);
    out.close();
    ec = out.error();
    out.clear_error(); // An unhandled write error is fatal in LLVM's destructor.
    return ec ? path + ": " + ec.message() : "";
}

// The DS stack needs LLVM to know which calls let a pointer escape. Without the
// callee's attributes, even a copy of a whole game can survive in the caller.
static Error inferAttributes(Module &m, PassBuilder &pb) {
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
    if (auto err = pb.parsePassPipeline(pm, "cgscc(function-attrs)")) return err;
    pm.run(m, modules);
    return Error::success();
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

static std::string emit(Module &m, const Owners &part, unsigned p, StringRef dir) {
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
    return writePart(*mod, p, dir);
}

// Cloning mutates the LLVMContext. Share only the bitcode between workers;
// each reads it once and reuses its own module for several parts.
static std::string distribute(Module &m, StringRef dir) {
    SmallVector<char, 0> bytes;
    raw_svector_ostream stream(bytes);
    WriteBitcodeToFile(m, stream, /*ShouldPreserveUseListOrder=*/true);
    MemoryBufferRef image(stream.str(), "blood");
    auto strategy = hardware_concurrency(8);
    strategy.Limit = true;
    DefaultThreadPool pool(strategy);
    const unsigned workers = pool.getMaxConcurrency();
    SmallVector<std::shared_future<std::string>> jobs;
    for (unsigned i = 0; i < workers; ++i) {
        jobs.push_back(pool.async([=]() -> std::string {
            LLVMContext ctx;
            auto src = parseBitcodeFile(image, ctx);
            if (!src) return toString(src.takeError());
            auto part = assign(**src);
            for (unsigned p = i; p < parts; p += workers) {
                auto err = emit(**src, part, p, dir);
                if (!err.empty()) return err;
            }
            return {};
        }));
    }
    pool.wait();
    for (auto &job : jobs)
        if (!job.get().empty()) return job.get();
    return {};
}

static std::string splitProgram(StringRef dir, StringRef groups) {
    if (dir.empty() || groups.empty()) return "expected a directory and input files";
    std::string diagnostic;
    LLVMContext ctx;
    // LLVM's default error handler exits the host on a link error.
    ctx.setDiagnosticHandlerCallBack([](const DiagnosticInfo *info, void *data) {
        if (info->getSeverity() != DS_Error) return;
        raw_string_ostream text(*static_cast<std::string *>(data));
        DiagnosticPrinterRawOStream printer(text);
        info->print(printer);
    }, &diagnostic, true);
    Module m("blood", ctx);
    while (!groups.empty()) {
        auto [name, rest] = groups.split('\0');
        groups = rest;
        SMDiagnostic err;
        auto src = parseIRFile((dir + "/" + name).str(), err, ctx);
        if (!src) {
            raw_string_ostream text(diagnostic);
            err.print(nullptr, text);
            return diagnostic;
        }
        if (Linker::linkModules(m, std::move(src)))
            return diagnostic.empty() ? "could not link " + name.str() : diagnostic;
    }
    internalizeModule(m, [](const GlobalValue &g) { return g.getName() == "blood_main"; });
    PassBuilder pb;
    ModuleAnalysisManager am;
    pb.registerModuleAnalyses(am);
    GlobalDCEPass().run(m, am);
    // Keep whole-program inlining when there is little work per part. Splitting
    // small programs slowed down 3D and file reads on the emulated DS.
    if (m.getInstructionCount() < 96 * 1024) return writePart(m, 0, dir);
    if (auto err = inferAttributes(m, pb)) return toString(std::move(err));
    return distribute(m, dir);
}

// The three slices are borrowed for this call only. Never change the caller's
// working directory or let an exception cross the C ABI.
extern "C" uint32_t nds_llvm_split(const char *dir, size_t dirLen, const char *groups,
                                   size_t groupsLen, char *out, size_t capacity) noexcept {
    auto report = [&](StringRef message) {
        auto n = std::min(capacity, message.size());
        if (n) std::memcpy(out, message.data(), n);
        return static_cast<uint32_t>(n);
    };
    try {
        return report(splitProgram({dir, dirLen}, {groups, groupsLen}));
    } catch (const std::exception &e) {
        return report(e.what());
    } catch (...) {
        return report("could not split the program");
    }
}
