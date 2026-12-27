// SPDX-License-Identifier: APSL-2.0
// Host test for unified SM8750 RPMh cmd-db parsing, sleep/wake cache, ADSP handover gating, and VCD TCS packing.

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "sm8750_rpmh.h"

struct synthetic_cmddb {
	struct sm8750_cmddb_header hdr;
	struct sm8750_cmddb_entry  arcs[8];
	struct sm8750_cmddb_entry  vrms[8];
	struct sm8750_cmddb_entry  bcms[24];
	uint8_t                   aux[24 * 8];
};

static void
set_name8(uint8_t dst[8], const char *s)
{
	memset(dst, 0, 8);
	for (size_t i = 0; i < 8 && s[i] != '\0'; i++) {
		dst[i] = (uint8_t)s[i];
	}
}

static uint32_t
plan_count_addr(const struct sm8750_rpmh_tcs_batch batches[2], uint32_t addr, uint32_t *out_data, bool *out_resp)
{
	uint32_t hits = 0u;
	for (uint32_t b = 0; b < 2u; b++) {
		for (uint32_t c = 0; c < batches[b].count; c++) {
			if (batches[b].cmds[c].addr == addr) {
				if (out_data) *out_data = batches[b].cmds[c].data;
				if (out_resp) *out_resp = batches[b].resp_req[c];
				hits++;
			}
		}
	}
	return hits;
}

static void
test_cmddb_arc_keepalive_and_handover(void)
{
	struct synthetic_cmddb db;
	memset(&db, 0, sizeof(db));
	db.hdr.version = 1u;
	db.hdr.magic[0] = 0xdbu;
	db.hdr.magic[1] = 0x30u;
	db.hdr.magic[2] = 0x03u;
	db.hdr.magic[3] = 0x0cu;

	const char *arc_names[] = { "cx.lvl", "xo.lvl", "nsp2.lvl", "lcx.lvl", "lmx.lvl", "mxa.lvl" };
	db.hdr.header[0].slv_id = SM8750_CMD_DB_SLV_ARC;
	db.hdr.header[0].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, arcs) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[0].cnt = 6u;
	for (uint32_t i = 0; i < 6u; i++) {
		set_name8(db.arcs[i].id, arc_names[i]);
		db.arcs[i].addr = 0x30000u + i * 4u;
	}

	const char *bcm_names[] = { "CN0", "MC0", "QUP0", "QUP1", "QUP2", "SH0", "SN0", "SN2" };
	const uint8_t bcm_vcds[] = { 1u, 0u, 2u, 2u, 3u, 4u, 5u, 6u };
	db.hdr.header[1].slv_id = SM8750_CMD_DB_SLV_BCM;
	db.hdr.header[1].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, bcms) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[1].data_offset = (uint16_t)(offsetof(struct synthetic_cmddb, aux) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[1].cnt = 8u;
	for (uint32_t i = 0; i < 8u; i++) {
		set_name8(db.bcms[i].id, bcm_names[i]);
		db.bcms[i].addr = 0x50000u + i * 4u;
		db.bcms[i].len = 8u;
		db.bcms[i].offset = (uint16_t)(i * 8u);
		db.aux[i * 8u + 6u] = bcm_vcds[i];
	}

	struct sm8750_rpmh_cache cache;
	memset(&cache, 0, sizeof(cache));
	cache.soccp_parked = true;   /* the SoCCP in D3: its path vote and the gate are test_soccp_path_vote_and_gate */
	assert(sm8750_rpmh_seed_from_cmddb(&cache, &db, sizeof(db)));

	struct sm8750_rpmh_flush_plan plan;
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);

	uint32_t data = 0u;
	bool resp = false;
	/* cx.lvl, xo.lvl, nsp2.lvl withdrawn to 0; lcx/lmx blocked before kHandover; mxa excluded. */
	assert(plan_count_addr(plan.sleep, 0x30000u, &data, &resp) == 1u && data == 0u && !resp);
	assert(plan_count_addr(plan.sleep, 0x30004u, &data, &resp) == 1u && data == 0u && !resp);
	assert(plan_count_addr(plan.sleep, 0x30008u, &data, &resp) == 1u && data == 0u && !resp);
	assert(plan_count_addr(plan.sleep, 0x3000Cu, NULL, NULL) == 0u); /* lcx */
	assert(plan_count_addr(plan.sleep, 0x30010u, NULL, NULL) == 0u); /* lmx */
	assert(plan_count_addr(plan.sleep, 0x30014u, NULL, NULL) == 0u); /* mxa excluded */
	/* Each ARC's WAKE word. xo.lvl is this kernel's (Linux's clk-rpmh bi_tcxo for its consumers): 3 again at every wake.
	 * cx.lvl and nsp2.lvl have no owner yet: 0 from the first sleep on and no WAKE word, as an unused rpmhpd domain after
	 * sync_state. A driver's ACTIVE vote (the GPU's gfx.lvl, say) becomes the WAKE word, 0 still asleep. */
	assert(plan_count_addr(plan.wake, 0x30004u, &data, &resp) == 1u && data == SM8750_RPMH_XO_ON && resp);
	assert(plan_count_addr(plan.wake, 0x30000u, NULL, NULL) == 0u && plan_count_addr(plan.wake, 0x30008u, NULL, NULL) == 0u);
	assert(sm8750_rpmh_cache_update(&cache, SM8750_RPMH_STATE_ACTIVE, 0x30008u, 2u));
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	assert(plan_count_addr(plan.sleep, 0x30008u, &data, NULL) == 1u && data == 0u);
	assert(plan_count_addr(plan.wake, 0x30008u, &data, &resp) == 1u && data == 2u && resp);
	/* Its owner taking the vote back to 0 leaves nothing to write: 0 awake and asleep. */
	assert(sm8750_rpmh_cache_update(&cache, SM8750_RPMH_STATE_ACTIVE, 0x30008u, 0u));
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	assert(plan_count_addr(plan.sleep, 0x30008u, NULL, NULL) == 0u && plan_count_addr(plan.wake, 0x30008u, NULL, NULL) == 0u);

	/* Keepalive BCMs: SN0 (0x50018) sleep=0 valid=0, wake=1 valid=1; SN2 (0x5001C) not keepalive. */
	assert(plan_count_addr(plan.sleep, 0x50018u, &data, &resp) == 1u &&
	    (data & ~SM8750_BCM_COMMIT_BIT) == 0u && !resp);
	assert(plan_count_addr(plan.wake, 0x50018u, &data, &resp) == 1u &&
	    (data & SM8750_BCM_COMMIT_BIT) != 0u && (data & 0x3FFFu) == 1u && resp);
	/* SN2 (0x5001C), an HLOS BCM nobody voted: 0 asleep, nothing restored at the wake. */
	assert(plan_count_addr(plan.sleep, 0x5001Cu, &data, &resp) == 1u &&
	    (data & ~SM8750_BCM_COMMIT_BIT) == 0u && !resp);
	assert(plan_count_addr(plan.wake, 0x5001Cu, NULL, NULL) == 0u);

	/* After ADSP handover, lcx.lvl and lmx.lvl withdraw on sleep. */
	sm8750_rpmh_mark_adsp_handover(&cache);
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	assert(plan_count_addr(plan.sleep, 0x3000Cu, &data, NULL) == 1u && data == 0u);
	assert(plan_count_addr(plan.sleep, 0x30010u, &data, NULL) == 1u && data == 0u);
	assert(plan_count_addr(plan.sleep, 0x30014u, NULL, NULL) == 0u);
}

static void
test_vcd_no_split_across_tcs(void)
{
	/* Place 14 VCD=1 BCMs and 4 VCD=2 BCMs -> total 18 > 16; VCD=2 must move intact to TCS 1. */
	struct synthetic_cmddb db;
	memset(&db, 0, sizeof(db));
	db.hdr.version = 1u;
	db.hdr.magic[0] = 0xdbu;
	db.hdr.magic[1] = 0x30u;
	db.hdr.magic[2] = 0x03u;
	db.hdr.magic[3] = 0x0cu;
	db.hdr.header[0].slv_id = SM8750_CMD_DB_SLV_BCM;
	db.hdr.header[0].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, bcms) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[0].data_offset = (uint16_t)(offsetof(struct synthetic_cmddb, aux) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[0].cnt = 18u;
	for (uint32_t i = 0; i < 18u; i++) {
		char name[8];
		snprintf(name, sizeof(name), "B%02u", i);
		set_name8(db.bcms[i].id, name);
		db.bcms[i].addr = 0x50100u + i * 4u;
		db.bcms[i].len = 8u;
		db.bcms[i].offset = (uint16_t)(i * 8u);
		db.aux[i * 8u + 6u] = (i < 14u) ? 1u : 2u;
	}

	struct sm8750_rpmh_cache cache;
	memset(&cache, 0, sizeof(cache));
	assert(sm8750_rpmh_seed_from_cmddb(&cache, &db, sizeof(db)));
	for (uint32_t i = 0; i < 18u; i++) {
		assert(sm8750_rpmh_cache_update(&cache, SM8750_RPMH_STATE_ACTIVE, 0x50100u + i * 4u,
		    SM8750_BCM_TCS_CMD(0u, 1u, 10u, 10u)));
		assert(sm8750_rpmh_cache_update(&cache, SM8750_RPMH_STATE_SLEEP, 0x50100u + i * 4u, 0u));
	}

	struct sm8750_rpmh_flush_plan plan;
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	assert(plan.sleep[0].count == 14u);
	assert(plan.sleep[1].count == 4u);
	assert((plan.sleep[0].cmds[13].data & SM8750_BCM_COMMIT_BIT) != 0u);
	assert((plan.sleep[1].cmds[3].data & SM8750_BCM_COMMIT_BIT) != 0u);
	assert((plan.sleep[1].cmds[0].data & SM8750_BCM_COMMIT_BIT) == 0u);
	assert(plan.wake[0].count == 14u);
	assert(plan.wake[1].count == 4u);
	assert(plan.wake[0].resp_req[0] && !plan.sleep[0].resp_req[0]);
}

struct fake_tcs {
	uint32_t control;
	uint32_t status;
	uint32_t cmd_enable;
	uint32_t msgid[SM8750_RPMH_MAX_NCPT];
	uint32_t addr[SM8750_RPMH_MAX_NCPT];
	uint32_t data[SM8750_RPMH_MAX_NCPT];
	uint32_t cmd_status[SM8750_RPMH_MAX_NCPT];
	uint32_t trigger_delay_us;
	uint32_t armed_elapsed_us;
	bool     armed;
	bool     never_complete;
};

struct fake_rsc {
	uint32_t        irq_enable;
	uint32_t        raw_irq_pending;
	uint32_t        write_count;
	struct fake_tcs tcs[SM8750_RPMH_ACTIVE_TCS_CNT];
};

static void
fake_rsc_init(struct fake_rsc *r)
{
	memset(r, 0, sizeof(*r));
	for (uint32_t t = 0u; t < SM8750_RPMH_ACTIVE_TCS_CNT; t++) {
		r->tcs[t].status = 1u;
	}
}

static uint32_t
fake_rsc_rd32(void *ctx, uint32_t off)
{
	const struct fake_rsc *r = (const struct fake_rsc *)ctx;
	if (off == SM8750_RPMH_TCS_OFFSET + SM8750_RSC_IRQ_ENABLE) {
		return r->irq_enable;
	}
	if (off == SM8750_RPMH_TCS_OFFSET + SM8750_RSC_IRQ_STATUS) {
		return r->raw_irq_pending & r->irq_enable;
	}
	for (uint32_t t = 0u; t < SM8750_RPMH_ACTIVE_TCS_CNT; t++) {
		if (off == sm8750_rpmh_tcs_off(t, SM8750_RSC_TCS_CONTROL)) {
			return r->tcs[t].control;
		}
		if (off == sm8750_rpmh_tcs_off(t, SM8750_RSC_TCS_STATUS)) {
			return r->tcs[t].status;
		}
		if (off == sm8750_rpmh_tcs_off(t, SM8750_RSC_TCS_CMD_ENABLE)) {
			return r->tcs[t].cmd_enable;
		}
		for (uint32_t c = 0u; c < SM8750_RPMH_MAX_NCPT; c++) {
			if (off == sm8750_rpmh_tcs_cmd_off(t, c, SM8750_RSC_TCS_CMD_MSGID)) {
				return r->tcs[t].msgid[c];
			}
			if (off == sm8750_rpmh_tcs_cmd_off(t, c, SM8750_RSC_TCS_CMD_ADDR)) {
				return r->tcs[t].addr[c];
			}
			if (off == sm8750_rpmh_tcs_cmd_off(t, c, SM8750_RSC_TCS_CMD_DATA)) {
				return r->tcs[t].data[c];
			}
			if (off == sm8750_rpmh_tcs_cmd_off(t, c, SM8750_RSC_TCS_CMD_STATUS)) {
				return r->tcs[t].cmd_status[c];
			}
		}
	}
	assert(false && "unexpected register read offset");
	return 0u;
}

static void
fake_rsc_wr32(void *ctx, uint32_t off, uint32_t val)
{
	struct fake_rsc *r = (struct fake_rsc *)ctx;
	r->write_count++;
	if (off == SM8750_RPMH_TCS_OFFSET + SM8750_RSC_IRQ_ENABLE) {
		r->irq_enable = val;
		return;
	}
	if (off == SM8750_RPMH_TCS_OFFSET + SM8750_RSC_IRQ_CLEAR) {
		for (uint32_t t = 0u; t < SM8750_RPMH_ACTIVE_TCS_CNT; t++) {
			if ((val & (1u << t)) != 0u) {
				assert(r->tcs[t].control == 0u);
				assert(r->tcs[t].cmd_enable == 0u);
			}
		}
		r->raw_irq_pending &= ~val;
		return;
	}
	for (uint32_t t = 0u; t < SM8750_RPMH_ACTIVE_TCS_CNT; t++) {
		assert(off != sm8750_rpmh_tcs_off(t, 0x20u)); /* Never touch CMD_WAIT_FOR_CMPL. */
		if (off == sm8750_rpmh_tcs_off(t, SM8750_RSC_TCS_CONTROL)) {
			const uint32_t old = r->tcs[t].control;
			if ((old & SM8750_RSC_TCS_AMC_ENABLE) != 0u &&
			    (val & SM8750_RSC_TCS_AMC_ENABLE) == 0u) {
				assert((old & SM8750_RSC_TCS_AMC_TRIGGER) == 0u);
				assert((val & SM8750_RSC_TCS_AMC_TRIGGER) == 0u);
			}
			r->tcs[t].control = val;
			if ((val & SM8750_RSC_TCS_AMC_TRIGGER) != 0u) {
				assert((val & SM8750_RSC_TCS_AMC_ENABLE) != 0u);
				assert(r->tcs[t].cmd_enable != 0u);
				r->tcs[t].armed = true;
				r->tcs[t].status = 0u;
				r->tcs[t].armed_elapsed_us = 0u;
			}
			return;
		}
		if (off == sm8750_rpmh_tcs_off(t, SM8750_RSC_TCS_CMD_ENABLE)) {
			if (val == 0u) {
				assert((r->tcs[t].control & (SM8750_RSC_TCS_AMC_TRIGGER | SM8750_RSC_TCS_AMC_ENABLE)) == 0u);
				assert(!r->tcs[t].armed);
			}
			r->tcs[t].cmd_enable = val;
			return;
		}
		for (uint32_t c = 0u; c < SM8750_RPMH_MAX_NCPT; c++) {
			if (off == sm8750_rpmh_tcs_cmd_off(t, c, SM8750_RSC_TCS_CMD_MSGID)) {
				r->tcs[t].msgid[c] = val;
				return;
			}
			if (off == sm8750_rpmh_tcs_cmd_off(t, c, SM8750_RSC_TCS_CMD_ADDR)) {
				r->tcs[t].addr[c] = val;
				return;
			}
			if (off == sm8750_rpmh_tcs_cmd_off(t, c, SM8750_RSC_TCS_CMD_DATA)) {
				r->tcs[t].data[c] = val;
				return;
			}
		}
	}
	assert(false && "unexpected register write offset");
}

static void
fake_rsc_delay_us(void *ctx, uint32_t us)
{
	struct fake_rsc *r = (struct fake_rsc *)ctx;
	for (uint32_t t = 0u; t < SM8750_RPMH_ACTIVE_TCS_CNT; t++) {
		if (!r->tcs[t].armed) {
			continue;
		}
		r->tcs[t].armed_elapsed_us += us;
		if (!r->tcs[t].never_complete &&
		    r->tcs[t].armed_elapsed_us >= r->tcs[t].trigger_delay_us) {
			r->tcs[t].armed = false;
			r->tcs[t].status = 1u;
			r->raw_irq_pending |= (1u << t);
			for (uint32_t c = 0u; c < SM8750_RPMH_MAX_NCPT; c++) {
				if ((r->tcs[t].cmd_enable & (1u << c)) != 0u) {
					r->tcs[t].cmd_status[c] = 0x00010101u;
				}
			}
		}
	}
}

static void
test_amc_ignores_stale_cmd_status_and_orders_cleanup(void)
{
	struct fake_rsc rsc;
	fake_rsc_init(&rsc);
	for (uint32_t c = 0u; c < 3u; c++) {
		rsc.tcs[0].cmd_status[c] = SM8750_RSC_CMD_STATUS_COMPL | 0x101u;
	}
	rsc.tcs[0].trigger_delay_us = 30u;

	const struct sm8750_rpmh_io io = {
		.rd32 = fake_rsc_rd32,
		.wr32 = fake_rsc_wr32,
		.delay_us = fake_rsc_delay_us,
		.ctx = &rsc,
	};
	bool stuck[SM8750_RPMH_ACTIVE_TCS_CNT] = { false, false, false };
	const struct sm8750_rpmh_cmd ddr_cmds[3] = {
		{ 0x50008u, SM8750_BCM_TCS_CMD(0u, 1u, 100u, 100u), 1u },
		{ 0x50004u, SM8750_BCM_TCS_CMD(0u, 1u, 100u, 100u), 1u },
		{ 0x50000u, SM8750_BCM_TCS_CMD(1u, 1u, 0u, 1u),     1u },
	};
	struct sm8750_rpmh_tx_diag diag = { 0 };
	assert(sm8750_rpmh_amc_send_chunk(&io, stuck, ddr_cmds, 3u, &diag) == KERN_SUCCESS);
	assert(diag.tcs == 0u && diag.waited_us == 30u);
	assert(diag.rb_addr == ddr_cmds[0].addr && diag.rb_data == ddr_cmds[0].data);
	assert(rsc.tcs[0].control == 0u && rsc.tcs[0].cmd_enable == 0u);
	assert(rsc.irq_enable == 0u && rsc.raw_irq_pending == 0u);

	/* Second write on the same TCS still sees stale CMD_STATUS=0x10101 and must wait for IRQ. */
	const struct sm8750_rpmh_cmd mm1_cmd = { 0x5002Cu, SM8750_BCM_TCS_CMD(1u, 1u, 0u, 1u), 1u };
	memset(&diag, 0, sizeof(diag));
	assert(sm8750_rpmh_amc_send_chunk(&io, stuck, &mm1_cmd, 1u, &diag) == KERN_SUCCESS);
	assert(diag.tcs == 0u && diag.waited_us == 30u);
	assert(diag.rb_addr == mm1_cmd.addr && diag.rb_data == mm1_cmd.data);
	assert(rsc.tcs[0].control == 0u && rsc.tcs[0].cmd_enable == 0u);
}

static void
test_amc_skips_pending_irq_and_preserves_other_irq_bits(void)
{
	struct fake_rsc rsc;
	fake_rsc_init(&rsc);
	/* TCS 0: visible pending IRQ; TCS 1: masked pending IRQ; TCS 2: already enabled by another owner. */
	rsc.irq_enable = (1u << 0) | (1u << 2);
	rsc.raw_irq_pending = (1u << 0) | (1u << 1);
	rsc.tcs[2].trigger_delay_us = 20u;

	const struct sm8750_rpmh_io io = {
		.rd32 = fake_rsc_rd32,
		.wr32 = fake_rsc_wr32,
		.delay_us = fake_rsc_delay_us,
		.ctx = &rsc,
	};
	bool stuck[SM8750_RPMH_ACTIVE_TCS_CNT] = { false, false, false };
	const struct sm8750_rpmh_cmd cmd = { 0x30080u, 6u, 1u };
	struct sm8750_rpmh_tx_diag diag = { 0 };
	assert(sm8750_rpmh_amc_send_chunk(&io, stuck, &cmd, 1u, &diag) == KERN_SUCCESS);
	assert(diag.tcs == 2u && diag.waited_us == 20u);
	assert(rsc.irq_enable == ((1u << 0) | (1u << 2)));
	assert(rsc.raw_irq_pending == ((1u << 0) | (1u << 1)));
}

static void
test_amc_timeout_marks_stuck_and_preserves_inflight_state(void)
{
	struct fake_rsc rsc;
	fake_rsc_init(&rsc);
	rsc.tcs[0].never_complete = true;
	rsc.tcs[1].trigger_delay_us = 10u;

	const struct sm8750_rpmh_io io = {
		.rd32 = fake_rsc_rd32,
		.wr32 = fake_rsc_wr32,
		.delay_us = fake_rsc_delay_us,
		.ctx = &rsc,
	};
	bool stuck[SM8750_RPMH_ACTIVE_TCS_CNT] = { false, false, false };
	const struct sm8750_rpmh_cmd cmd = { 0x300A0u, 3u, 1u };
	struct sm8750_rpmh_tx_diag diag = { 0 };
	assert(sm8750_rpmh_amc_send_chunk(&io, stuck, &cmd, 1u, &diag) == KERN_OPERATION_TIMED_OUT);
	assert(stuck[0] && !stuck[1] && !stuck[2]);
	assert(rsc.tcs[0].control == (SM8750_RSC_TCS_AMC_ENABLE | SM8750_RSC_TCS_AMC_TRIGGER));
	assert(rsc.tcs[0].cmd_enable == 1u);
	assert(rsc.irq_enable == 0u);

	memset(&diag, 0, sizeof(diag));
	assert(sm8750_rpmh_amc_send_chunk(&io, stuck, &cmd, 1u, &diag) == KERN_SUCCESS);
	assert(diag.tcs == 1u && diag.waited_us == 10u);
}

static void
test_non_keepalive_bcm_sleep_and_tcs_decode(void)
{
	struct synthetic_cmddb db;
	memset(&db, 0, sizeof(db));
	db.hdr.version = 1u;
	db.hdr.magic[0] = 0xdbu;
	db.hdr.magic[1] = 0x30u;
	db.hdr.magic[2] = 0x03u;
	db.hdr.magic[3] = 0x0cu;

	db.hdr.header[0].slv_id = SM8750_CMD_DB_SLV_ARC;
	db.hdr.header[0].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, arcs) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[0].cnt = 2u;
	set_name8(db.arcs[0].id, "cx.lvl");
	db.arcs[0].addr = 0x30030u;
	set_name8(db.arcs[1].id, "mx.lvl");
	db.arcs[1].addr = 0x30034u;

	db.hdr.header[1].slv_id = SM8750_CMD_DB_SLV_VRM;
	db.hdr.header[1].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, vrms) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[1].cnt = 1u;
	set_name8(db.vrms[0].id, "ldof3");
	db.vrms[0].addr = 0x40100u;

	db.hdr.header[2].slv_id = SM8750_CMD_DB_SLV_BCM;
	db.hdr.header[2].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, bcms) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[2].data_offset = (uint16_t)(offsetof(struct synthetic_cmddb, aux) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[2].cnt = 3u;
	set_name8(db.bcms[0].id, "SH0");
	db.bcms[0].addr = 0x50000u; db.bcms[0].len = 8u; db.bcms[0].offset = 0u; db.aux[6] = 1u;
	set_name8(db.bcms[1].id, "ACV");
	db.bcms[1].addr = 0x50004u; db.bcms[1].len = 8u; db.bcms[1].offset = 8u; db.aux[14] = 2u;
	set_name8(db.bcms[2].id, "MM1");
	db.bcms[2].addr = 0x50008u; db.bcms[2].len = 8u; db.bcms[2].offset = 16u; db.aux[22] = 3u;

	struct sm8750_rpmh_cache cache;
	memset(&cache, 0, sizeof(cache));
	cache.soccp_parked = true;
	assert(sm8750_rpmh_seed_from_cmddb(&cache, &db, sizeof(db)));

	/* Active vote on non-keepalive BCM (ACV) must seed sleep_val = 0 so SLEEP TCS withdraws it. */
	assert(sm8750_rpmh_cache_update(&cache, SM8750_RPMH_STATE_ACTIVE, 0x50004u,
	    SM8750_BCM_TCS_CMD(1u, 1u, 0u, 8u)));
	assert(sm8750_rpmh_cache_update(&cache, SM8750_RPMH_STATE_ACTIVE, 0x50008u,
	    SM8750_BCM_TCS_CMD(1u, 1u, 0u, 1u)));

	struct sm8750_rpmh_flush_plan plan;
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	uint32_t data = 0u;
	bool resp = false;
	assert(plan_count_addr(plan.sleep, 0x50004u, &data, &resp) == 1u &&
	    (data & ~SM8750_BCM_COMMIT_BIT) == 0u && !resp);
	assert(plan_count_addr(plan.wake, 0x50004u, &data, &resp) == 1u &&
	    (data & ~SM8750_BCM_COMMIT_BIT) == SM8750_BCM_TCS_CMD(0u, 1u, 0u, 8u) && resp);
	assert(plan_count_addr(plan.sleep, 0x50008u, &data, &resp) == 1u &&
	    (data & ~SM8750_BCM_COMMIT_BIT) == 0u && !resp);

	/* Once MM1 is withdrawn to 0 in active state, neither SLEEP nor WAKE TCS emits it. */
	assert(sm8750_rpmh_cache_update(&cache, SM8750_RPMH_STATE_ACTIVE, 0x50008u, SM8750_BCM_COMMIT_BIT));
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	assert(plan_count_addr(plan.sleep, 0x50008u, NULL, NULL) == 0u);
	assert(plan_count_addr(plan.wake, 0x50008u, NULL, NULL) == 0u);

	/* Recorded TCS command decoding against cmd-db fragment. */
	const struct sm8750_rpmh_cmd recorded[] = {
		{ 0x30030u, 0x7u, 1u },
		{ 0x50004u, 0x40000000u, 0u },
		{ 0x40104u, 0x1u, 1u },
		{ 0x60000u, 0x123u, 0u },
	};
	const char *expected[] = {
		"cx.lvl(0x30030)=0x7",
		"ACV(0x50004)=0x40000000",
		"ldof3+0x4(0x40104)=0x1",
		"?(0x60000)=0x123",
	};
	char buf[64];
	for (size_t i = 0; i < 4; i++) {
		sm8750_rpmh_format_cmd(&cache, recorded[i].addr, recorded[i].data, buf, sizeof(buf));
		assert(strcmp(buf, expected[i]) == 0);
	}
}

struct captured_lines {
	char     lines[128][512];
	uint32_t count;
};

static void
capture_emitted_line(void *ctx, const char *line)
{
	struct captured_lines *cap = (struct captured_lines *)ctx;
	const size_t len = strlen(line);
	assert(len > 0u && len <= SM8750_PRINTF_LINE_MAX);
	assert(cap->count < 128u);
	assert(len < sizeof(cap->lines[cap->count]));
	memcpy(cap->lines[cap->count], line, len + 1u);
	cap->count++;
}

static uint32_t
count_csv_items(const char *payload)
{
	if (payload == NULL || *payload == '\0') {
		return 0u;
	}
	uint32_t n = 1u;
	for (const char *p = payload; *p != '\0'; p++) {
		if (p[0] == ',' && p[1] == ' ') {
			n++;
		}
	}
	return n;
}

static void
test_tcs_snap_dump_bounded_and_complete(bool emit_stdout)
{
	struct sm8750_rpmh_cache cache;
	struct sm8750_rpmh_suspend_snap snap;
	memset(&cache, 0, sizeof(cache));
	memset(&snap, 0, sizeof(snap));

	static const char *const arc_names[16] = {
		"cx.lvl", "mx.lvl", "lcx.lvl", "lmx.lvl", "mxc.lvl", "mmcx.lvl", "xo.lvl", "gmxc.lvl",
		"nsp2.lvl", "ARC00009", "ARC00010", "ARC00011", "ARC00012", "ARC00013", "ARC00014", "ARC00015",
	};
	for (uint32_t i = 0u; i < 16u; i++) {
		uint8_t id[8];
		set_name8(id, arc_names[i]);
		const uint32_t addr = 0x30000u + i * 4u;
		sm8750_rpmh_record_name(&cache, addr, SM8750_CMD_DB_SLV_ARC, id);
		snap.sleep_slots[i] = (struct sm8750_rpmh_tcs_slot_snap){
			3u, (uint8_t)i, addr, (i == 0u) ? 0x3u : (i == 1u) ? 0x4u : 0x0u
		};
		snap.wake_slots[i] = (struct sm8750_rpmh_tcs_slot_snap){ 5u, (uint8_t)i, addr, 0x6u };
	}
	for (uint32_t i = 0u; i < 16u; i++) {
		char name[9];
		snprintf(name, sizeof(name), i == 0u ? "BCM01234" : "BCM%05u", i);
		uint8_t id[8];
		set_name8(id, name);
		const uint32_t addr = 0x50000u + i * 4u;
		sm8750_rpmh_record_name(&cache, addr, SM8750_CMD_DB_SLV_BCM, id);
		const uint32_t sdata = (i == 0u) ? 0xffffffffu : (i == 1u) ? 0x20000001u :
		    (i % 2u == 0u) ? SM8750_BCM_COMMIT_BIT : 0x0u;
		snap.sleep_slots[16u + i] = (struct sm8750_rpmh_tcs_slot_snap){ 4u, (uint8_t)i, addr, sdata };
		snap.wake_slots[16u + i] = (struct sm8750_rpmh_tcs_slot_snap){ 6u, (uint8_t)i, addr, 0x66a65a99u };
	}
	snap.sleep_count = SM8750_RPMH_SLEEP_SLOTS_MAX;
	snap.wake_count = SM8750_RPMH_WAKE_TCS_CNT * SM8750_RPMH_MAX_NCPT;

	for (uint32_t i = 0u; i < SM8750_RPMH_MAX_CACHE; i++) {
		char name[9];
		snprintf(name, sizeof(name), i == 16u ? "vrm12345" : "VRM%05u", i);
		uint8_t id[8];
		set_name8(id, name);
		const uint32_t addr = 0x40000u + i * 0x10u;
		sm8750_rpmh_record_name(&cache, addr, SM8750_CMD_DB_SLV_VRM, id);
		snap.cache[i] = (struct sm8750_rpmh_cache_snap){
			addr + 0xcu,
			i < 16u ? UINT32_MAX : (0x12345678u + i),
			(i % 2u == 0u) ? UINT32_MAX : 0xffffffffu,
		};
	}
	snap.cache_count = SM8750_RPMH_MAX_CACHE;

	struct captured_lines cap;
	memset(&cap, 0, sizeof(cap));
	sm8750_rpmh_format_tcs_snap(&cache, &snap, 99u, capture_emitted_line, &cap);

	uint32_t sleep_items = 0u, wake_items = 0u, cache_items = 0u;
	uint32_t sleep_chunk = 0u, wake_chunk = 0u, cache_chunk = 0u;
	bool saw_max_vrm = false;
	for (uint32_t i = 0u; i < cap.count; i++) {
		const char *line = cap.lines[i];
		uint32_t total = 0u, chunk = 0u;
		int off = 0;
		if (sscanf(line, "sm8750-rpmh: suspend 99 sleep-tcs (%u.%u): %n", &total, &chunk, &off) == 2 && off > 0) {
			assert(total == 32u && chunk == sleep_chunk++);
			sleep_items += count_csv_items(line + off);
		} else if (sscanf(line, "sm8750-rpmh: suspend 99 wake-tcs (%u.%u): %n", &total, &chunk, &off) == 2 && off > 0) {
			assert(total == 32u && chunk == wake_chunk++);
			wake_items += count_csv_items(line + off);
		} else if (sscanf(line, "sm8750-rpmh: suspend 99 cache (%u.%u): %n", &total, &chunk, &off) == 2 && off > 0) {
			assert(total == 112u && chunk == cache_chunk++);
			cache_items += count_csv_items(line + off);
			if (strstr(line, "vrm12345+0xc(") != NULL) {
				saw_max_vrm = true;
			}
		} else {
			assert(false && "unexpected TCS snap line prefix");
		}
		if (emit_stdout) {
			puts(line);
		}
	}
	assert(sleep_items == 32u);
	assert(wake_items == 32u);
	assert(cache_items == 112u);
	assert(saw_max_vrm);

	static const char *const smem_items[15] = {
		"apss 1234/56789.012s", "adsp 5678/12345.678s*", "adsp_island 230/21.160s",
		"cdsp 11/2.345s", "soccp 22/3.456s", "modem 33/4.567s", "gpu 44/5.678s",
		"display 55/6.789s", "wpss 66/7.890s", "slpi 77/8.901s", "slpi_island 88/9.012s",
		"cdsp1 99/10.123s", "gpdsp0 100/11.234s", "gpdsp1 101/12.345s", "dcp 102/13.456s",
	};
	static const char *const absent_names[15] = {
		"apss", "adsp", "adsp_island", "cdsp", "soccp", "modem", "gpu", "display",
		"wpss", "slpi", "slpi_island", "cdsp1", "gpdsp0", "gpdsp1", "dcp",
	};
	memset(&cap, 0, sizeof(cap));
	sm8750_rpmh_emit_sleep_status(99u, "entry",
	    "aosd 0 entries 0.000 s, cxsd 0 entries 0.000 s, ddr  0 entries 0.000 s",
	    smem_items, 15u, "none", capture_emitted_line, &cap);
	sm8750_rpmh_emit_smem_absent(absent_names, 15u, true, capture_emitted_line, &cap);
	assert(cap.count >= 3u);
	uint32_t matched_smem = 0u;
	for (uint32_t i = 0u; i < 15u; i++) {
		for (uint32_t j = 0u; j < cap.count; j++) {
			if (strncmp(cap.lines[j], "sm8750-sleep: suspend 99 entry smem: ", 36) == 0 &&
			    strstr(cap.lines[j], smem_items[i]) != NULL) {
				matched_smem++;
				break;
			}
		}
	}
	assert(matched_smem == 15u);
	if (emit_stdout) {
		for (uint32_t j = 0u; j < cap.count; j++) {
			puts(cap.lines[j]);
		}
	}
}

struct disp_rsc_mock {
	uint32_t gcc_disp_ahb;
	uint32_t mdss_gdsc;
	uint32_t rscc_bcr;
	uint32_t non_gdsc_ahb;
	uint32_t rscc_ahb;
	uint32_t rsc_regs[0x1000u / 4u];
	uint32_t gcc_reads;
	uint32_t dispcc_reads;
	uint32_t rsc_reads;
};

static uint32_t
disp_mock_gcc_rd(void *ctx, uint32_t off)
{
	struct disp_rsc_mock *m = (struct disp_rsc_mock *)ctx;
	m->gcc_reads++;
	assert(off == SM8750_GCC_DISP_AHB_OFF);
	return m->gcc_disp_ahb;
}

static uint32_t
disp_mock_dispcc_rd(void *ctx, uint32_t off)
{
	struct disp_rsc_mock *m = (struct disp_rsc_mock *)ctx;
	m->dispcc_reads++;
	switch (off) {
	case SM8750_DISPCC_MDSS_GDSC_OFF:
		return m->mdss_gdsc;
	case SM8750_DISPCC_RSCC_BCR_OFF:
		return m->rscc_bcr;
	case SM8750_DISPCC_NON_GDSC_AHB_OFF:
		return m->non_gdsc_ahb;
	case SM8750_DISPCC_RSCC_AHB_OFF:
		return m->rscc_ahb;
	default:
		assert(false && "unexpected dispcc offset");
		return 0u;
	}
}

static uint32_t
disp_mock_rsc_rd(void *ctx, uint32_t off)
{
	struct disp_rsc_mock *m = (struct disp_rsc_mock *)ctx;
	m->rsc_reads++;
	assert((off & 3u) == 0u && off < SM8750_DISP_RSC_SIZE);
	return m->rsc_regs[off / 4u];
}

static void
test_disp_rsc_capture_and_format(bool emit_stdout)
{
	struct sm8750_rpmh_cache cache;
	memset(&cache, 0, sizeof(cache));
	uint8_t cx_id[8], mx_id[8], xo_id[8], mc0_id[8];
	set_name8(cx_id, "cx.lvl");
	set_name8(mx_id, "mx.lvl");
	set_name8(xo_id, "xo.lvl");
	set_name8(mc0_id, "MC0");
	sm8750_rpmh_record_name(&cache, 0x30000u, SM8750_CMD_DB_SLV_ARC, cx_id);
	sm8750_rpmh_record_name(&cache, 0x30004u, SM8750_CMD_DB_SLV_ARC, mx_id);
	sm8750_rpmh_record_name(&cache, 0x3000cu, SM8750_CMD_DB_SLV_ARC, xo_id);
	sm8750_rpmh_record_name(&cache, 0x50000u, SM8750_CMD_DB_SLV_BCM, mc0_id);

	struct sm8750_disp_rsc_snap snap;
	struct captured_lines cap;

	/* 1. Unmapped pointers. */
	sm8750_disp_rsc_capture(NULL, NULL, NULL, NULL, &snap);
	assert(!snap.mapped && !snap.powered);
	memset(&cap, 0, sizeof(cap));
	sm8750_disp_rsc_format_snap(&cache, &snap, 1u, capture_emitted_line, &cap);
	assert(cap.count == 1u);
	assert(strcmp(cap.lines[0], "sm8750-rpmh: suspend 1 disp-rsc: not mapped") == 0);

	/* 2. GCC DISP AHB gated -> never touches dispcc or disp_rsc. */
	struct disp_rsc_mock m;
	memset(&m, 0, sizeof(m));
	m.gcc_disp_ahb = 0x80000000u; /* CLK_OFF=1, HW_CTL=0 */
	sm8750_disp_rsc_capture(disp_mock_gcc_rd, disp_mock_dispcc_rd, disp_mock_rsc_rd, &m, &snap);
	assert(snap.mapped && !snap.powered);
	assert(m.gcc_reads == 1u && m.dispcc_reads == 0u && m.rsc_reads == 0u);
	memset(&cap, 0, sizeof(cap));
	sm8750_disp_rsc_format_snap(&cache, &snap, 2u, capture_emitted_line, &cap);
	assert(cap.count == 1u);
	assert(strstr(cap.lines[0], "disp-rsc: unpowered, not read") != NULL);

	/* 3. RSCC BCR asserted or RSCC AHB gated -> never touches disp_rsc. */
	memset(&m, 0, sizeof(m));
	m.gcc_disp_ahb = 0x00000000u; /* CLK_OFF=0 */
	m.rscc_bcr = 0x1u;
	m.rscc_ahb = 0x00000000u;
	sm8750_disp_rsc_capture(disp_mock_gcc_rd, disp_mock_dispcc_rd, disp_mock_rsc_rd, &m, &snap);
	assert(snap.mapped && !snap.powered);
	assert(m.dispcc_reads == 4u && m.rsc_reads == 0u);

	memset(&m, 0, sizeof(m));
	m.gcc_disp_ahb = 0x00000003u; /* CLK_ENABLE + HW_CTL */
	m.rscc_bcr = 0x0u;
	m.rscc_ahb = 0x80000001u; /* CLK_OFF=1, HW_CTL=0 */
	sm8750_disp_rsc_capture(disp_mock_gcc_rd, disp_mock_dispcc_rd, disp_mock_rsc_rd, &m, &snap);
	assert(snap.mapped && !snap.powered);
	assert(m.dispcc_reads == 4u && m.rsc_reads == 0u);

	/* 4. Powered v3.0 DISP RSC (tcs_offset=0x520, stride=0x150, SLEEP TCS0 + WAKE TCS1). */
	memset(&m, 0, sizeof(m));
	m.gcc_disp_ahb = 0x00000003u;
	m.mdss_gdsc = 0x80000000u;
	m.rscc_ahb = 0x00000003u;
	m.rsc_regs[0x00u / 4u] = 0x00030000u; /* v3.0 */
	m.rsc_regs[0x0Cu / 4u] = (8u << 27) | 2u; /* ncpt=8, num_tcs=2 */
	m.rsc_regs[(0x520u + 0x00u) / 4u] = 0x1u;
	m.rsc_regs[(0x520u + 0x04u) / 4u] = 0x0u;
	/* TCS0 */
	m.rsc_regs[(0x520u + 0x24u) / 4u] = 0x100u;
	m.rsc_regs[(0x520u + 0x28u) / 4u] = 0x1u;
	m.rsc_regs[(0x520u + 0x2Cu) / 4u] = 0x5u; /* slots 0 & 2 */
	m.rsc_regs[(0x520u + 0x38u) / 4u] = 0x30000u; /* cx.lvl */
	m.rsc_regs[(0x520u + 0x3Cu) / 4u] = 0x3u;
	m.rsc_regs[(0x520u + 2u * 24u + 0x38u) / 4u] = 0x50000u; /* MC0 */
	m.rsc_regs[(0x520u + 2u * 24u + 0x3Cu) / 4u] = 0x20000001u;
	/* TCS1 */
	const uint32_t t1 = 0x520u + 0x150u;
	m.rsc_regs[(t1 + 0x24u) / 4u] = 0x100u;
	m.rsc_regs[(t1 + 0x28u) / 4u] = 0x1u;
	m.rsc_regs[(t1 + 0x2Cu) / 4u] = 0x1u; /* slot 0 */
	m.rsc_regs[(t1 + 0x38u) / 4u] = 0x30004u; /* mx.lvl */
	m.rsc_regs[(t1 + 0x3Cu) / 4u] = 0x4u;

	sm8750_disp_rsc_capture(disp_mock_gcc_rd, disp_mock_dispcc_rd, disp_mock_rsc_rd, &m, &snap);
	assert(snap.powered && snap.ver_major == 3u && snap.ver_minor == 0u);
	assert(snap.tcs_count == 2u && snap.ncpt == 8u && snap.slot_count == 3u);
	memset(&cap, 0, sizeof(cap));
	sm8750_disp_rsc_format_snap(&cache, &snap, 3u, capture_emitted_line, &cap);
	assert(cap.count == 3u);
	assert(strstr(cap.lines[0], "disp-rsc drv: id=0x30000 ver=3.0") != NULL);
	assert(strstr(cap.lines[1], "disp-rsc-tcs (2.0): tcs0(c=0x100 s=0x1 e=0x5), tcs1(c=0x100 s=0x1 e=0x1)") != NULL);
	assert(strstr(cap.lines[2], "tcs0[0] cx.lvl(0x30000)=0x3") != NULL);
	assert(strstr(cap.lines[2], "tcs0[2] MC0(0x50000)=0x20000001") != NULL);
	assert(strstr(cap.lines[2], "tcs1[0] mx.lvl(0x30004)=0x4") != NULL);
	if (emit_stdout) {
		for (uint32_t j = 0u; j < cap.count; j++) {
			puts(cap.lines[j]);
		}
	}

	/* 5. Powered v2.7 DISP RSC (stride=20, addr=0x34, data=0x38). */
	memset(&m, 0, sizeof(m));
	m.gcc_disp_ahb = 0x0u;
	m.rscc_ahb = 0x0u;
	m.rsc_regs[0x00u / 4u] = 0x00020700u; /* v2.7 */
	m.rsc_regs[0x0Cu / 4u] = (4u << 27) | 1u;
	m.rsc_regs[(0x520u + 0x14u) / 4u] = 0x0u;
	m.rsc_regs[(0x520u + 0x18u) / 4u] = 0x1u;
	m.rsc_regs[(0x520u + 0x1Cu) / 4u] = 0x4u; /* slot 2 */
	m.rsc_regs[(0x520u + 2u * 20u + 0x34u) / 4u] = 0x3000cu; /* xo.lvl */
	m.rsc_regs[(0x520u + 2u * 20u + 0x38u) / 4u] = 0x3u;
	sm8750_disp_rsc_capture(disp_mock_gcc_rd, disp_mock_dispcc_rd, disp_mock_rsc_rd, &m, &snap);
	assert(snap.powered && snap.ver_major == 2u && snap.ver_minor == 7u);
	assert(snap.slot_count == 1u);
	memset(&cap, 0, sizeof(cap));
	sm8750_disp_rsc_format_snap(&cache, &snap, 4u, capture_emitted_line, &cap);
	assert(strstr(cap.lines[0], "ver=2.7") != NULL);
	assert(strstr(cap.lines[2], "tcs0[2] xo.lvl(0x3000c)=0x3") != NULL);
}

static void
test_mmcx_sleep_preserved(void)
{
	struct {
		struct sm8750_cmddb_header hdr;
		struct sm8750_cmddb_entry arcs[3];
		uint8_t aux[3 * 8];
	} __attribute__((packed)) db;
	memset(&db, 0, sizeof(db));
	db.hdr.version = 1u;
	db.hdr.magic[0] = 0xdbu;
	db.hdr.magic[1] = 0x30u;
	db.hdr.magic[2] = 0x03u;
	db.hdr.magic[3] = 0x0cu;
	db.hdr.header[0].slv_id = SM8750_CMD_DB_SLV_ARC;
	db.hdr.header[0].header_offset = (uint16_t)((const uint8_t *)db.arcs - (const uint8_t *)&db.hdr - sizeof(db.hdr));
	db.hdr.header[0].data_offset = (uint16_t)(db.aux - (const uint8_t *)&db.hdr - sizeof(db.hdr));
	db.hdr.header[0].cnt = 3u;

	const char *names[3] = { "cx.lvl", "mx.lvl", "mmcx.lvl" };
	const uint32_t addrs[3] = { 0x30000u, 0x30010u, 0x30080u };
	for (uint32_t i = 0u; i < 3u; i++) {
		set_name8(db.arcs[i].id, names[i]);
		db.arcs[i].addr = addrs[i];
		db.arcs[i].len = 8u;
		db.arcs[i].offset = (uint16_t)(i * 8u);
	}

	struct sm8750_rpmh_cache cache;
	memset(&cache, 0, sizeof(cache));
	assert(sm8750_rpmh_seed_from_cmddb(&cache, &db, sizeof(db)));
	assert(cache.mmcx_addr == 0x30080u);

	/* Simulate UEFI having seeded a sleep vote on mmcx.lvl too. */
	sm8750_rpmh_seed_tcs_slot(&cache, SM8750_RPMH_STATE_SLEEP, 0x30080u, 0u);

	/* Preserve mmcx.lvl across sleep (never emit in SLEEP TCS). */
	sm8750_rpmh_preserve_mmcx_sleep(&cache);
	struct sm8750_rpmh_flush_plan plan;
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	bool saw_cx = false, saw_mx = false, saw_mmcx = false;
	for (uint32_t t = 0u; t < SM8750_RPMH_SLEEP_TCS_CNT; t++) {
		for (uint32_t i = 0u; i < plan.sleep[t].count; i++) {
			const uint32_t a = plan.sleep[t].cmds[i].addr;
			if (a == 0x30000u) saw_cx = true;
			if (a == 0x30010u) saw_mx = true;
			if (a == 0x30080u) saw_mmcx = true;
		}
	}
	assert(saw_cx && saw_mx && !saw_mmcx);

	/* Active transaction touching mmcx.lvl keeps sleep preserve intact. */
	assert(sm8750_rpmh_cache_update(&cache, SM8750_RPMH_STATE_ACTIVE, 0x30080u, 5u));
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	for (uint32_t t = 0u; t < SM8750_RPMH_SLEEP_TCS_CNT; t++) {
		for (uint32_t i = 0u; i < plan.sleep[t].count; i++) {
			assert(plan.sleep[t].cmds[i].addr != 0x30080u);
		}
	}
}

static void
ddr_write_entry(uint32_t *base32, uint32_t idx, uint32_t name, uint32_t count, uint64_t dur)
{
	const uint32_t off = (SM8750_DDR_STATS_OFF + 8u + idx * 16u) / 4u;
	base32[off + 0u] = name;
	base32[off + 1u] = count;
	base32[off + 2u] = (uint32_t)(dur & 0xffffffffu);
	base32[off + 3u] = (uint32_t)(dur >> 32);
}

static void
test_ddr_stats_capture_and_delta(void)
{
	uint32_t mem[0x1000u / 4u];
	memset(mem, 0, sizeof(mem));

	struct sm8750_ddr_stats_snap s0, s1;
	struct captured_lines cap;

	/* 1. NULL or bad magic -> invalid + unavailable message <= SM8750_PRINTF_LINE_MAX. */
	sm8750_ddr_stats_capture(NULL, &s0);
	assert(!s0.valid);
	mem[SM8750_DDR_STATS_OFF / 4u] = 0x12345678u;
	sm8750_ddr_stats_capture(mem, &s0);
	assert(!s0.valid && s0.magic == 0x12345678u);
	memset(&cap, 0, sizeof(cap));
	sm8750_ddr_stats_format_delta(&s0, &s0, 1u, capture_emitted_line, &cap);
	assert(cap.count == 1u && strstr(cap.lines[0], "sm8750-rpmh: suspend 1 delta ddr-stats: unavailable") != NULL);

	/* 2. num_modes > MAX -> invalid. */
	mem[SM8750_DDR_STATS_OFF / 4u] = SM8750_DDR_STATS_MAGIC;
	mem[(SM8750_DDR_STATS_OFF + 4u) / 4u] = SM8750_DDR_STATS_MAX_MODES + 1u;
	sm8750_ddr_stats_capture(mem, &s0);
	assert(!s0.valid);

	/* 3. Valid LPM + Freq entries and delta formatting. */
	mem[(SM8750_DDR_STATS_OFF + 4u) / 4u] = 4u;
	ddr_write_entry(mem, 0u, 0x00d0u, 10u, 1000ULL);              /* LPM 0xd0 */
	ddr_write_entry(mem, 1u, 0x00d4u, 2u, 0ULL);                  /* LPM 0xd4 */
	ddr_write_entry(mem, 2u, (1555u << 16) | (1u << 8) | 5u, 7u, 0ULL); /* 1555 MHz, unchanged */
	ddr_write_entry(mem, 3u, (2092u << 16) | (1u << 8) | 7u, 3u, 0ULL); /* 2092 MHz, will increment */
	sm8750_ddr_stats_capture(mem, &s0);
	assert(s0.valid && s0.count == 4u);

	ddr_write_entry(mem, 0u, 0x00d0u, 15u, 1500ULL);
	ddr_write_entry(mem, 1u, 0x00d4u, 2u, 0ULL);
	ddr_write_entry(mem, 3u, (2092u << 16) | (1u << 8) | 7u, 8u, 0ULL);
	sm8750_ddr_stats_capture(mem, &s1);
	assert(s1.valid && s1.count == 4u);

	memset(&cap, 0, sizeof(cap));
	sm8750_ddr_stats_format_delta(&s0, &s1, 2u, capture_emitted_line, &cap);
	assert(cap.count >= 1u);
	assert(strncmp(cap.lines[0], "sm8750-rpmh: suspend 2 delta ddr-stats:", 38) == 0);
	assert(strstr(cap.lines[0], "lpm0xd0:+5/+500t") != NULL);
	assert(strstr(cap.lines[0], "lpm0xd4:+0") != NULL);
	assert(strstr(cap.lines[0], "2092MHz:+5") != NULL);
	assert(strstr(cap.lines[0], "1555MHz") == NULL);
}

/*
 * The boot chain's bus votes left in DRV-2 (the model is the ACTIVE TCS RAM a boot leaves: CMD_ENABLE clear,
 * the same address twice in one transfer, the later word in force) and the HLOS BCMs nobody votes.
 */
static void
test_boot_bus_votes_taken_into_sleep_set(void)
{
	struct synthetic_cmddb db;
	memset(&db, 0, sizeof(db));
	db.hdr.version = 1u;
	db.hdr.magic[0] = 0xdbu;
	db.hdr.magic[1] = 0x30u;
	db.hdr.magic[2] = 0x03u;
	db.hdr.magic[3] = 0x0cu;

	db.hdr.header[0].slv_id = SM8750_CMD_DB_SLV_ARC;
	db.hdr.header[0].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, arcs) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[0].cnt = 1u;
	set_name8(db.arcs[0].id, "cx.lvl");
	db.arcs[0].addr = 0x30000u;

	const char *bcm_names[] = { "MC0", "SH0", "SN0", "SN2", "SN4", "MM0", "MM1", "CN0", "CE0", "IP0" };
	const uint32_t bcm_addrs[] = { 0x50000u, 0x50004u, 0x50010u, 0x50018u, 0x50020u, 0x50028u, 0x5002Cu, 0x50030u,
		0x50034u, 0x50038u };
	const uint8_t bcm_vcds[] = { 0u, 1u, 2u, 2u, 3u, 4u, 4u, 5u, 6u, 7u };
	db.hdr.header[1].slv_id = SM8750_CMD_DB_SLV_BCM;
	db.hdr.header[1].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, bcms) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[1].data_offset = (uint16_t)(offsetof(struct synthetic_cmddb, aux) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[1].cnt = 10u;
	for (uint32_t i = 0; i < 10u; i++) {
		set_name8(db.bcms[i].id, bcm_names[i]);
		db.bcms[i].addr = bcm_addrs[i];
		db.bcms[i].len = 8u;
		db.bcms[i].offset = (uint16_t)(i * 8u);
		db.aux[i * 8u + 6u] = bcm_vcds[i];
	}

	struct sm8750_rpmh_cache cache;
	memset(&cache, 0, sizeof(cache));
	assert(sm8750_rpmh_seed_from_cmddb(&cache, &db, sizeof(db)));

	/* ACTIVE TCS 0 as a boot leaves it, read in command order. */
	const struct { uint32_t addr, data; } amc[] = {
		{ 0x50004u, 0x60004001u },  /* SH0: keepalive, not taken */
		{ 0x50018u, 0x213c44f0u },  /* SN2: replaced below */
		{ 0x50010u, 0x60004001u },  /* SN0: keepalive */
		{ 0x50018u, 0x20004001u },  /* SN2: the word in force */
		{ 0x50028u, 0x628e109fu },  /* MM0: the boot display's bandwidth */
		{ 0x5002Cu, 0x0u },         /* MM1: nothing */
		{ 0x50038u, 0x60000010u },  /* IP0: a BCM outside the HLOS list still standing */
		{ 0x30000u, 0x3u },         /* cx.lvl: an ARC, not a bus vote */
		{ 0x0u, 0x0u },
	};
	uint32_t taken = 0u;
	for (size_t i = 0; i < sizeof(amc) / sizeof(amc[0]); i++) {
		taken += sm8750_rpmh_seed_boot_word(&cache, amc[i].addr, amc[i].data) ? 1u : 0u;
	}
	assert(taken == 5u);
	/* The boot chain's SLEEP set is not carried over for a BCM or an SM8750 ARC. */
	sm8750_rpmh_seed_tcs_slot(&cache, SM8750_RPMH_STATE_SLEEP, 0x50028u, 0x60001000u);
	sm8750_rpmh_seed_tcs_slot(&cache, SM8750_RPMH_STATE_SLEEP, 0x30000u, 0x2u);

	/* With the SoCCP in D3 (before it, test_soccp_path_vote_and_gate). */
	assert(sm8750_rpmh_soccp_gate(&cache, 0x8u));
	struct sm8750_rpmh_flush_plan plan;
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	uint32_t data = 0u;
	bool resp = false;
	/* MM0, SN2, IP0: 0 asleep, the boot word again at the wake. */
	assert(plan_count_addr(plan.sleep, 0x50028u, &data, &resp) == 1u && (data & ~SM8750_BCM_COMMIT_BIT) == 0u && !resp);
	assert(plan_count_addr(plan.wake, 0x50028u, &data, &resp) == 1u &&
	    (data & ~SM8750_BCM_COMMIT_BIT) == (0x628e109fu & ~SM8750_BCM_COMMIT_BIT) && resp);
	assert(plan_count_addr(plan.sleep, 0x50018u, &data, NULL) == 1u && (data & ~SM8750_BCM_COMMIT_BIT) == 0u);
	assert(plan_count_addr(plan.wake, 0x50018u, &data, NULL) == 1u && (data & ~SM8750_BCM_COMMIT_BIT) == 0x20004001u);
	assert(plan_count_addr(plan.sleep, 0x50038u, &data, NULL) == 1u && (data & ~SM8750_BCM_COMMIT_BIT) == 0u);
	assert(plan_count_addr(plan.wake, 0x50038u, &data, NULL) == 1u && (data & ~SM8750_BCM_COMMIT_BIT) == 0x20000010u);
	/* MM1 and SN4 (HLOS, no vote) and CE0: 0 asleep, nothing at the wake; MM1's boot word was 0: no command at all. */
	assert(plan_count_addr(plan.sleep, 0x5002Cu, NULL, NULL) == 0u);
	assert(plan_count_addr(plan.sleep, 0x50020u, &data, NULL) == 1u && (data & ~SM8750_BCM_COMMIT_BIT) == 0u);
	assert(plan_count_addr(plan.wake, 0x50020u, NULL, NULL) == 0u);
	assert(plan_count_addr(plan.sleep, 0x50034u, &data, NULL) == 1u && (data & ~SM8750_BCM_COMMIT_BIT) == 0u);
	assert(plan_count_addr(plan.wake, 0x50034u, NULL, NULL) == 0u);
	/* MM0 and MM1 share a clock domain: the commit bit goes on the last command of it, MM0 asleep. */
	assert(plan_count_addr(plan.sleep, 0x50028u, &data, NULL) == 1u && (data & SM8750_BCM_COMMIT_BIT) != 0u);
	/* Keepalives as before; cx.lvl asleep 0 (its boot SLEEP word dropped), no wake word. */
	assert(plan_count_addr(plan.wake, 0x50004u, &data, NULL) == 1u && (data & 0x3FFFu) == 1u);
	assert(plan_count_addr(plan.sleep, 0x30000u, &data, NULL) == 1u && data == 0u);
	assert(plan_count_addr(plan.wake, 0x30000u, NULL, NULL) == 0u);

	/* A driver's vote replaces the boot word as the awake value; the SLEEP value stays 0. */
	assert(sm8750_rpmh_cache_update(&cache, SM8750_RPMH_STATE_ACTIVE, 0x50020u, SM8750_BCM_TCS_CMD(1u, 1u, 0u, 9u)));
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	assert(plan_count_addr(plan.wake, 0x50020u, &data, NULL) == 1u &&
	    (data & ~SM8750_BCM_COMMIT_BIT) == SM8750_BCM_TCS_CMD(0u, 1u, 0u, 9u));
	assert(plan_count_addr(plan.sleep, 0x50020u, &data, NULL) == 1u && (data & ~SM8750_BCM_COMMIT_BIT) == 0u);

	struct captured_lines cap;
	memset(&cap, 0, sizeof(cap));
	sm8750_rpmh_emit_boot_votes(&cache, capture_emitted_line, &cap);
	assert(cap.count == 3u);   /* the third, the SoCCP's path vote: test_soccp_path_vote_and_gate */
	assert(strcmp(cap.lines[0], "sm8750-rpmh: boot bus votes in DRV-2 (4, standing asleep until the SoCCP is in D3, then 0 "
	    "asleep and back at the wake): "
	    "SN2(0x50018)=0x20004001, MM0(0x50028)=0x228e109f, MM1(0x5002c)=0x0, IP0(0x50038)=0x20000010") == 0);
	assert(strcmp(cap.lines[1], "sm8750-rpmh: HLOS BCMs with no vote yet (1, 0 asleep and after the wake): CE0(0x50034)") == 0);
}

/* A cmd-db BCM entry with its aux data (struct bcm_db: le32 unit, le16 width, u8 vcd). */
static void
set_bcm(struct synthetic_cmddb *db, uint32_t i, const char *name, uint32_t addr, uint32_t unit, uint16_t width, uint8_t vcd)
{
	set_name8(db->bcms[i].id, name);
	db->bcms[i].addr = addr;
	db->bcms[i].len = 8u;
	db->bcms[i].offset = (uint16_t)(i * 8u);
	uint8_t *aux = &db->aux[i * 8u];
	aux[0] = (uint8_t)unit;
	aux[1] = (uint8_t)(unit >> 8);
	aux[2] = (uint8_t)(unit >> 16);
	aux[3] = (uint8_t)(unit >> 24);
	aux[4] = (uint8_t)width;
	aux[5] = (uint8_t)(width >> 8);
	aux[6] = vcd;
}

static uint32_t
sleep_word(const struct sm8750_rpmh_flush_plan *plan, uint32_t addr)
{
	uint32_t data = UINT32_MAX;
	return plan_count_addr(plan->sleep, addr, &data, NULL) == 1u ? data & ~SM8750_BCM_COMMIT_BIT : UINT32_MAX;
}

static uint32_t
wake_word(const struct sm8750_rpmh_flush_plan *plan, uint32_t addr)
{
	uint32_t data = UINT32_MAX;
	return plan_count_addr(plan->wake, addr, &data, NULL) == 1u ? data & ~SM8750_BCM_COMMIT_BIT : UINT32_MAX;
}

/*
 * The SoCCP's path vote from this board's cmd-db aux data (the AOP's cmd-db as Linux's debugfs dumps it on erhai:
 * MC0 unit 4800000 width 16, SH0/SH1 4800000/64, SN0/SN2/SN3 530000/16, ACV 1/0) and the gate on it and on the boot
 * chain's words, with DRV-2's boot words as the tablet leaves them (SH1 0x20000001, SN2 0x20004001, MM0 0x22e6109f, ACV 0).
 */
static void
test_soccp_path_vote_and_gate(void)
{
	struct synthetic_cmddb db;
	memset(&db, 0, sizeof(db));
	db.hdr.version = 1u;
	db.hdr.magic[0] = 0xdbu;
	db.hdr.magic[1] = 0x30u;
	db.hdr.magic[2] = 0x03u;
	db.hdr.magic[3] = 0x0cu;
	db.hdr.header[0].slv_id = SM8750_CMD_DB_SLV_BCM;
	db.hdr.header[0].header_offset = (uint16_t)(offsetof(struct synthetic_cmddb, bcms) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[0].data_offset = (uint16_t)(offsetof(struct synthetic_cmddb, aux) - sizeof(struct sm8750_cmddb_header));
	db.hdr.header[0].cnt = 8u;
	set_bcm(&db, 0u, "MC0", 0x50000u, 4800000u, 16u, 0u);
	set_bcm(&db, 1u, "SH0", 0x50004u, 4800000u, 64u, 1u);
	set_bcm(&db, 2u, "SH1", 0x50008u, 4800000u, 64u, 1u);
	set_bcm(&db, 3u, "SN0", 0x50010u, 530000u, 16u, 3u);
	set_bcm(&db, 4u, "SN2", 0x50018u, 530000u, 16u, 3u);
	set_bcm(&db, 5u, "SN3", 0x5001Cu, 530000u, 16u, 3u);
	set_bcm(&db, 6u, "MM0", 0x50028u, 4800000u, 32u, 4u);
	set_bcm(&db, 7u, "ACV", 0x50068u, 1u, 0u, 13u);

	struct sm8750_rpmh_cache cache;
	memset(&cache, 0, sizeof(cache));
	assert(sm8750_rpmh_seed_from_cmddb(&cache, &db, sizeof(db)));
	assert(sm8750_rpmh_seed_boot_word(&cache, 0x50008u, 0x20000001u));
	assert(sm8750_rpmh_seed_boot_word(&cache, 0x50018u, 0x20004001u));
	assert(sm8750_rpmh_seed_boot_word(&cache, 0x50028u, 0x22e6109fu));
	assert(sm8750_rpmh_seed_boot_word(&cache, 0x50068u, 0x0u));

	/* Linux bcm-voter at 1200 kB/s: SN3 and SN0 x = y = 1200 x 16 / 16 x 1000 / 530000 = 2; SH0 and MC0 below one unit,
	 * so 1; SH1 and ACV their enable bit; SN2 and MM0 are off the path. */
	assert(sm8750_soccp_path_vote((const uint8_t *)"SN3\0\0\0\0", 530000u, 16u) == SM8750_BCM_TCS_CMD(0u, 1u, 2u, 2u));
	const struct { uint32_t addr, vote; } path[] = {
		{ 0x50000u, SM8750_BCM_TCS_CMD(0u, 1u, 1u, 1u) }, { 0x50004u, SM8750_BCM_TCS_CMD(0u, 1u, 1u, 1u) },
		{ 0x50008u, SM8750_BCM_TCS_CMD(0u, 1u, 0u, 1u) }, { 0x50010u, SM8750_BCM_TCS_CMD(0u, 1u, 2u, 2u) },
		{ 0x50018u, 0u }, { 0x5001Cu, SM8750_BCM_TCS_CMD(0u, 1u, 2u, 2u) }, { 0x50028u, 0u },
		{ 0x50068u, SM8750_BCM_TCS_CMD(0u, 1u, 0u, 1u) },
	};
	for (size_t i = 0; i < sizeof(path) / sizeof(path[0]); i++) {
		const struct sm8750_rpmh_cache_entry *e = NULL;
		for (uint32_t k = 0; k < cache.count; k++) {
			e = cache.entries[k].addr == path[i].addr ? &cache.entries[k] : e;
		}
		assert(e != NULL && e->soccp_vote == path[i].vote);
	}

	/* Not parked (from the boot on): the boot words stand, the path holds at least the SoCCP's vote, nothing else changes. */
	struct sm8750_rpmh_flush_plan plan;
	assert(!cache.soccp_parked);
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	assert(sleep_word(&plan, 0x50018u) == UINT32_MAX && wake_word(&plan, 0x50018u) == UINT32_MAX);  /* SN2 stands */
	assert(sleep_word(&plan, 0x50028u) == UINT32_MAX && wake_word(&plan, 0x50028u) == UINT32_MAX);  /* MM0 stands */
	assert(sleep_word(&plan, 0x50008u) == UINT32_MAX && wake_word(&plan, 0x50008u) == UINT32_MAX);  /* SH1: its word is the vote */
	assert(sleep_word(&plan, 0x50010u) == 0x20008002u && wake_word(&plan, 0x50010u) == 0x20004001u); /* SN0 */
	assert(sleep_word(&plan, 0x5001Cu) == 0x20008002u && wake_word(&plan, 0x5001Cu) == UINT32_MAX);  /* SN3 */
	assert(sleep_word(&plan, 0x50000u) == UINT32_MAX && sleep_word(&plan, 0x50004u) == UINT32_MAX);  /* MC0, SH0 at 1 */
	assert(sleep_word(&plan, 0x50068u) == 0x20000001u && wake_word(&plan, 0x50068u) == 0x0u);        /* ACV */

	/* D0, D1, a register not read: no change. D3: the sets are written again without either. */
	cache.dirty = false;
	assert(!sm8750_rpmh_soccp_gate(&cache, 0x2u) && !sm8750_rpmh_soccp_gate(&cache, 0x4u) &&
	    !sm8750_rpmh_soccp_gate(&cache, UINT32_MAX) && !cache.dirty);
	assert(strcmp(sm8750_soccp_dstate_name(0x2u), "D0") == 0 && strcmp(sm8750_soccp_dstate_name(0x4u), "D1") == 0 &&
	    strcmp(sm8750_soccp_dstate_name(0x8u), "D3") == 0 && strcmp(sm8750_soccp_dstate_name(UINT32_MAX), "not read") == 0);
	assert(sm8750_rpmh_soccp_gate(&cache, 0x8u) && cache.soccp_parked && cache.dirty);
	assert(!sm8750_rpmh_soccp_gate(&cache, 0x8u));
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	assert(sleep_word(&plan, 0x50018u) == 0u && wake_word(&plan, 0x50018u) == 0x20004001u);
	assert(sleep_word(&plan, 0x50028u) == 0u && wake_word(&plan, 0x50028u) == 0x22e6109fu);
	assert(sleep_word(&plan, 0x50008u) == 0u && wake_word(&plan, 0x50008u) == 0x20000001u);
	assert(sleep_word(&plan, 0x50010u) == 0u && wake_word(&plan, 0x50010u) == 0x20004001u);
	assert(sleep_word(&plan, 0x5001Cu) == 0u && wake_word(&plan, 0x5001Cu) == UINT32_MAX);
	assert(sleep_word(&plan, 0x50000u) == 0u && sleep_word(&plan, 0x50004u) == 0u);
	assert(sleep_word(&plan, 0x50068u) == UINT32_MAX && wake_word(&plan, 0x50068u) == UINT32_MAX);  /* ACV: 0 both */

	/* Once parked, the gate stays open: after a CX collapse the register reads 0x1 (seen on the tablet), and no later
	 * reading brings back the early image the votes were held for (Linux drops its boot vote once). */
	cache.dirty = false;
	assert(!sm8750_rpmh_soccp_gate(&cache, 0x1u) && !sm8750_rpmh_soccp_gate(&cache, 0x2u) &&
	    !sm8750_rpmh_soccp_gate(&cache, 0x4u) && !sm8750_rpmh_soccp_gate(&cache, UINT32_MAX));
	assert(cache.soccp_parked && !cache.dirty);
	assert(strcmp(sm8750_soccp_dstate_name(0x1u), "unknown") == 0);
	assert(sm8750_rpmh_plan_flush(&cache, 16u, &plan) == KERN_SUCCESS);
	assert(sleep_word(&plan, 0x50018u) == 0u && sleep_word(&plan, 0x5001Cu) == 0u);

	struct captured_lines cap;
	memset(&cap, 0, sizeof(cap));
	sm8750_rpmh_emit_boot_votes(&cache, capture_emitted_line, &cap);
	assert(cap.count == 3u);
	assert(strcmp(cap.lines[2], "sm8750-rpmh: SoCCP path vote, 1200 kB/s (6, held asleep until it is in D3): "
	    "MC0(0x50000)=0x20004001, SH0(0x50004)=0x20004001, SH1(0x50008)=0x20000001, "
	    "SN0(0x50010)=0x20008002, SN3(0x5001c)=0x20008002, ACV(0x50068)=0x20000001") == 0);

	/* Proxies beside the HLOS's own word: the highest goes out, a later own word leaves them standing, each ends alone. */
	struct sm8750_rpmh_cache arcs;
	memset(&arcs, 0, sizeof(arcs));
	const uint32_t mx = 0x30010u;
	assert(sm8750_rpmh_own_vote(&arcs, mx) == 0u && sm8750_rpmh_raised(&arcs, mx, 0u) == 0u);
	struct sm8750_rpmh_proxy *start = sm8750_rpmh_proxy_slot(&arcs, 1u, mx);
	*start = (struct sm8750_rpmh_proxy){ 1u, mx, 9u };
	struct sm8750_rpmh_proxy *link = sm8750_rpmh_proxy_slot(&arcs, 2u, mx);
	assert(link != NULL && link != start);
	*link = (struct sm8750_rpmh_proxy){ 2u, mx, 7u };
	assert(sm8750_rpmh_proxy_slot(&arcs, 1u, mx) == start && sm8750_rpmh_proxy_slot(&arcs, 2u, mx) == link);
	assert(sm8750_rpmh_cache_update(&arcs, SM8750_RPMH_STATE_ACTIVE, mx, 2u));   /* the GPU's vote */
	assert(sm8750_rpmh_raised(&arcs, mx, 2u) == 9u && sm8750_rpmh_raised(&arcs, mx, 10u) == 10u);
	assert(sm8750_rpmh_raised(&arcs, 0x30000u, 2u) == 2u && sm8750_rpmh_own_vote(&arcs, mx) == 2u);
	start->level = 0u;
	assert(sm8750_rpmh_raised(&arcs, mx, 2u) == 7u);
	link->level = 0u;
	assert(sm8750_rpmh_raised(&arcs, mx, sm8750_rpmh_own_vote(&arcs, mx)) == 2u);
	for (uint32_t i = 0; i < SM8750_RPMH_MAX_PROXIES; i++) {
		*sm8750_rpmh_proxy_slot(&arcs, i, mx) = (struct sm8750_rpmh_proxy){ i, mx, 1u };
	}
	assert(sm8750_rpmh_proxy_slot(&arcs, 99u, mx) == NULL);
}

int
main(int argc, char **argv)
{
	/* Linux drivers/soc/qcom/rpmh-rsc.c: DRV_NCPT_SHIFT = 27. */
	uint32_t cfg = (16u << 27) | (3u << 20);
	assert(((cfg >> SM8750_RSC_NCPT_SHIFT) & SM8750_RSC_NCPT_MASK) == 16u);
	const bool emit_stdout = (argc > 1 && strcmp(argv[1], "--emit-snap") == 0);
	test_cmddb_arc_keepalive_and_handover();
	test_vcd_no_split_across_tcs();
	test_amc_ignores_stale_cmd_status_and_orders_cleanup();
	test_amc_skips_pending_irq_and_preserves_other_irq_bits();
	test_amc_timeout_marks_stuck_and_preserves_inflight_state();
	test_non_keepalive_bcm_sleep_and_tcs_decode();
	test_boot_bus_votes_taken_into_sleep_set();
	test_soccp_path_vote_and_gate();
	test_tcs_snap_dump_bounded_and_complete(emit_stdout);
	test_disp_rsc_capture_and_format(emit_stdout);
	test_mmcx_sleep_preserved();
	test_ddr_stats_capture_and_delta();
	if (!emit_stdout) {
		puts("test_rpmh_cache: OK");
	}
	return 0;
}
