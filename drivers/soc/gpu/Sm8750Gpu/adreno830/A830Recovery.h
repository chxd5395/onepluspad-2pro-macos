/* SPDX-License-Identifier: MIT */
#ifndef A830_RECOVERY_H
#define A830_RECOVERY_H
#include "A830PowerState.h"

/* Hang detection and recovery of the A830 (ARCHITECTURE 4.13.4). SMMU page faults never come here. The faults that do (RBBM_INT_0
 * HANG_DETECT and CP_HW_ERROR, the software watchdog, a GMU fatal, a WPTR write dropped 200 times, a failed slumber or wake) go through:
 *   gate -> RBBM_INT_0_MASK = 0 -> snapshot -> GBIF halt (Linux a8xx_bus_clear_pending_transactions) -> A830Gmu::forceOff -> plan ->
 *   [CX powered again only if it was off] -> S4/S5 (GMU firmware, cold boot) -> S6 (hw_init, CP_ME_INIT, the ring empty, the fence at the
 *   last number issued) -> S7 resume (CP_SET_SECURE_MODE 0; the ZAP stays resident) -> interrupt lines -> gate open, "GPU RUN".
 * The SMMU contexts are not touched while CX stayed up. The plan names the one job that hung; every other job runs again once the gate
 * opens (Linux msm recover_worker). Only a recovery whose own step fails makes the loss permanent. How often the GPU hung is no reason.
 *
 * report() may be called from any context, interrupt context included (two atomics and env.wake); the recovery itself runs on the
 * service thread (A830Dcvs owns it) or synchronously through recover() (S8 self-test timeout, tests). */

/* Global registers captured before the reset (GX only when it is powered), plus what A830RecoveryOps::snapshot adds. */
struct A830HangSnapshot {
    uint64_t whenNs;
    uint8_t cause;
    bool cxOn,gxOn;
    uint8_t reserved;
    uint32_t fence,lastSubmitted;
    /* GMU (CX) */
    uint32_t gfxPwrClkStatus,rpmhPowerState,cxBusyStatus,aoStatus,gmu2hostInfo,cm3InitResult,ahbFenceStatus,intUnmasked;
    /* GX */
    uint32_t rbbmStatus,rbbmStatus1,int0Status,cpRptr,cpWptr,cpIntGlobal,cpRlError[2];
    uint64_t ib1Base,ib2Base;
    uint32_t ib1Rem,ib2Rem;
    /* A830RecoveryOps::snapshot: BR and BV pipes, SMMU CB0 and CB2 */
    uint32_t pipeHwFault[2],pipeIntStatus[2],pipeStatus[2],pipeProtect[2];
    uint32_t smmuFsr[2];
    uint64_t smmuFar[2];
    uint64_t detail;
    uint32_t ucheClientPf;   /* UniXNU-piano: UCHE_CLIENT_PF bits 6:0, the UCHE client of the last page fault (Linux a8xx_uche_fault_block) */
};

/* One pipe's IB1 and IB2 (CP_IB1/IB2_BASE and _REM_SIZE through CP_APERTURE_CNTL_HOST): base and the dwords left. */
struct A830IbState {uint64_t ib1Base,ib2Base;uint32_t ib1Rem,ib2Rem;};

/* What the device does with submissions: places them, keeps them, refuses them for good. */
enum A830Gate : uint8_t {A830GateOpen,A830GateRecovering,A830GateLost};

/* Whether a client's job can cause the fault: a GMU fault, an HFI exchange, the fenced WPTR write, a slumber or wake and the S8 self-test are
 * the driver's own. With the watchdog it is one that keeps the shader cores busy: a CP that stands still between them, or does not get to
 * another ring, can be the driver's fault as well, and the job is blamed when that happens to it twice. */
static inline bool A830FaultBlamesClient(uint8_t cause)
{
    return cause==A830FaultHang || cause==A830FaultCpHwError || cause==A830FaultWatchdog;
}

struct A830RecoveryOps {
    void *context;
    void (*gate)(void *context,uint8_t gate);
    void (*irqRestore)(void *context);                                /* A830Irq: armcpu_spi_enable the storm-guarded lines */
    /* A830Cp: read a _PIPE register through CP_APERTURE_CNTL_HOST under the MMIO lock (aperture written back to 0). */
    IOReturn (*readPipe)(void *context,uint8_t pipe,uint32_t reg,uint32_t *value);
    /* A830Smmu: CB0/CB2 FSR/FAR into the snapshot (may be null). */
    void (*snapshot)(void *context,A830HangSnapshot *snapshot);
    /* The GPU stopped, no fence moves: which job is given up (blame: the job the GPU stood in can be at fault). Returns the jobs given
     * up; *replayed: those that run again after the gate opens. */
    uint32_t (*plan)(void *context,bool blame,uint32_t *replayed);
    bool (*cxAccessible)(void *context)=nullptr;         /* hardware preflight for CX-aperture access */
};

struct A830RecoveryConfig {
    uint32_t watchdogPeriodMs=250;  /* progress check while work is in flight: Linux msm_gpu.h DRM_MSM_HANGCHECK_DEFAULT_PERIOD, halved */
    uint32_t stuckMs=500;           /* the CP does not move and nothing behind it is busy: the same period */
    uint32_t gbifTimeoutUs=100000;  /* each GBIF halt acknowledgement */
};

struct A830RecoveryStats {
    uint32_t reports,coalesced,recoveries,failures,watchdogHangs,jobsFailed;
    uint32_t lastMs,maxMs;
    uint8_t lastCause,lostCause;
    uint16_t lostStep;
    IOReturn lostResult;
    uint32_t gbifTimeouts;
    uint32_t jobsReplayed,lastUs,maxUs;     /* gate-to-open time of the last and the longest recovery */
};

class A830Recovery {
public:
    IOReturn init(const A830RecoveryConfig &config,const A830PowerIo &io,const A830PowerEnv &env,const A830PowerOps &ops,
                  const A830RecoveryOps &recoveryOps,A830PowerState *power);
    /* Any context: remember the first cause and wake the service thread. Reports during a recovery are coalesced. */
    void report(uint8_t cause,uint64_t detail);
    bool faultPending() const {
        const auto cause=__atomic_load_n(&pendingCause_,__ATOMIC_ACQUIRE);
        return cause!=A830FaultNone && cause!=Publishing;
    }
    bool pending() const {return faultPending();}
    /* Service thread: run the pending recovery, if any. */
    IOReturn runPending();
    /* Synchronous recovery of `cause` (takes the power mutex). */
    IOReturn recover(uint8_t cause,uint64_t detail);
    /* Final loss without a recovery attempt. Takes the power mutex. */
    void declareLost(uint8_t cause,uint64_t detail,IOReturn result);
    /* Service thread, every watchdogPeriodMs while work is in flight (A830Dcvs calls it); returns true on a new hang. */
    bool watchdogTick(uint64_t now);
    static uint16_t reasonOf(uint8_t cause);
    bool lost() const {return __atomic_load_n(&lost_,__ATOMIC_ACQUIRE);}
    bool busy() const {return __atomic_load_n(&running_,__ATOMIC_ACQUIRE);}   /* a recovery is running */
    const A830HangSnapshot &snapshot() const {return snapshot_;}
    const A830RecoveryStats &stats() const {return stats_;}
    const A830RecoveryConfig &config() const {return config_;}

    /* GBIF halt (4.13.4; KGSL gen8_halt_gbif / Linux a8xx_bus_clear_pending_transactions): returns the acknowledgements
     * that timed out (bit 0 GX, 1 client, 2 arbiter); halts are released in any case. */
    uint32_t haltGbif(bool gx);
    /* Capture the global registers (GX ones only when GFX_PWR_CLK_STATUS says GX is on). */
    void capture(uint8_t cause,uint64_t detail,A830HangSnapshot *out);
    /* A pipe's (A8XX_PIPE_BR, A8XX_PIPE_BV) IB1/IB2 through the readPipe hook; the caller holds GX up (GX registers). A read that
     * fails leaves its field 0; without the hook (before init) everything is 0. Any thread context (readPipe takes the MMIO lock). */
    void readIbs(uint8_t pipe,A830IbState *out) const;

private:
    static constexpr uint8_t Publishing=A830FaultCount;
    IOReturn recoverLocked(uint8_t cause,uint64_t detail);
    bool cxAccessible() const {return power_->cxOn() && (!rops_.cxAccessible || rops_.cxAccessible(rops_.context));}
    void loseLocked(uint8_t cause,uint8_t stage,uint16_t step,IOReturn result);
    uint32_t rd(uint8_t window,uint32_t offset) const {return io_.read32(io_.context,window,offset);}
    void wr(uint8_t window,uint32_t offset,uint32_t value) const {io_.write32(io_.context,window,offset,value);}
    bool pollGpu(uint32_t dword,uint32_t mask,uint32_t timeoutUs);

    A830RecoveryConfig config_{};
    A830PowerIo io_{};
    A830PowerEnv env_{};
    A830PowerOps ops_{};
    A830RecoveryOps rops_{};
    A830PowerState *power_=nullptr;
    A830HangSnapshot snapshot_{};
    A830RecoveryStats stats_{};
    uint8_t pendingCause_=A830FaultNone;
    uint64_t pendingDetail_=0;
    bool lost_=false,running_=false,initialized_=false;
    /* watchdog */
    uint64_t wdBusy_=0;                 /* when the CP last moved or something behind it was busy */
    uint32_t wdFence_=0,wdRptr_=0,wdIb1Rem_=0;
    uint64_t wdIb1_=0;
    bool wdArmed_=false;
};

extern "C" {
/* Fault entry for the other modules (A830Irq fault_call, A830Gmu gmuWork/aoIrq, NativeAdrenoRing fenced write, the S8
 * self-test): forwards to the recovery of the running device; a no-op before S10. Interrupt-safe. */
void adreno830_recovery_report(uint8_t cause,uint64_t detail);
/* The running device's recovery counters (false before init): machdep.sm8750_gpu_recovery. */
bool adreno830_recovery_stats(A830RecoveryStats *out);
/* The hang verdict's snapshot on the console (the board's; a weak no-op without it), once the CP pipe and SMMU registers are in. Thread
 * context (the recovery's). */
void adreno830_board_hang_snapshot(const A830HangSnapshot *snapshot);
}

#endif
