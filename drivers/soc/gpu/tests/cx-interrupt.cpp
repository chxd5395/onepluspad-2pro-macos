// SPDX-License-Identifier: BSD-2-Clause-Patent
// The CX_MISC interrupt (GIC 112) through a slumber: masked while the GPU sleeps, and back with GPU_CC's bit alone after the wake.
#include "HostSched.h"
#include "A830Irq.h"
#include "A830PowerState.h"
#include "A830Regs.h"
#include "Adreno830Status.h"
#include "Sm8750GpuPower.h"
#include <cstdio>
#include <cstdlib>
#include <memory>

#define CHECK(x) do {if(!(x)) {std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::exit(1);}} while(0)

/* A830Irq's default platform; the test has its own. */
extern "C" {
IOReturn armcpu_spi_attach(uint32_t,bool,void (*)(void *),void *,uint32_t *,uint64_t *) {return kIOReturnUnsupported;}
IOReturn armcpu_spi_set_enabled(uint32_t,bool) {return kIOReturnUnsupported;}
uint64_t armcpu_spi_count(uint32_t) {return 0;}
}

namespace {
void testSlumberCxMiscMaskAndRestore()
{
    struct CxRig {
        uint32_t gpuRegs[0x10000]{};
        uint32_t gmuRegs[0x10000]{};
        uint32_t cxMask = 0x12345678u;
        uint32_t cxStatus = 0x00300000u;
        uint32_t cxClears = 0;
        uint32_t cxMaskReads = 0;
        bool line112Enabled = false;
        uint64_t nowNs = 1000000;
        A830Irq irq;
        A830PowerState power;
    };
    auto r = std::make_unique<CxRig>();
    adreno830_status = Adreno830Status{};

    static CxRig *activeRig = nullptr;
    activeRig = r.get();
    static const A830IrqPlatform kPlat = {
        [](uint32_t intid, bool edge, void (*)(void *), void *, uint32_t *rb, uint64_t *router) -> IOReturn {
            if (intid == 112) activeRig->line112Enabled = true;
            if (rb) *rb = edge ? A830IrqReadbackEdge : A830IrqReadbackLevel;
            if (router) *router = 0;
            return kIOReturnSuccess;
        },
        [](uint32_t intid) -> IOReturn {
            if (intid == 112) activeRig->line112Enabled = false;
            return kIOReturnSuccess;
        },
        [](uint32_t intid) -> IOReturn {
            if (intid == 112) activeRig->line112Enabled = true;
            return kIOReturnSuccess;
        },
        [](uint32_t) -> uint64_t { return 0; }
    };

    A830IrqConfig icfg{};
    icfg.gpu = {r.get(),
        [](void *c, uint32_t off) -> uint32_t { return static_cast<CxRig *>(c)->gpuRegs[(off >> 2) & 0xffffu]; },
        [](void *c, uint32_t off, uint32_t v) { static_cast<CxRig *>(c)->gpuRegs[(off >> 2) & 0xffffu] = v; }};
    icfg.cx_misc = {r.get(),
        [](void *c, uint32_t off) -> uint32_t {
            auto *x = static_cast<CxRig *>(c);
            if (off == A830_CX_MISC_REG_BYTE(A8XX_CX_MISC_INT_0_MASK)) { ++x->cxMaskReads; return x->cxMask; }
            if (off == A830_CX_MISC_REG_BYTE(A8XX_CX_MISC_INT_0_STATUS)) return x->cxStatus;
            return 0;
        },
        [](void *c, uint32_t off, uint32_t v) {
            auto *x = static_cast<CxRig *>(c);
            if (off == A830_CX_MISC_REG_BYTE(A8XX_CX_MISC_INT_0_MASK)) x->cxMask = v;
            else if (off == A830_CX_MISC_REG_BYTE(A8XX_CX_MISC_INT_CLEAR_CMD)) {
                ++x->cxClears;
                x->cxStatus &= ~v;
            }
        }};
    icfg.platform = &kPlat;
    CHECK(r->irq.start(icfg) == kIOReturnSuccess);
    CHECK(r->irq.attachCxHost(112) == kIOReturnSuccess);
    CHECK(r->cxStatus == 0 && r->cxMask == A8XX_CX_MISC_INT_GPU_CC_IRQ && r->line112Enabled);

    A830PowerIo pio{r.get(),
        [](void *c, uint8_t win, uint32_t off) -> uint32_t {
            auto *x = static_cast<CxRig *>(c);
            if (win == A830PowerWinGpu && off == A830_GPU_REG_BYTE(A8XX_GBIF_HALT_ACK))
                return x->gpuRegs[A8XX_GBIF_HALT & 0xffffu];
            if (win == A830PowerWinCxMisc) {
                if (off == A830_CX_MISC_REG_BYTE(A8XX_CX_MISC_INT_0_MASK)) return x->cxMask;
                if (off == A830_CX_MISC_REG_BYTE(A8XX_CX_MISC_INT_0_STATUS)) return x->cxStatus;
                return 0;
            }
            if (win == A830PowerWinRscc) return A8XX_RSCC_TCS_IDLE;
            if (win == A830PowerWinGmu) {
                if (off == A830_GMU_REG_BYTE(A8XX_GMUCX_RPMH_POWER_STATE))
                    return A830_GMU_RPMH_POWER_STATE_ACTIVE;
                return x->gmuRegs[(off >> 2) & 0xffffu];
            }
            return x->gpuRegs[(off >> 2) & 0xffffu];
        },
        [](void *c, uint8_t win, uint32_t off, uint32_t v) {
            auto *x = static_cast<CxRig *>(c);
            if (win == A830PowerWinCxMisc) {
                if (off == A830_CX_MISC_REG_BYTE(A8XX_CX_MISC_INT_0_MASK)) x->cxMask = v;
                else if (off == A830_CX_MISC_REG_BYTE(A8XX_CX_MISC_INT_CLEAR_CMD)) {
                    ++x->cxClears;
                    x->cxStatus &= ~v;
                }
            } else if (win == A830PowerWinGmu) {
                x->gmuRegs[(off >> 2) & 0xffffu] = v;
            } else if (win == A830PowerWinGpu) {
                x->gpuRegs[(off >> 2) & 0xffffu] = v;
            }
        },
        [](void *) {}};
    A830PowerEnv env{r.get(),
        [](void *c) { return static_cast<CxRig *>(c)->nowNs; },
        [](void *c, uint32_t us) { static_cast<CxRig *>(c)->nowNs += uint64_t(us) * 1000; },
        [](void *c, uint32_t us) { static_cast<CxRig *>(c)->nowNs += uint64_t(us) * 1000; },
        [](void *) {}, [](void *) {}, [](void *, uint64_t) {}, [](void *) {},
        [](void *, void (*)(void *), void *) -> IOReturn { return kIOReturnSuccess; },
        [](void *c, const void *, bool (*ready)(void *), void *a, uint64_t deadline) {
            auto *x = static_cast<CxRig *>(c);
            if (!ready(a) && deadline > x->nowNs) x->nowNs = deadline;
        },
        [](void *, const void *) {}};
    A830PowerOps pops{};
    pops.context = r.get();
    pops.cxPowerOn = [](void *) -> IOReturn { return kIOReturnSuccess; };
    pops.cxPowerOff = [](void *, uint32_t *w) -> IOReturn { *w = Sm8750GpuOffCxStillOn; return kIOReturnSuccess; };
    pops.smmuRestore = [](void *) -> IOReturn { return kIOReturnSuccess; };
    pops.cxTimerSeed = [](void *) {};
    pops.gmuStart = [](void *, const A830GmuStartArgs *, uint16_t *) -> IOReturn { return kIOReturnSuccess; };
    pops.rsccSleep = [](void *) -> IOReturn { return kIOReturnSuccess; };
    pops.oobSet = [](void *) -> IOReturn { return kIOReturnSuccess; };
    pops.oobClear = [](void *) {};
    pops.hfiSend = [](void *, uint8_t, const uint32_t *, uint8_t) -> IOReturn { return kIOReturnSuccess; };
    pops.cpStart = [](void *, uint16_t *) -> IOReturn { return kIOReturnSuccess; };
    pops.secureResume = [](void *, uint16_t *) -> IOReturn { return kIOReturnSuccess; };
    pops.irqEnable = [](void *c, uint32_t lines, bool enable) {
        auto *x = static_cast<CxRig *>(c);
        if (lines & A830PowerIrqGpu) {
            if (enable) x->irq.restore();
            else x->irq.quiesce(true);
        }
        if (lines & A830PowerIrqCxHost) {
            if (enable) x->irq.cxGuard().resume();
            else x->irq.cxGuard().suspend();
        }
    };
    pops.lastSubmitted = [](void *) -> uint32_t { return 10; };
    pops.retired = [](void *) -> uint32_t { return 10; };

    A830PowerConfig pcfg{};
    pcfg.slumber = A830SlumberFull;
    pcfg.idleMs = 250;
    CHECK(r->power.init(pcfg, pio, env, pops) == kIOReturnSuccess);
    r->power.start(2, 2);

    /* Advance past idleMs to enter slumber: CX_MISC_INT_0_MASK must be masked to 0 (not 0xffffffff). */
    r->power.tick(r->nowNs);
    r->nowNs += 300ull * 1000000ull;
    r->power.tick(r->nowNs);
    CHECK(r->power.phase() == A830PowerSlumber);
    CHECK(r->cxMask == 0u && !r->line112Enabled && !r->irq.cxGuard().off());

    /* Simulate pending non-GPU_CC CX_MISC status bits while asleep; wake must clear them, restore bit31 only,
     * and read back CX_MISC_INT_0_MASK to flush the posted write before re-enabling INTID 112. */
    const uint32_t readsBeforeWake = r->cxMaskReads;
    r->cxStatus = 0x00300000u;
    CHECK(r->power.acquire() == kIOReturnSuccess);
    CHECK(r->power.phase() == A830PowerActive);
    CHECK(r->cxStatus == 0u && r->cxMask == A8XX_CX_MISC_INT_GPU_CC_IRQ && r->line112Enabled);
    CHECK(r->cxMaskReads > readsBeforeWake);
    r->power.release();

    /* Also verify storm-tripped cxGuard is rearmed with bit31 restored and read-back flushed on restore(). */
    r->irq.cxGuard().trip();
    CHECK(r->irq.cxGuard().off() && r->cxMask == 0u && !r->line112Enabled);
    const uint32_t readsBeforeRearm = r->cxMaskReads;
    r->cxStatus = 0x00300000u;
    CHECK(r->irq.restore() == kIOReturnSuccess);
    CHECK(!r->irq.cxGuard().off() && r->cxStatus == 0u && r->cxMask == A8XX_CX_MISC_INT_GPU_CC_IRQ && r->line112Enabled);
    CHECK(r->cxMaskReads > readsBeforeRearm);
    activeRig = nullptr;
    std::puts("PASS: slumber masks CX_MISC_INT_0_MASK to 0 and wake restores GPU_CC bit31 only");
}

} // namespace

int main()
{
    testSlumberCxMiscMaskAndRestore();
    HostShutdown();
    return 0;
}
