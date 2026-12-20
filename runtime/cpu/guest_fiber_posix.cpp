#include "guest_fiber.h"
#include "../kernel/memory.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <ucontext.h>
#include <unordered_map>

namespace mojorecomp::fiber {
namespace {

constexpr std::size_t kHostFiberStackSize = 4u * 1024u * 1024u;

struct Fiber {
    ucontext_t host{};
    std::unique_ptr<uint8_t[]> stack;
    uint32_t guest = 0;
    uint32_t stackLimit = 0;
    uint32_t pendingTarget = 0;
};

struct ThreadFibers {
    std::unordered_map<uint32_t, std::unique_ptr<Fiber>> fibers;
    Fiber* root = nullptr;
    Fiber* current = nullptr;
    PPCContext* context = nullptr;
};

thread_local ThreadFibers state;

[[noreturn]] void Fail(const char* message) {
    std::fprintf(stderr, "[cpu fiber] %s (host error %d)\n", message, errno);
    std::abort();
}

void SynchronizeGuestFloatingPointState(PPCContext& ctx) {
    // ucontext switches the native floating-point register state. Reapply the
    // guest FPSCR after returning so generated code observes its expected mode.
    ctx.fpscr.setcsr(ctx.fpscr.csr);
}

[[noreturn]] void Enter() {
    auto& ctx = *state.context;
    SynchronizeGuestFloatingPointState(ctx);
    auto* entry = g_guestMemory.FindFunction(static_cast<uint32_t>(ctx.lr));
    if (!entry)
        Fail("new fiber entry is not registered");
    std::fprintf(stderr, "[cpu fiber] enter context=%08X pc=%08X sp=%08X\n",
                 state.current->guest, uint32_t(ctx.lr), ctx.r1.u32);
    entry(ctx, g_guestMemory.base);
    Fail("guest fiber entry returned without terminating or yielding");
}

void InitializeFiberContext(Fiber& fiber, PPCContext& ctx) {
    if (getcontext(&fiber.host) != 0)
        Fail("getcontext failed");
    fiber.stack = std::make_unique<uint8_t[]>(kHostFiberStackSize);
    fiber.host.uc_stack.ss_sp = fiber.stack.get();
    fiber.host.uc_stack.ss_size = kHostFiberStackSize;
    fiber.host.uc_stack.ss_flags = 0;
    fiber.host.uc_link = nullptr;
    state.context = &ctx;
    makecontext(&fiber.host, Enter, 0);
}

} // namespace

void Begin(PPCContext& ctx, uint32_t target, uint32_t pcr) {
    uint8_t* base = g_guestMemory.base;
    const uint32_t thread = PPC_LOAD_U32(pcr + 0x100);
    const uint32_t source = PPC_LOAD_U32(thread + 0x164);
    if (!source || !target)
        Fail("switch requires initialized source and target contexts");

    if (!state.root) {
        auto root = std::make_unique<Fiber>();
        root->guest = source;
        if (getcontext(&root->host) != 0)
            Fail("getcontext for root fiber failed");
        state.root = state.current = root.get();
        state.context = &ctx;
        state.fibers.emplace(source, std::move(root));
    }

    if (state.context != &ctx)
        Fail("guest PPC context changed during a native fiber switch");

    if (state.current->guest != source) {
        // The guest may convert its original thread into a new guest descriptor
        // and later resume the same native root stack.
        if (state.current != state.root || state.fibers.contains(source))
            Fail("guest and native fiber identities disagree");
        auto node = state.fibers.extract(state.root->guest);
        node.key() = source;
        state.root->guest = source;
        state.fibers.insert(std::move(node));
    }
    state.current->pendingTarget = target;
}

void Commit(PPCContext& ctx, uint32_t sp, uint32_t thread,
            uint32_t allocationBase, uint32_t stackBase, uint32_t stackLimit) {
    uint8_t* base = g_guestMemory.base;
    Fiber* source = state.current;
    if (!source || !source->pendingTarget || state.context != &ctx)
        Fail("commit without matching begin");
    const uint32_t targetAddress = source->pendingTarget;
    source->pendingTarget = 0;
    if (PPC_LOAD_U32(thread + 0x164) != targetAddress)
        Fail("guest switch did not publish the target context");

    // Keep the Xbox kernel's published stack fields and PPC register restore
    // semantics in the translated guest routine.
    PPC_STORE_U32(thread + 0xD0, allocationBase);
    PPC_STORE_U32(thread + 0x5C, stackBase);
    PPC_STORE_U32(thread + 0x60, stackLimit);
    ctx.r1.u64 = sp;
    if (source->guest == targetAddress)
        return;

    auto found = state.fibers.find(targetAddress);
    if (found == state.fibers.end()) {
        if (!g_guestMemory.FindFunction(static_cast<uint32_t>(ctx.lr)))
            Fail("new fiber resume PC has no native entry");
        auto target = std::make_unique<Fiber>();
        target->guest = targetAddress;
        target->stackLimit = stackLimit;
        InitializeFiberContext(*target, ctx);
        found = state.fibers.emplace(targetAddress, std::move(target)).first;
    }

    state.current = found->second.get();
    if (swapcontext(&source->host, &state.current->host) != 0)
        Fail("swapcontext failed");
    if (state.current != source)
        Fail("resumed the wrong native fiber");
    SynchronizeGuestFloatingPointState(ctx);
}

void ReleaseStack(uint32_t stackLimit) {
    for (auto it = state.fibers.begin(); it != state.fibers.end(); ++it) {
        Fiber* fiber = it->second.get();
        if (fiber == state.root || fiber->stackLimit != stackLimit)
            continue;
        if (fiber == state.current)
            Fail("attempt to delete the active fiber stack");
        state.fibers.erase(it);
        return;
    }
}

void Shutdown() {
    if (!state.root)
        return;
    if (state.current != state.root)
        Fail("thread teardown must occur on its original native stack");
    state.fibers.clear();
    state.root = state.current = nullptr;
    state.context = nullptr;
}

} // namespace mojorecomp::fiber
