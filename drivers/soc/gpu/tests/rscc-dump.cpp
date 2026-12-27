// SPDX-License-Identifier: BSD-2-Clause-Patent
#define GPU_HOST_TEST 1
#include "A830PowerFakes.h"

/* The kernel's side of Sm8750Rpmh.c, which nothing here votes through. */
extern "C" {
int sm8750_rpmh_write_batch(uint32_t,const struct sm8750_rpmh_cmd *,unsigned) {return 1;}
}
#include "A830RsccSnap.h"
#include "Sm8750Rpmh.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

struct SyntheticCmdDb {
    uint8_t raw[Sm8750CmdDbBytes];
};

static void wrLe16(uint8_t *p, uint16_t v)
{
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
}

static void wrLe32(uint8_t *p, uint32_t v)
{
    wrLe16(p, uint16_t(v));
    wrLe16(p + 2, uint16_t(v >> 16));
}

static void setId8(uint8_t *dst, const char *s)
{
    std::memset(dst, 0, 8);
    for (size_t i = 0; i < 8 && s[i]; ++i) dst[i] = uint8_t(s[i]);
}

static Sm8750CmdDb makeCmdDb()
{
    Sm8750CmdDb db{};
    wrLe32(db.snapshot, 1u);
    wrLe32(db.snapshot + 4, Sm8750CmdDbMagic);
    db.bytes = Sm8750CmdDbBytes;

    // Slave 3 (ARC) at table offset 0, 2 entries
    wrLe16(db.snapshot + 8 + 0 * 16 + 0, Sm8750CmdDbSlaveArc);
    wrLe16(db.snapshot + 8 + 0 * 16 + 2, 0);
    wrLe16(db.snapshot + 8 + 0 * 16 + 4, 512);
    wrLe16(db.snapshot + 8 + 0 * 16 + 6, 2);

    // Slave 4 (VRM) at table offset 48, 2 entries
    wrLe16(db.snapshot + 8 + 1 * 16 + 0, Sm8750CmdDbSlaveVrm);
    wrLe16(db.snapshot + 8 + 1 * 16 + 2, 48);
    wrLe16(db.snapshot + 8 + 1 * 16 + 4, 512);
    wrLe16(db.snapshot + 8 + 1 * 16 + 6, 2);

    // Slave 5 (BCM) at table offset 96, 3 entries
    wrLe16(db.snapshot + 8 + 2 * 16 + 0, Sm8750CmdDbSlaveBcm);
    wrLe16(db.snapshot + 8 + 2 * 16 + 2, 96);
    wrLe16(db.snapshot + 8 + 2 * 16 + 4, 512);
    wrLe16(db.snapshot + 8 + 2 * 16 + 6, 3);

    const uint32_t base = Sm8750CmdDbDataOffset;
    // ARC entries
    setId8(db.snapshot + base + 0, "cx.lvl");
    wrLe32(db.snapshot + base + 16, 0x30000u);
    setId8(db.snapshot + base + 24, "gmxc.lvl");
    wrLe32(db.snapshot + base + 24 + 16, 0x300d0u);

    // VRM entries (16-byte aligned bases)
    setId8(db.snapshot + base + 48, "ldod2");
    wrLe32(db.snapshot + base + 48 + 16, 0x42e00u);
    setId8(db.snapshot + base + 48 + 24, "smpd4");
    wrLe32(db.snapshot + base + 48 + 24 + 16, 0x40400u);

    // BCM entries
    setId8(db.snapshot + base + 96, "MC0");
    wrLe32(db.snapshot + base + 96 + 16, 0x50000u);
    setId8(db.snapshot + base + 96 + 24, "SH0");
    wrLe32(db.snapshot + base + 96 + 24 + 16, 0x50004u);
    setId8(db.snapshot + base + 96 + 48, "ACV");
    wrLe32(db.snapshot + base + 96 + 48 + 16, 0x50068u);

    return db;
}

static void testDecode()
{
    const Sm8750CmdDb db = makeCmdDb();
    char name[24] = {};
    CHECK(Sm8750CmdDbDecodeAddr(&db, 0x30000u, name, sizeof(name)) == Sm8750RpmhOk && std::strcmp(name, "cx.lvl") == 0);
    CHECK(Sm8750CmdDbDecodeAddr(&db, 0x300d0u, name, sizeof(name)) == Sm8750RpmhOk && std::strcmp(name, "gmxc.lvl") == 0);
    CHECK(Sm8750CmdDbDecodeAddr(&db, 0x50000u, name, sizeof(name)) == Sm8750RpmhOk && std::strcmp(name, "MC0") == 0);
    CHECK(Sm8750CmdDbDecodeAddr(&db, 0x42e00u, name, sizeof(name)) == Sm8750RpmhOk && std::strcmp(name, "ldod2") == 0);
    CHECK(Sm8750CmdDbDecodeAddr(&db, 0x42e04u, name, sizeof(name)) == Sm8750RpmhOk && std::strcmp(name, "ldod2+0x4") == 0);
    CHECK(Sm8750CmdDbDecodeAddr(&db, 0x42e08u, name, sizeof(name)) == Sm8750RpmhOk && std::strcmp(name, "ldod2+0x8") == 0);
    CHECK(Sm8750CmdDbDecodeAddr(&db, 0x59999u, name, sizeof(name)) == Sm8750RpmhNotFound && std::strcmp(name, "?") == 0);
    CHECK(Sm8750CmdDbDecodeAddr(nullptr, 0x30000u, name, sizeof(name)) == Sm8750RpmhNotFound && std::strcmp(name, "?") == 0);
}

static void testSlumberCaptureOrderingAndFormatting()
{
    resetAll();
    // Seed GPU RSCC v3.0 (ver 3.0 -> 0x00030000), 10 TCSes, 8 cmds/TCS.
    gHw.at(A830PowerWinRscc, 0x0000u) = 0x00030000u;
    gHw.at(A830PowerWinRscc, 0x0004u) = 0x01000001u;
    gHw.at(A830PowerWinRscc, 0x000Cu) = (8u << 27) | 10u;
    gHw.at(A830PowerWinRscc, R(A8XX_RSCC_RSC_STATUS0_DRV0)) = A830_RSCC_SLEEP_DONE;
    gHw.at(A830PowerWinRscc, R(A8XX_RSCC_SEQ_BUSY_DRV0)) = 0u;
    gHw.at(A830PowerWinRscc, 0x0D00u) = 0x7u;
    gHw.at(A830PowerWinRscc, 0x0D04u) = 0x0u;

    // Populate TCS0 (3 slots) and TCS1 (2 slots) + TCS2..9 empty; enough slots to force line wrapping.
    const uint32_t stride = A830_RSCC_REG_BYTE(A8XX_RSCC_TCS_STRIDE);
    const uint32_t addrs[8] = {0x30000u, 0x300d0u, 0x50000u, 0x50004u, 0x50068u, 0x42e00u, 0x42e04u, 0x40400u};
    const uint32_t datas[8] = {0x3u, 0x0u, 0x60004001u, 0x40000000u, 0x40000004u, 0x370u, 0x1u, 0x36cu};
    for (uint32_t t = 0; t < 4; ++t) {
        const uint32_t tb = 0x0D00u + stride * t;
        gHw.at(A830PowerWinRscc, tb + 0x24u) = 0x1010000u; // AMC TCS: disabled slots must not appear in sleep-dis
        gHw.at(A830PowerWinRscc, tb + 0x28u) = 1u;
        gHw.at(A830PowerWinRscc, tb + 0x2Cu) = (t < 3) ? 0xffu : 0x3u;
        for (uint32_t c = 0; c < 8; ++c) {
            const uint32_t cb = tb + 24u * c;
            gHw.at(A830PowerWinRscc, cb + 0x34u) = 0x00010108u;
            gHw.at(A830PowerWinRscc, cb + 0x38u) = addrs[c];
            gHw.at(A830PowerWinRscc, cb + 0x3Cu) = datas[c];
            gHw.at(A830PowerWinRscc, cb + 0x40u) = 0x00010100u;
        }
    }
    // Non-AMC TCS5 (e=0x0) with one programmed disabled slot at c=1 (cx.lvl=0x0) -> captured in sleep-dis.
    {
        const uint32_t tb5 = 0x0D00u + stride * 5u;
        gHw.at(A830PowerWinRscc, tb5 + 0x24u) = 0u;
        gHw.at(A830PowerWinRscc, tb5 + 0x28u) = 1u;
        gHw.at(A830PowerWinRscc, tb5 + 0x2Cu) = 0u;
        const uint32_t cb1 = tb5 + 24u * 1u;
        gHw.at(A830PowerWinRscc, cb1 + 0x38u) = 0x30000u;
        gHw.at(A830PowerWinRscc, cb1 + 0x3Cu) = 0x0u;
    }

    // Track exact log index of rsccSleep and cxPowerOff to verify capture happens strictly between them.
    size_t hwAtRsccSleep = size_t(-1);
    size_t hwAtCxPowerOff = size_t(-1);
    gOps.during = [&](const std::string &op) {
        if (op == "rsccSleep") hwAtRsccSleep = gHw.log.size();
        else if (op == "cxPowerOff") hwAtCxPowerOff = gHw.log.size();
    };

    A830PowerState power;
    A830PowerConfig cfg;
    cfg.slumber = A830SlumberFull;
    CHECK(power.init(cfg, gIo, gPowerEnv, gPowerOps) == kIOReturnSuccess);
    power.start(2, 2);

    A830PowerState::SuspendInfo info{};
    CHECK(power.suspend(&info) == kIOReturnSuccess);
    CHECK(hwAtRsccSleep != size_t(-1) && hwAtCxPowerOff != size_t(-1) && hwAtRsccSleep < hwAtCxPowerOff);

    bool sawPrepZero = false, sawPrepNonzero = false;
    for (const auto &c : gOps.calls) {
        if (c == "hfi:33:00000000:00000000") sawPrepZero = true;
        if (c == "hfi:33:ffff0002:00000002") sawPrepNonzero = true;
    }
    CHECK(sawPrepZero && !sawPrepNonzero);

    // Ensure capture reads occurred after rsccSleep and ZERO RSCC reads occurred after cxPowerOff.
    bool sawDrvIdBetween = false;
    for (size_t i = hwAtRsccSleep; i < hwAtCxPowerOff; ++i) {
        if (!gHw.log[i].write && gHw.log[i].window == A830PowerWinRscc && gHw.log[i].offset == 0x0000u)
            sawDrvIdBetween = true;
    }
    CHECK(sawDrvIdBetween);
    for (size_t i = hwAtCxPowerOff; i < gHw.log.size(); ++i) {
        CHECK(gHw.log[i].window != A830PowerWinRscc);
    }

    const A830RsccSnap &snap = power.lastRsccSnap();
    CHECK(snap.valid);
    CHECK(snap.ver_major == 3 && snap.ver_minor == 0);
    CHECK(snap.tcs_count == 10 && snap.ncpt == 8);
    CHECK(snap.slot_count == 26); // 3*8 + 2
    CHECK(snap.slots[0].addr == 0x30000u && snap.slots[0].data == 0x3u);
    CHECK(snap.slots[2].addr == 0x50000u && snap.slots[2].data == 0x60004001u);
    CHECK(snap.disabled_slot_count == 1u);
    CHECK(snap.disabled_slots[0].tcs == 5u && snap.disabled_slots[0].cmd == 1u);
    CHECK(snap.disabled_slots[0].addr == 0x30000u && snap.disabled_slots[0].data == 0x0u);

    const Sm8750CmdDb db = makeCmdDb();
    std::vector<std::string> lines;
    a830FormatRsccSnap(&snap, &db, 1, A830RsccMaxNoteBody,
                       [](void *ctx, const char *line) {
                           static_cast<std::vector<std::string> *>(ctx)->emplace_back(line);
                       },
                       &lines);
    CHECK(lines.size() >= 6);
    bool sawCx = false, sawMc0 = false, sawVrm = false, sawDis = false, sawAmcDis = false;
    for (const auto &l : lines) {
        // Every console line with "Sm8750Gpu: " prefix (11 bytes) must stay <= 254 bytes.
        CHECK(11u + l.size() <= 254u);
        if (l.find("cx.lvl(0x30000)=0x3") != std::string::npos) sawCx = true;
        if (l.find("MC0(0x50000)=0x60004001") != std::string::npos) sawMc0 = true;
        if (l.find("ldod2+0x4(0x42e04)=0x1") != std::string::npos) sawVrm = true;
        if (l.find("gpu-rsc suspend 1 sleep-dis (1.0): tcs5[1] cx.lvl(0x30000)=0x0") != std::string::npos) sawDis = true;
        if (l.find("sleep-dis") != std::string::npos && l.find("tcs3[") != std::string::npos) sawAmcDis = true;
    }
    CHECK(sawCx && sawMc0 && sawVrm && sawDis && !sawAmcDis);
}

int main()
{
    testDecode();
    testSlumberCaptureOrderingAndFormatting();
    std::printf("gpu rscc-dump host tests: %u checks passed\n", gChecks);
    return 0;
}
