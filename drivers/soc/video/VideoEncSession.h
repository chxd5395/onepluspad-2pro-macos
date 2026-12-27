// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 OnePlus Pad 2 Pro macOS Port Contributors.
// Clean-room SM8750 Iris VPU 3.5 HFI Gen2 H.264/HEVC encoder session state machine.
// Protocol sequence follows Linux drivers/media/platform/qcom/iris/iris_venc.c,
// iris_hfi_gen2_command.c, iris_hfi_gen2_defines.h, and iris_hfi_gen2_response.c.
#pragma once
#include <stdint.h>
#include <string.h>
#include "VideoOps.h"
#include "VideoHfi.h"
#include "VideoEncGeometry.h"

namespace sm8750video {
namespace session {

namespace enc_hfi {
// HFI Gen2 command IDs (Linux iris_hfi_gen2_defines.h).
constexpr uint32_t kCmdOpen = 0x01000003u;
constexpr uint32_t kCmdClose = 0x01000004u;
constexpr uint32_t kCmdStart = 0x01000005u;
constexpr uint32_t kCmdStop = 0x01000006u;
constexpr uint32_t kCmdBuffer = 0x01000009u;

// HFI Gen2 system debug property IDs & masks (Qualcomm iris35 hfi_property.h).
constexpr uint32_t kPropDebugConfig = 0x0300000au;
constexpr uint32_t kPropDebugLogLevel = 0x0300000bu;
constexpr uint32_t kDebugConfigDefault = 0u;
constexpr uint32_t kDebugLogFatalErrHigh = 0x0000001cu; // FATAL 0x10 | ERROR 0x8 | HIGH 0x4; MEDIUM is 0x2, LOW 0x1

// HFI Gen2 property IDs (Linux iris_hfi_gen2_defines.h).
constexpr uint32_t kPropCodec = 0x03000100u;
constexpr uint32_t kPropColorFormat = 0x03000101u;
constexpr uint32_t kPropBitstreamRes = 0x03000103u;
constexpr uint32_t kPropLinearStrideScanline = 0x03000104u;
constexpr uint32_t kPropCropOffsets = 0x03000105u;
constexpr uint32_t kPropProfile = 0x03000107u;
constexpr uint32_t kPropLevel = 0x03000108u;
constexpr uint32_t kPropTier = 0x03000109u;
constexpr uint32_t kPropStage = 0x0300010au;
constexpr uint32_t kPropPipe = 0x0300010bu;
constexpr uint32_t kPropFrameRate = 0x0300010cu;
constexpr uint32_t kPropBitDepth = 0x0300010fu;
constexpr uint32_t kPropCabacSession = 0x03000121u;
constexpr uint32_t kPropBufHostMaxCount = 0x03000123u;
constexpr uint32_t kPropRateControl = 0x0300012au;
constexpr uint32_t kPropTimeDeltaRc = 0x0300012bu;
constexpr uint32_t kPropQpPacked = 0x0300012eu;
constexpr uint32_t kPropMinQpPacked = 0x0300012fu;
constexpr uint32_t kPropMaxQpPacked = 0x03000130u;
constexpr uint32_t kPropLtrCount = 0x03000134u;
constexpr uint32_t kPropLtrMark = 0x03000135u;
constexpr uint32_t kPropLtrUse = 0x03000136u;
constexpr uint32_t kPropLayerEncodingType = 0x03000138u;
constexpr uint32_t kPropLayerCount = 0x03000139u;
constexpr uint32_t kPropTotalBitrate = 0x0300013bu;
constexpr uint32_t kPropRequestSyncFrame = 0x03000145u;
constexpr uint32_t kPropMaxGopFrames = 0x03000146u;
constexpr uint32_t kPropMaxBFrames = 0x03000147u;
constexpr uint32_t kPropSeqHeaderMode = 0x03000149u;
constexpr uint32_t kPropSignalColorInfo = 0x03000155u;
constexpr uint32_t kPropRawResolution = 0x03000178u;
constexpr uint32_t kPropTotalPeakBitrate = 0x0300017cu;
constexpr uint32_t kPropComvBufCount = 0x03000193u;

// HFI Gen2 payload types (Linux iris_hfi_gen2_defines.h).
constexpr uint32_t kPayloadNone = 0;
constexpr uint32_t kPayloadU32 = 1;
constexpr uint32_t kPayloadQ16 = 8;
constexpr uint32_t kPayloadU32Enum = 9;
constexpr uint32_t kPayload32Packed = 10;
constexpr uint32_t kPayload64Packed = 13;
constexpr uint32_t kPayloadBuffer = 5; // HFI_PAYLOAD_STRUCTURE (VideoSession.h:308)

// HFI Gen2 encoder enums (Linux iris_hfi_gen2_defines.h / VideoSession.h).
constexpr uint32_t kCodecEncodeAvc = 2;
constexpr uint32_t kCodecEncodeHevc = 4;
constexpr uint32_t kColorFmtNv12 = 1;
constexpr uint32_t kColorFmtP010 = 3;
constexpr uint32_t kSeqHeaderPrefixWithSyncFrame = 4;
constexpr uint32_t kSyncFrameWithPrefixSeqHdr = 2;
constexpr uint32_t kHierPSlidingWindow = 1;
constexpr uint32_t kBufFlagHostHold = 0x200u;
constexpr uint32_t kPortNone = 0, kPortBitstream = 1, kPortRaw = 2;

// HFI Gen2 firmware response flags & ranges (Linux iris_hfi_gen2_defines.h / VideoSession.h).
constexpr uint32_t kFwSuccess = 0x00000001u; // HFI_FW_FLAGS_SUCCESS
constexpr uint32_t kFwError = 0x00000004u;   // HFI_FW_FLAGS_SESSION_ERROR
constexpr uint32_t kSessionErrorBegin = 0x04000000u;
constexpr uint32_t kSessionErrorEnd = 0x04ffffffu;

// Bounded command / shutdown wait in ms (matches Linux iris_core.h IRIS_HW_RESPONSE_TIMEOUT).
constexpr uint64_t kCmdWaitMs = 2000;
// 5 s frame progress timeout matching VideoSession.h (Linux iris_core.h IRIS_HW_RESPONSE_TIMEOUT).
constexpr uint64_t kProgressTimeoutMs = 5000;
constexpr uint32_t kPollSleepMs = 1;
} // namespace enc_hfi

struct EncParams {
  uint32_t width = 0, height = 0;
  uint32_t fps = 30;
  uint32_t bitrate = 8000000;
  uint32_t peakBitrate = 0;
  uint32_t profile = 4;        // HFI_H264_PROFILE_HIGH or HEVC Main(0)/Main10(2)
  uint32_t level = 11;         // HFI_H264_LEVEL_4_0 or HEVC level index
  uint32_t tier = 0;           // 0=Main tier (HEVC)
  uint32_t bitDepth = 8;       // 8 (NV12) or 10 (HEVC Main10 P010)
  uint32_t rateControl = 0;    // 0=VBR_CFR, 1=CBR_CFR, 2=CQ, 3=OFF
  uint32_t gopFrames = 59;     // P-frames between I-frames
  uint32_t cabac = 1;          // 0=CAVLC, 1=CABAC (H.264 only)
  uint32_t colorInfo = 0x14000003u; // BT.709 / unspecified limited-range default
  uint8_t minQp = 0, maxQp = 0;
  bool hevc = false;
  bool stage1 = false;
  bool qpValid = false;
  uint32_t ltrCount = 0;       // long-term reference pictures the client may mark
  uint32_t layers = 0;         // temporal layers, 0 = none
};

// What one input frame changes. The firmware applies a property on the RAW port to the next input buffer.
struct EncFrame {
  bool key = false;
  uint32_t bitrate = 0;
  int32_t gop = -1;
  uint32_t colorInfo = 0;
  uint32_t qp = 0;             // with rate control off; 10-bit counts from -12
  int32_t markLtr = -1;        // long-term slot this picture goes into
  uint32_t useLtr = 0;         // mask of the long-term slots to predict from
  uint32_t layers = 0;
};

struct EncOutput {
  uint64_t token = 0;
  uint32_t index = ~0u;
  uint32_t offset = 0;
  uint32_t bytes = 0;
  uint32_t flags = 0;
};

struct EncStats {
  int error = 0;
  uint32_t errorType = 0, errorFlags = 0, errorPort = 0;
  unsigned rawQueued = 0, rawDone = 0;
  unsigned bsQueued = 0, bsDone = 0;
  bool opened = false, started = false;
  bool startRawAck = false, startBsAck = false;
  bool stopRawAck = false, stopBsAck = false, closeAck = false;
};

template <class Owner>
class EncSession {
public:
  Owner &o;
  Layout &layout;
  EncGeometry geom;
  EncParams params;
  EncStats stats;
  uint32_t sessionId = 0;
  bool cleanup = false;
  bool coreFatal = false;
  bool recoverCleanup = false;
  int cleanupError = 0;
  uint32_t stopPending = 0;
  bool rawStartSent = false, bsStartSent = false;
  bool closeSent = false;
  uint64_t deadline = UINT64_MAX;
  uint32_t pendingOutputs = 0;

  static constexpr unsigned kOutCap = 8;
  EncOutput outputs[kOutCap] = {};
  unsigned outHead = 0, outCount = 0;

  // Input (RAW) slot tracking: owned by caller during copy or by VPU during DMA.
  bool inputBusy[EncGeometry::kInputSlots] = {};
  uint64_t inputToken[EncGeometry::kInputSlots] = {};
  // Output (BITSTREAM) slot tracking: owned by VPU when queued, or by consumer when held.
  bool outputQueued[EncGeometry::kOutputSlots] = {};
  bool outputHeld[EncGeometry::kOutputSlots] = {};

  EncSession(Owner &owner, Layout &l) : o(owner), layout(l) {}
  ~EncSession() { o.router.remove(this); }
  EncSession(const EncSession &) = delete;
  EncSession &operator=(const EncSession &) = delete;
  static int routed(void *self, const uint32_t *b, uint32_t bytes)
  {
    return static_cast<EncSession *>(self)->handleMessage(b, bytes);
  }

  // The firmware refused this session's stream and the core still answers: STOP and CLOSE are enough.
  bool sessionRecoverable() const
  {
    return !coreFatal && !o.watchdogSeen && !o.rep.fsr && !o.router.fatal;
  }

  int fatalFail(int code, uint32_t type = 0, uint32_t flags = 0, uint32_t port = 0)
  {
    coreFatal = true;
    return fail(code, type, flags, port);
  }

  void dumpFwDiag()
  {
    if (!o.mem.uc) return;
    const uint32_t qh = hfi::qhdr(hfi::kDbgq);
    bool drained = false;
    auto drainQ2 = [&] {
      // Use the same boundary for every read, including malformed packet recovery.
      const uint32_t end = o.mem.ld(qh + hfi::kQWrite);
      uint32_t bytes = 0;
      while (!hfi::read(o.mem, hfi::kDbgq, o.tx, sizeof o.tx, &bytes, [&] { o.hw.barrier(); }, &end)) {
        char *line = reinterpret_cast<char *>(o.tx) + 16;
        if (!hfi::debugText(o.tx, bytes, line, sizeof o.tx - 16)) continue;
        while (*line) {
          // Leave room for the prefix in the driver's 480-byte log line.
          const size_t chunk = strnlen(line, 400);
          o.hw.note("V11 enc fw-dbg level %08x [%.*s]", o.tx[1], int(chunk), line);
          line += chunk;
          drained = true;
        }
      }
    };
    drainQ2();
    // MSGQ may publish an error before Q2 publishes its diagnostic text.
    o.hw.sleepMs(2);
    drainQ2();
    if (!drained) {
      o.hw.note("V11 enc fw-dbg empty q2 r=%u w=%u", o.mem.ld(qh + hfi::kQRead), o.mem.ld(qh + hfi::kQWrite));
    }
    o.hw.barrier();
    char line[160];
    hfi::sfrText(o.mem, line, sizeof line);
    if (line[0]) o.hw.note("V11 enc SFR size %u [%s]", o.mem.ld(kSfrOffset), line);
  }

  int txDebugConfig()
  {
    if (o.ids.header == 0xffffffffu || o.ids.packet >= 0xfffffffeu) return fatalFail(kErrHfi);
    // Match SM8750 Iris VPU 3.5 session-open debug enable (FATAL | ERROR | HIGH on Q2).
    const uint32_t cfg = enc_hfi::kDebugConfigDefault;
    const uint32_t lvl = enc_hfi::kDebugLogFatalErrHigh;
    hfi::begin(o.tx, 0, o.ids);
    hfi::add(o.tx, enc_hfi::kPropDebugConfig, 0, enc_hfi::kPayloadU32Enum, &cfg, 1, o.ids, enc_hfi::kPortNone);
    hfi::add(o.tx, enc_hfi::kPropDebugLogLevel, 0, enc_hfi::kPayloadU32Enum, &lvl, 1, o.ids, enc_hfi::kPortNone);
    if (hfi::write(o.mem, hfi::kCmdq, o.tx, o.tx[0], [&] { o.hw.barrier(); }))
      return fatalFail(kErrHfi);
    o.ring();
    return kOk;
  }

  int fail(int code, uint32_t type = 0, uint32_t flags = 0, uint32_t port = 0)
  {
    if (code == kErrSysError || code == kErrWatchdog || code == kErrFault || code == kErrHfiTimeout)
      coreFatal = true;
    if (cleanup && !cleanupError)
      cleanupError = code;
    if (!stats.error) {
      stats.error = code;
      stats.errorType = type;
      stats.errorFlags = flags;
      stats.errorPort = port;
      o.hw.note("V11 enc first-error %d session %08x type %08x flags %08x port %u",
                code, sessionId, type, flags, port);
      dumpFwDiag();
    }
    return code;
  }

  int txPkt(uint32_t type, uint32_t flags, uint32_t port, uint32_t payloadInfo,
            const uint32_t *data = nullptr, unsigned words = 0, bool systemOpen = false)
  {
    if (words > hfi::kBufferWords - 16 || o.ids.header == 0xffffffffu || o.ids.packet == 0xffffffffu)
      return fatalFail(kErrHfi);
    hfi::begin(o.tx, systemOpen ? 0 : sessionId, o.ids);
    hfi::add(o.tx, type, flags, payloadInfo, data, words, o.ids, port);
    if (hfi::write(o.mem, hfi::kCmdq, o.tx, o.tx[0], [&] { o.hw.barrier(); }))
      return fatalFail(kErrHfi);
    o.ring();
    return kOk;
  }

  int prop1(uint32_t id, uint32_t port, uint32_t payloadInfo, uint32_t val)
  {
    return txPkt(id, 0, port, payloadInfo, &val, 1);
  }

  int prop2(uint32_t id, uint32_t port, uint32_t payloadInfo, uint32_t w0, uint32_t w1)
  {
    const uint32_t v[2] = {w0, w1};
    return txPkt(id, 0, port, payloadInfo, v, 2);
  }

  int queueBuf(const Buffer &b, uint32_t flags, uint32_t dataOffset, uint32_t dataSize, uint64_t ts)
  {
    // HFI Gen2 buffer packet payload (16 u32 words = 64 bytes, payloadInfo=5, VideoSession.h:297).
    const uint32_t words[16] = {
      b.type,
      b.index,
      b.iova(),
      0,
      0, // addr_offset
      b.capacity,
      dataOffset,
      dataSize,
      uint32_t(ts & 0xffffffffu),
      uint32_t(ts >> 32),
      flags,
      0, 0, 0, 0, 0,
    };
    return txPkt(enc_hfi::kCmdBuffer, kHfiHostIntr, b.port, enc_hfi::kPayloadBuffer, words, 16);
  }

  bool waitCmdqDrained(uint64_t limitMs)
  {
    const uint64_t end = o.hw.nowUs() + limitMs * 1000ull;
    for (;;) {
      const uint32_t qh = hfi::qhdr(hfi::kCmdq);
      if (o.mem.ld(qh + hfi::kQRead) == o.mem.ld(qh + hfi::kQWrite)) return true;
      if (o.hw.nowUs() >= end) return false;
      // Bounded poll for HFI CMDQ drain (Linux iris_core.h IRIS_HW_RESPONSE_TIMEOUT).
      o.hw.sleepMs(enc_hfi::kPollSleepMs);
    }
  }

  int start(uint32_t sid, const EncParams &p)
  {
    if (!sid || !geom.configure(p.width, p.height, p.stage1,
                                p.rateControl == 2 || p.rateControl == 3, p.hevc, p.bitDepth, p.ltrCount))
      return fail(kErrHfi);
    if (!populateEncLayout(layout, geom)) return fail(kErrNoMemory);
    sessionId = sid;
    params = p;
    if (!o.router.add(sid, this, &EncSession::routed)) return fail(kErrHfi);

    // Stage A: Enable Q2 firmware error/fatal/high diagnostics, then OPEN + CODEC (2=AVC, 4=HEVC).
    // No DEC_DEFAULT_HEADER, no SUBSCRIBE_MODE.
    if (int rc = txDebugConfig()) return rc;
    if (int rc = txPkt(enc_hfi::kCmdOpen, kHfiHostIntr | kHfiHostResponse, enc_hfi::kPortNone,
                       enc_hfi::kPayloadU32, &sessionId, 1, true))
      return rc;
    stats.opened = true;
    if (!waitCmdqDrained(enc_hfi::kCmdWaitMs)) return fail(kErrHfiTimeout);
    const uint32_t codecId = p.hevc ? enc_hfi::kCodecEncodeHevc : enc_hfi::kCodecEncodeAvc;
    if (int rc = prop1(enc_hfi::kPropCodec, enc_hfi::kPortNone, enc_hfi::kPayloadU32Enum, codecId))
      return rc;

    // Stage B: Input port (Port 2, RAW) properties (Linux iris_venc.c iris_venc_set_properties).
    const uint32_t rawRes = (geom.width << 16) | geom.height;
    const uint32_t bsRes = (geom.codedWidth << 16) | geom.codedHeight;
    const uint32_t bsCropRightBottom = ((geom.codedWidth - geom.width) << 16) | (geom.codedHeight - geom.height);
    const uint32_t pxStride = geom.stride / (geom.bitDepth == 10 ? 2u : 1u);
    const uint32_t yPlane = (pxStride << 16) | geom.scanlines;
    const uint32_t uvPlane = (pxStride << 16) | ((geom.scanlines / 2 + 15) & ~15u);
    const uint32_t colorFmt = geom.bitDepth == 10 ? enc_hfi::kColorFmtP010 : enc_hfi::kColorFmtNv12;

    if (int rc = prop1(enc_hfi::kPropColorFormat, enc_hfi::kPortRaw, enc_hfi::kPayloadU32Enum, colorFmt)) return rc;
    if (int rc = prop1(enc_hfi::kPropRawResolution, enc_hfi::kPortRaw, enc_hfi::kPayload32Packed, rawRes)) return rc;
    if (int rc = prop2(enc_hfi::kPropCropOffsets, enc_hfi::kPortRaw, enc_hfi::kPayload64Packed, 0, 0)) return rc;
    if (int rc = prop2(enc_hfi::kPropLinearStrideScanline, enc_hfi::kPortRaw, enc_hfi::kPayload64Packed, yPlane, uvPlane)) return rc;
    if (int rc = prop1(enc_hfi::kPropSignalColorInfo, enc_hfi::kPortRaw, enc_hfi::kPayload32Packed, p.colorInfo)) return rc;
    if (int rc = prop1(enc_hfi::kPropBufHostMaxCount, enc_hfi::kPortRaw, enc_hfi::kPayloadU32, 64)) return rc;

    // Output port (Port 1, BITSTREAM) & session (Port 0) properties.
    if (int rc = prop1(enc_hfi::kPropBitstreamRes, enc_hfi::kPortBitstream, enc_hfi::kPayload32Packed, bsRes)) return rc;
    if (int rc = prop2(enc_hfi::kPropCropOffsets, enc_hfi::kPortBitstream, enc_hfi::kPayload64Packed, 0, bsCropRightBottom)) return rc;
    if (int rc = prop1(enc_hfi::kPropFrameRate, enc_hfi::kPortBitstream, enc_hfi::kPayloadQ16, p.fps << 16)) return rc;
    if (int rc = prop1(enc_hfi::kPropProfile, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32Enum, p.profile)) return rc;
    if (int rc = prop1(enc_hfi::kPropLevel, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32Enum, p.level)) return rc;
    if (p.hevc) {
      if (int rc = prop1(enc_hfi::kPropTier, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32Enum, p.tier)) return rc;
      // Note: HFI_PROP_LUMA_CHROMA_BIT_DEPTH (kPropBitDepth) is decoder-only on SM8750 Iris VPU 3.5
      // (Qualcomm msm_vidc_pineapple.c BIT_DEPTH has DEC only). 10-bit HEVC encoding is selected
      // solely via Port 2 HFI_COLOR_FMT_P010 (3) + Port 1 HFI_H265_PROFILE_MAIN_10 (2).
    }
    if (int rc = prop1(enc_hfi::kPropStage, enc_hfi::kPortNone, enc_hfi::kPayloadU32, p.stage1 ? 1u : 2u)) return rc;
    if (int rc = prop1(enc_hfi::kPropPipe, enc_hfi::kPortNone, enc_hfi::kPayloadU32, EncGeometry::kPipes)) return rc;
    if (int rc = prop1(enc_hfi::kPropSeqHeaderMode, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32Enum,
                       enc_hfi::kSeqHeaderPrefixWithSyncFrame)) return rc;
    if (int rc = prop1(enc_hfi::kPropRateControl, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32Enum, p.rateControl)) return rc;
    if (p.rateControl == 3) {
      if (int rc = prop1(enc_hfi::kPropQpPacked, enc_hfi::kPortBitstream, enc_hfi::kPayload32Packed, packedQp(kDefaultQp))) return rc;
    }
    if (p.ltrCount) {
      if (int rc = prop1(enc_hfi::kPropLtrCount, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, p.ltrCount)) return rc;
    }
    if (p.layers) {
      if (int rc = prop1(enc_hfi::kPropLayerEncodingType, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32Enum, enc_hfi::kHierPSlidingWindow)) return rc;
      if (int rc = prop1(enc_hfi::kPropLayerCount, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, p.layers)) return rc;
    }
    if (int rc = prop1(enc_hfi::kPropTimeDeltaRc, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, 0)) return rc;
    if (int rc = prop1(enc_hfi::kPropTotalBitrate, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, p.bitrate)) return rc;
    if (p.rateControl == 1 || p.peakBitrate >= p.bitrate) {
      const uint32_t peak = p.peakBitrate >= p.bitrate ? p.peakBitrate : p.bitrate;
      if (int rc = prop1(enc_hfi::kPropTotalPeakBitrate, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, peak)) return rc;
    }
    if (int rc = prop1(enc_hfi::kPropMaxGopFrames, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, p.gopFrames)) return rc;
    if (int rc = prop1(enc_hfi::kPropMaxBFrames, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, 0)) return rc;
    if (!p.hevc) {
      if (int rc = prop1(enc_hfi::kPropCabacSession, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, p.cabac)) return rc;
    }
    if (int rc = prop1(enc_hfi::kPropBufHostMaxCount, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, 64)) return rc;
    if (p.qpValid) {
      // SM8750 Iris VPU 3.5 shifts 10-bit HEVC QP wire values by +12 (representing [-12..51] as [0..63]).
      const uint32_t qpOff = geom.bitDepth == 10 ? 12u : 0u;
      const uint32_t minQ = (uint32_t(p.minQp) + qpOff) > 63u ? 63u : (uint32_t(p.minQp) + qpOff);
      const uint32_t maxQ = (uint32_t(p.maxQp) + qpOff) > 63u ? 63u : (uint32_t(p.maxQp) + qpOff);
      const uint32_t minPack = minQ | (minQ << 8) | (minQ << 16) | (0x7u << 24);
      const uint32_t maxPack = maxQ | (maxQ << 8) | (maxQ << 16) | (0x7u << 24);
      if (int rc = prop1(enc_hfi::kPropMinQpPacked, enc_hfi::kPortBitstream, enc_hfi::kPayload32Packed, minPack)) return rc;
      if (int rc = prop1(enc_hfi::kPropMaxQpPacked, enc_hfi::kPortBitstream, enc_hfi::kPayload32Packed, maxPack)) return rc;
    }

    // Stage C: Queue ARP (Port 0) + internal scratch buffers (Port 1).
    auto queueInternal = [&](uint32_t type) -> int {
      const Buffer *b = layout.find(type, 0);
      return b ? queueBuf(*b, enc_hfi::kBufFlagHostHold, 0, 0, 0) : fail(kErrHfi);
    };
    if (int rc = queueInternal(Arp)) return rc;
    if (int rc = queueInternal(Bin)) return rc;
    if (int rc = prop1(enc_hfi::kPropComvBufCount, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32,
                       EncGeometry::kOutputSlots)) return rc;
    if (int rc = queueInternal(Comv)) return rc;
    if (int rc = queueInternal(NonComv)) return rc;
    if (int rc = queueInternal(Line)) return rc;
    if (int rc = queueInternal(Dpb)) return rc;

    // Start both ports (no PSC / SETTINGS_CHANGE phase for encoders; matches VideoSession.h:813).
    if (int rc = txPkt(enc_hfi::kCmdStart, kHfiHostIntr | kHfiHostResponse, enc_hfi::kPortRaw, enc_hfi::kPayloadNone)) return rc;
    rawStartSent = true;
    if (int rc = txPkt(enc_hfi::kCmdStart, kHfiHostIntr | kHfiHostResponse, enc_hfi::kPortBitstream, enc_hfi::kPayloadNone)) return rc;
    bsStartSent = true;
    const uint64_t end = o.hw.nowUs() + enc_hfi::kCmdWaitMs * 1000ull;
    for (;;) {
      if (int rc = pump()) return rc;
      if (stats.startRawAck && stats.startBsAck) break;
      if (o.hw.nowUs() >= end)
        return fail(kErrHfiTimeout, enc_hfi::kCmdStart, 0,
                    stats.startRawAck ? enc_hfi::kPortBitstream : enc_hfi::kPortRaw);
      o.hw.sleepMs(enc_hfi::kPollSleepMs);
    }
    stats.started = true;

    // Pre-queue all 4 BITSTREAM output buffers on Port 1.
    for (unsigned i = 0; i < EncGeometry::kOutputSlots; ++i) {
      const Buffer *b = layout.find(Bitstream, i);
      if (!b) return fail(kErrHfi);
      if (int rc = queueBuf(*b, enc_hfi::kBufFlagHostHold, 0, 0, 0)) return rc;
      outputQueued[i] = true;
      ++stats.bsQueued;
    }
    return pump();
  }

  // Claim a free RAW input slot so the caller writes active NV12 rows straight into the arena.
  // Returns 0 on success, 1 on backpressure (all slots in flight), negative on error.
  int acquireInput(uint32_t &index, uint8_t *&cpu, uint32_t &capacity)
  {
    if (stats.error) return stats.error;
    if (!stats.started) return kErrHfi;
    for (unsigned i = 0; i < EncGeometry::kInputSlots; ++i) {
      if (inputBusy[i]) continue;
      const Buffer *b = layout.find(Raw, i);
      if (!b) return fail(kErrHfi);
      inputBusy[i] = true;
      index = i;
      cpu = const_cast<uint8_t *>(layout.cpu + b->off);
      capacity = b->capacity;
      return 0;
    }
    return 1;
  }

  void abortInput(uint32_t index)
  {
    if (index < EncGeometry::kInputSlots) inputBusy[index] = false;
  }

  bool anyInputBusy() const
  {
    for (unsigned i = 0; i < EncGeometry::kInputSlots; ++i)
      if (inputBusy[i]) return true;
    return false;
  }

  uint64_t deadlineUs() const { return cleanup ? UINT64_MAX : deadline; }

  static constexpr uint32_t kDefaultQp = 20; // Linux iris_platform_common.h DEFAULT_QP
  // One quantiser for I, P and B pictures, all three enabled (Linux iris_ctrls.c iris_set_frame_qp).
  static uint32_t packedQp(uint32_t qp) { return qp | qp << 8 | qp << 16 | 7u << 24; }

  int submitInput(uint32_t index, uint64_t token, const EncFrame &frame = {})
  {
    if (stats.error) return stats.error;
    if (!stats.started || index >= EncGeometry::kInputSlots || !inputBusy[index]) return fail(kErrHfi);
    const Buffer *b = layout.find(Raw, index);
    if (!b || geom.raw > b->capacity) return fail(kErrHfi);

    // Coherent WB-RWA / SH_IS SMMU arena: barrier orders CPU RAW writes before HFI doorbell (VideoSession.h).
    o.hw.barrier();
    if (frame.bitrate && frame.bitrate != params.bitrate && params.rateControl != 3) {
      if (int rc = prop1(enc_hfi::kPropTotalBitrate, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, frame.bitrate))
        return rc;
      if (params.rateControl == 1) {
        if (int rc = prop1(enc_hfi::kPropTotalPeakBitrate, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, frame.bitrate))
          return rc;
      }
      params.bitrate = frame.bitrate;
    }
    if (frame.gop >= 0 && uint32_t(frame.gop) != params.gopFrames) {
      if (int rc = prop1(enc_hfi::kPropMaxGopFrames, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, uint32_t(frame.gop)))
        return rc;
      params.gopFrames = uint32_t(frame.gop);
    }
    if (frame.colorInfo && frame.colorInfo != params.colorInfo) {
      if (int rc = prop1(enc_hfi::kPropSignalColorInfo, enc_hfi::kPortRaw, enc_hfi::kPayload32Packed, frame.colorInfo))
        return rc;
      params.colorInfo = frame.colorInfo;
    }
    if (frame.key) {
      if (int rc = prop1(enc_hfi::kPropRequestSyncFrame, enc_hfi::kPortRaw, enc_hfi::kPayloadU32Enum,
                         enc_hfi::kSyncFrameWithPrefixSeqHdr))
        return rc;
    }
    if (frame.qp && params.rateControl == 3) {
      if (int rc = prop1(enc_hfi::kPropQpPacked, enc_hfi::kPortRaw, enc_hfi::kPayload32Packed, packedQp(frame.qp))) return rc;
    }
    if (frame.layers && frame.layers != params.layers) {
      if (int rc = prop1(enc_hfi::kPropLayerCount, enc_hfi::kPortBitstream, enc_hfi::kPayloadU32, frame.layers)) return rc;
      params.layers = frame.layers;
    }
    if (frame.markLtr >= 0) {
      if (int rc = prop1(enc_hfi::kPropLtrMark, enc_hfi::kPortRaw, enc_hfi::kPayloadU32, uint32_t(frame.markLtr))) return rc;
    }
    if (frame.useLtr) {
      if (int rc = prop1(enc_hfi::kPropLtrUse, enc_hfi::kPortRaw, enc_hfi::kPayloadU32, frame.useLtr)) return rc;
    }
    inputToken[index] = token;
    if (int rc = queueBuf(*b, enc_hfi::kBufFlagHostHold, 0, geom.raw, token)) return rc;
    ++stats.rawQueued;
    ++pendingOutputs;
    if (deadline == UINT64_MAX) deadline = o.hw.nowUs() + enc_hfi::kProgressTimeoutMs * 1000ull;
    return 0;
  }

  int handleMessage(const uint32_t *msg, uint32_t bytes)
  {
    if (bytes < kHfiHeaderBytes + kHfiPacketBytes || bytes > kHfiCorePacketBytes ||
        (bytes & 3) || msg[0] != bytes)
      return fatalFail(kErrHfi);
    const uint32_t sid = msg[1], count = msg[7];
    if (!count || count > (bytes - kHfiHeaderBytes) / kHfiPacketBytes) return fatalFail(kErrHfi);
    uint32_t at = kHfiHeaderBytes;
    for (uint32_t i = 0; i < count; ++i) {
      if (at > bytes || bytes - at < kHfiPacketBytes) return fatalFail(kErrHfi);
      const uint32_t sz = msg[at / 4];
      if (sz < kHfiPacketBytes || (sz & 3) || sz > bytes - at) return fatalFail(kErrHfi);
      at += sz;
    }
    if (at != bytes) return fatalFail(kErrHfi);
    at = kHfiHeaderBytes;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t *p = msg + at / 4;
      const uint32_t sz = p[0], type = p[1], flags = p[2], port = p[4];
      if ((flags & kHfiFwSystemError) || (type > kHfiSysErrorBegin && type < kHfiSysErrorEnd)) {
        o.router.fatal = kErrSysError;
        return fail(kErrSysError, type, flags, port);
      }
      at += sz;
    }
    at = kHfiHeaderBytes;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t *p = msg + at / 4;
      const uint32_t sz = p[0], type = p[1], flags = p[2], port = p[4];
      if (!sid) {
        if (flags & enc_hfi::kFwError) return fatalFail(kErrHfi, type, flags, port);
        at += sz;
        continue;
      }
      if (sid != sessionId || stats.closeAck) return fatalFail(kErrHfi, type, flags, port);
      if (type == enc_hfi::kCmdStart) {
        if (!(flags & enc_hfi::kFwSuccess) || (flags & enc_hfi::kFwError)) {
          if (recoverCleanup) {
            o.hw.note("V11 enc recovery trailing START error port %u flags %08x ignored", port, flags);
          } else {
            return fail(kErrHfi, type, flags, port);
          }
        } else if (port == enc_hfi::kPortRaw) {
          stats.startRawAck = true;
        } else if (port == enc_hfi::kPortBitstream) {
          stats.startBsAck = true;
        }
      } else if (type == enc_hfi::kCmdStop) {
        const bool validPort = port == enc_hfi::kPortRaw || port == enc_hfi::kPortBitstream;
        if (!validPort || stopPending != port)
          return fatalFail(kErrHfi, type, flags, port);
        auto acceptStop = [&] {
          if (port == enc_hfi::kPortRaw) stats.stopRawAck = true;
          else stats.stopBsAck = true;
          stopPending = 0;
        };
        if ((flags & enc_hfi::kFwSuccess) && !(flags & enc_hfi::kFwError)) {
          acceptStop();
        } else if (recoverCleanup && (flags & enc_hfi::kFwError)) {
          o.hw.note("V11 enc recovery STOP port %u accepted as session-error-ack", port);
          acceptStop();
        } else if (cleanup && stats.rawQueued == 0) {
          // An idle 0-frame encoder session may decline STOP on a port that never saw input;
          // still proceed to HFI_CMD_CLOSE so a healthy VPU is not quarantined.
          o.hw.note("V11 enc idle STOP port %u flags %08x tolerated (rawQueued=0)", port, flags);
          acceptStop();
        } else {
          return fatalFail(kErrHfi, type, flags, port);
        }
      } else if (type == enc_hfi::kCmdClose) {
        if (!closeSent || port != enc_hfi::kPortNone ||
            !(flags & enc_hfi::kFwSuccess) || (flags & enc_hfi::kFwError))
          return fatalFail(kErrHfi, type, flags, port);
        stats.closeAck = true;
      } else if ((flags & enc_hfi::kFwError) || (type > enc_hfi::kSessionErrorBegin && type < enc_hfi::kSessionErrorEnd)) {
        if (recoverCleanup) {
          o.hw.note("V11 enc recovery trailing session-error type %08x flags %08x port %u ignored", type, flags, port);
        } else if (cleanup && stats.rawQueued == 0) {
          o.hw.note("V11 enc idle teardown session-error type %08x flags %08x port %u ignored", type, flags, port);
        } else {
          return fail(kErrHfi, type, flags, port);
        }
      } else if (type == enc_hfi::kCmdBuffer && sz >= kHfiPacketBytes + 64) {
        const uint32_t *w = p + 8;
        const uint32_t btype = w[0], idx = w[1], off = w[6], dlen = w[7], bflags = w[10];
        const uint64_t ts = uint64_t(w[8]) | (uint64_t(w[9]) << 32);
        if (btype == Raw && port == enc_hfi::kPortRaw) {
          if (idx >= EncGeometry::kInputSlots || !inputBusy[idx]) return fatalFail(kErrHfi, type, flags, port);
          inputBusy[idx] = false;
          ++stats.rawDone;
          deadline = (pendingOutputs || anyInputBusy()) ? (o.hw.nowUs() + enc_hfi::kProgressTimeoutMs * 1000ull) : UINT64_MAX;
        } else if (btype == Bitstream && port == enc_hfi::kPortBitstream) {
          if (idx >= EncGeometry::kOutputSlots || !outputQueued[idx]) return fatalFail(kErrHfi, type, flags, port);
          const Buffer *b = layout.find(Bitstream, idx);
          if (!b || off > b->capacity || dlen > b->capacity - off) return fatalFail(kErrHfi, type, flags, port);
          outputQueued[idx] = false;
          ++stats.bsDone;
          if (pendingOutputs && dlen > 0) --pendingOutputs;
          deadline = (pendingOutputs || anyInputBusy()) ? (o.hw.nowUs() + enc_hfi::kProgressTimeoutMs * 1000ull) : UINT64_MAX;
          if (!cleanup && dlen > 0) {
            if (outCount >= kOutCap) return fatalFail(kErrHfi, type, flags, port);
            o.hw.barrier();
            outputHeld[idx] = true;
            outputs[(outHead + outCount) % kOutCap] = EncOutput{ts, idx, off, dlen, bflags};
            ++outCount;
          } else if (!cleanup) {
            // Zero-length bitstream return during normal run: recycle slot immediately.
            if (int rc = queueBuf(*b, enc_hfi::kBufFlagHostHold, 0, 0, 0)) return rc;
            outputQueued[idx] = true;
            ++stats.bsQueued;
          }
        }
      }
      at += sz;
    }
    return 0;
  }

  int pump()
  {
    if (recoverCleanup) {
      if (cleanupError) return cleanupError;
    } else if (stats.error) {
      return stats.error;
    }
    o.watchdogSeen |= o.ops.rd(kIris + kWrapperIntrStatus) & (1u << 3);
    if (o.watchdogSeen) return fail(kErrWatchdog);
    if (const int fault = o.checkFault()) return fail(fault);
    for (unsigned n = 0; n < 64; ++n) {
      uint32_t bytes = 0;
      const int rc = hfi::read(o.mem, hfi::kMsgq, o.rx, sizeof o.rx, &bytes, [&] { o.hw.barrier(); });
      if (rc == 1) break;
      if (rc < 0) return fatalFail(kErrHfi);
      if (bytes >= kHfiHeaderBytes && o.rx[1] && o.rx[1] != sessionId) {
        o.router.deliver(o.rx, bytes);
        continue;
      }
      if (const int hrc = handleMessage(o.rx, bytes)) return hrc;
    }
    if (o.router.fatal) return fatalFail(o.router.fatal);
    if (!pendingOutputs && !anyInputBusy()) deadline = UINT64_MAX;
    if (!cleanup && deadline != UINT64_MAX && o.hw.nowUs() >= deadline)
      return fail(kErrHfiTimeout);
    return 0;
  }

  bool popOutput(EncOutput &out)
  {
    if (!outCount) return false;
    out = outputs[outHead];
    outHead = (outHead + 1) % kOutCap;
    --outCount;
    return true;
  }

  int releaseOutput(uint32_t index)
  {
    if (index >= EncGeometry::kOutputSlots || !outputHeld[index]) return fail(kErrHfi);
    outputHeld[index] = false;
    if (cleanup || stats.error) return 0;
    const Buffer *b = layout.find(Bitstream, index);
    if (!b) return fail(kErrHfi);
    if (int rc = queueBuf(*b, enc_hfi::kBufFlagHostHold, 0, 0, 0)) return rc;
    outputQueued[index] = true;
    ++stats.bsQueued;
    return 0;
  }

  // Stop order: STOP(Port 2 RAW input) -> STOP(Port 1 BITSTREAM output) -> CLOSE(Port 0).
  int shutdown(bool recoverSession = false)
  {
    cleanup = true;
    recoverCleanup = recoverSession;
    if (recoverCleanup) {
      if (!sessionRecoverable()) return stats.error ? stats.error : kErrHfi;
    } else if (!stats.opened || stats.error) {
      return stats.error;
    }
    auto waitFlag = [&](const bool &flag) -> int {
      const uint64_t end = o.hw.nowUs() + enc_hfi::kCmdWaitMs * 1000ull;
      while (!flag) {
        if (int rc = pump()) return rc;
        if (flag) break;
        if (o.hw.nowUs() >= end) return fail(kErrHfiTimeout);
        // Bounded shutdown ACK wait (Linux iris_core.h IRIS_HW_RESPONSE_TIMEOUT).
        o.hw.sleepMs(enc_hfi::kPollSleepMs);
      }
      return 0;
    };
    const uint32_t syncFlags = kHfiHostIntr | kHfiHostResponse | kHfiHostNonDiscardable;
    if (rawStartSent) {
      stopPending = enc_hfi::kPortRaw;
      if (int rc = txPkt(enc_hfi::kCmdStop, syncFlags, enc_hfi::kPortRaw, enc_hfi::kPayloadNone)) return rc;
      if (int rc = waitFlag(stats.stopRawAck)) return rc;
    }
    if (bsStartSent) {
      stopPending = enc_hfi::kPortBitstream;
      if (int rc = txPkt(enc_hfi::kCmdStop, syncFlags, enc_hfi::kPortBitstream, enc_hfi::kPayloadNone)) return rc;
      if (int rc = waitFlag(stats.stopBsAck)) return rc;
    }
    if (stats.opened) {
      closeSent = true;
      if (int rc = txPkt(enc_hfi::kCmdClose, syncFlags, enc_hfi::kPortNone, enc_hfi::kPayloadNone)) return rc;
      if (int rc = waitFlag(stats.closeAck)) return rc;
    }
    // An error queued behind the CLOSE reply still keeps the arena with the core.
    return pump();
  }
};

} // namespace session
} // namespace sm8750video
