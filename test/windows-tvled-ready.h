/* SPDX-License-Identifier: GPL-2.0-or-later
 * V7.1 readiness stabilization. Pure C, no Windows/GPU/IPC calls.
 * This is a one-shot pre-READY observation gate, never a Present or HDMI grant.
 */
#ifndef MP_TVLED_READY_H
#define MP_TVLED_READY_H
#include <stdbool.h>
#include <stdint.h>

enum tvled_ready_result {TVLED_READY_WAIT,TVLED_READY_ACCEPT,TVLED_READY_REJECT};
enum tvled_ready_reason {
    TVLED_READY_REASON_NONE, TVLED_READY_REASON_NOT_APPROVED,
    TVLED_READY_REASON_LEASE, TVLED_READY_REASON_STOPPED,
    TVLED_READY_REASON_IDENTITY, TVLED_READY_REASON_GEOMETRY,
    TVLED_READY_REASON_COMPETING, TVLED_READY_REASON_OVERLAYS, TVLED_READY_REASON_CLOCK,
    TVLED_READY_REASON_TIMEOUT, TVLED_READY_REASON_TERMINAL,
};
enum tvled_ready_blocker {
    TVLED_READY_BLOCK_LEASE=1u<<0, TVLED_READY_BLOCK_STOPPED=1u<<1,
    TVLED_READY_BLOCK_IDENTITY=1u<<2, TVLED_READY_BLOCK_GEOMETRY=1u<<3,
    TVLED_READY_BLOCK_COMPETING=1u<<4,
    TVLED_READY_BLOCK_FOREGROUND=1u<<5, TVLED_READY_BLOCK_OVERLAYS=1u<<6,
    TVLED_READY_BLOCK_CURSOR=1u<<7, TVLED_READY_BLOCK_READBACK=1u<<8,
    TVLED_READY_BLOCK_CARRIER=1u<<9,
};
enum {
    TVLED_READY_LIMIT_MS=800, TVLED_READY_STABLE_MS=100,
    // A stalled or delayed read cannot be counted as uninterrupted stability.
    TVLED_READY_MAX_GAP_MS=150,
};
struct tvled_ready_sample {
    // Ongoing means the owner has not stopped: no queued STOP, lease revoked,
    // expired or stale authentication. Readbacks are fresh actual facts, not
    // cached requests. Unknown identity or FSE/geometry must be false.
    bool lease_current, ongoing, identity_timing_ok, fse_geometry_ok;
    bool foreground, no_overlays, cursor_clear, read_complete;
    bool prepared_nv0_sdr0, competing;
};
struct tvled_ready_gate {
    uint64_t deadline, stable_since, last_sample;
    unsigned stable_reads;
    uint32_t last_mask, ever_mask;
    enum tvled_ready_reason reason;
    bool begun, sampled, terminal;
};
static inline uint32_t tvled_ready_mask(const struct tvled_ready_sample *s){
    return (!s->lease_current?TVLED_READY_BLOCK_LEASE:0u)|
        (!s->ongoing?TVLED_READY_BLOCK_STOPPED:0u)|
        (!s->identity_timing_ok?TVLED_READY_BLOCK_IDENTITY:0u)|
        (!s->fse_geometry_ok?TVLED_READY_BLOCK_GEOMETRY:0u)|
        (s->competing?TVLED_READY_BLOCK_COMPETING:0u)|
        (!s->foreground?TVLED_READY_BLOCK_FOREGROUND:0u)|
        (!s->no_overlays?TVLED_READY_BLOCK_OVERLAYS:0u)|
        (!s->cursor_clear?TVLED_READY_BLOCK_CURSOR:0u)|
        (!s->read_complete?TVLED_READY_BLOCK_READBACK:0u)|
        (!s->prepared_nv0_sdr0?TVLED_READY_BLOCK_CARRIER:0u);
}
static inline enum tvled_ready_result tvled_ready_fail(struct tvled_ready_gate *g,
    enum tvled_ready_reason why){
    g->terminal=true;g->reason=why;g->stable_reads=0;
    return TVLED_READY_REJECT;
}
// Gate storage is initialized to zero and belongs to just one preparation.
// The captured deadline can only be shortened by the owner via sample facts.
static inline bool tvled_ready_begin(struct tvled_ready_gate *g,uint64_t now_ms,
    uint64_t render_deadline_ms,bool user_approved){
    if(!g)return false;
    if(g->begun||g->terminal){
        tvled_ready_fail(g,TVLED_READY_REASON_TERMINAL);return false;
    }
    g->begun=true;
    if(!user_approved){tvled_ready_fail(g,TVLED_READY_REASON_NOT_APPROVED);return false;}
    if(render_deadline_ms<=now_ms){tvled_ready_fail(g,TVLED_READY_REASON_LEASE);return false;}
    const uint64_t budget=render_deadline_ms-now_ms;
    g->deadline=now_ms+(budget<TVLED_READY_LIMIT_MS?budget:TVLED_READY_LIMIT_MS);
    g->last_sample=now_ms;
    return true;
}
static inline enum tvled_ready_result tvled_ready_observe(struct tvled_ready_gate *g,
    uint64_t now_ms,const struct tvled_ready_sample *s){
    if(!g)return TVLED_READY_REJECT;
    if(!g->begun||g->terminal)return tvled_ready_fail(g,TVLED_READY_REASON_TERMINAL);
    if(!s)return tvled_ready_fail(g,TVLED_READY_REASON_STOPPED);
    const uint32_t mask=tvled_ready_mask(s);g->last_mask=mask;g->ever_mask|=mask;
    // Never force focus, change desktop settings or ignore another owner.
    // All hard facts must still hold even while waiting on transient readiness.
    if(!s->lease_current)return tvled_ready_fail(g,TVLED_READY_REASON_LEASE);
    if(!s->ongoing)return tvled_ready_fail(g,TVLED_READY_REASON_STOPPED);
    if(!s->identity_timing_ok)return tvled_ready_fail(g,TVLED_READY_REASON_IDENTITY);
    if(!s->fse_geometry_ok)return tvled_ready_fail(g,TVLED_READY_REASON_GEOMETRY);
    if(s->competing)return tvled_ready_fail(g,TVLED_READY_REASON_COMPETING);
    if(!s->no_overlays)return tvled_ready_fail(g,TVLED_READY_REASON_OVERLAYS);
    if(now_ms<g->last_sample)return tvled_ready_fail(g,TVLED_READY_REASON_CLOCK);
    if(now_ms>=g->deadline)return tvled_ready_fail(g,TVLED_READY_REASON_TIMEOUT);
    const bool new_sample=!g->sampled||now_ms!=g->last_sample;
    const bool stale_gap=g->sampled&&now_ms-g->last_sample>TVLED_READY_MAX_GAP_MS;
    g->last_sample=now_ms;g->sampled=true;
    if(mask||stale_gap)g->stable_reads=0;
    if(mask)return TVLED_READY_WAIT;
    if(!g->stable_reads){g->stable_since=now_ms;g->stable_reads=1;}
    else if(new_sample)++g->stable_reads;
    if(g->stable_reads<2||now_ms-g->stable_since<TVLED_READY_STABLE_MS)
        return TVLED_READY_WAIT;
    g->terminal=true;g->reason=TVLED_READY_REASON_NONE;
    return TVLED_READY_ACCEPT;
}
#endif

