/* SPDX-License-Identifier: GPL-2.0-or-later
 * PRE-READY verified shell-taskbar retirement waiter. Pure C, no OS/IPC/GPU.
 * A visible primary shell bar is still an overlay. Known auto-hide ENABLED
 * requires its registration; known DISABLED may wait only after own Mark
 * succeeds. No global setting change or actual overlap exemption. Clearance
 * returns to the regular READY gate.
 */
#ifndef MP_TVLED_TASKBAR_H
#define MP_TVLED_TASKBAR_H
#include <stdbool.h>
#include <stdint.h>

enum tvled_taskbar_preflight {
    TVLED_TASKBAR_UNKNOWN, TVLED_TASKBAR_DISABLED, TVLED_TASKBAR_ENABLED,
};
struct tvled_taskbar_preflight_facts {
    // state_known is a validated ABM_GETSTATE result, not an uninitialized
    // return. The latter must be UNKNOWN, not assumed disabled/enabled.
    bool state_known, auto_hide_enabled, primary_target_known;
    // A verified same primary shell taskbar HWND/owner is required for BOTH
    // policies. If auto-hide is enabled, affirm its exact registration too.
    // A class name or explorer PID alone is insufficient. Recheck at sampling.
    bool registration_known, taskbar_matches_registration, owner_verified;
};
static inline enum tvled_taskbar_preflight tvled_taskbar_preflight(
    const struct tvled_taskbar_preflight_facts *f){
    if(!f||!f->state_known||!f->primary_target_known||!f->owner_verified)
        return TVLED_TASKBAR_UNKNOWN;
    if(!f->auto_hide_enabled)return TVLED_TASKBAR_DISABLED;
    return f->registration_known&&f->taskbar_matches_registration?
        TVLED_TASKBAR_ENABLED:TVLED_TASKBAR_UNKNOWN;
}
static inline bool tvled_taskbar_preflight_known(enum tvled_taskbar_preflight p){
    return p==TVLED_TASKBAR_ENABLED||p==TVLED_TASKBAR_DISABLED;
}
enum tvled_taskbar_overlap {
    TVLED_TASKBAR_OVERLAP_UNKNOWN, TVLED_TASKBAR_OVERLAP_CLEAR,
    TVLED_TASKBAR_OVERLAP_PRIMARY_ONLY, TVLED_TASKBAR_OVERLAP_FOREIGN,
};
enum tvled_taskbar_result {
    TVLED_TASKBAR_WAIT,TVLED_TASKBAR_PROCEED_TO_READY,TVLED_TASKBAR_REJECT,
    TVLED_TASKBAR_EXPERIMENT_SHELL_ONLY, // manual diagnostic; NOT an ordinary READY or mode7 grant
};
enum tvled_taskbar_reason {
    TVLED_TASKBAR_REASON_NONE,TVLED_TASKBAR_REASON_NOT_APPROVED,
    TVLED_TASKBAR_REASON_PREFLIGHT,TVLED_TASKBAR_REASON_LEASE,
    TVLED_TASKBAR_REASON_STOPPED,TVLED_TASKBAR_REASON_CONTEXT,
    TVLED_TASKBAR_REASON_READBACK,TVLED_TASKBAR_REASON_COMPETING,
    TVLED_TASKBAR_REASON_FOREIGN,TVLED_TASKBAR_REASON_CLOCK,
    TVLED_TASKBAR_REASON_TIMEOUT,TVLED_TASKBAR_REASON_TERMINAL,
};
enum {
    TVLED_TASKBAR_LIMIT_MS=1500,TVLED_TASKBAR_PREMARK_LIMIT_MS=800,
    TVLED_TASKBAR_EXPERIMENT_LIMIT_MS=3000,TVLED_TASKBAR_STABLE_MS=100,
    TVLED_TASKBAR_MAX_GAP_MS=150,
};
struct tvled_taskbar_sample {
    // pre_ready is explicit: no READY sent, no mode7, no Present. Unknown any
    // hard condition is false. No taskbar wait on a partially observed state.
    bool pre_ready,lease_current,ongoing,foreground,identity_timing_ok,fse_geometry_ok;
    bool read_complete,prepared_nv0_sdr0,competing,cursor_clear;
    enum tvled_taskbar_preflight preflight;
    // Complete z-order scan and verified primary shell HWND/owner (exact
    // registration additionally if auto-hide enabled): PRIMARY_ONLY iff every
    // actual overlapping blocker is that same one taskbar.
    // UNKNOWN includes failed query, stale/vanished identity, or incomplete scan.
    // Any other potentially visible popup/window is FOREIGN.
    enum tvled_taskbar_overlap overlaps;
};
struct tvled_taskbar_waiter {
    uint64_t deadline,last_sample;
    unsigned wait_samples, stable_reads;
    uint64_t stable_since;
    enum tvled_taskbar_overlap stable_overlap;
    bool manual_shell_experiment,sampled;
    enum tvled_taskbar_preflight initial_preflight;
    enum tvled_taskbar_reason reason;
    bool begun,terminal;
};
static inline enum tvled_taskbar_result tvled_taskbar_fail(
    struct tvled_taskbar_waiter *w,enum tvled_taskbar_reason reason){
    w->terminal=true;w->reason=reason;return TVLED_TASKBAR_REJECT;
}
// One natural-hiding wait per approved preparation. Return to the ordinary
// readiness gate after clearance, never restart this waiter or reuse approval.
static inline bool tvled_taskbar_begin_internal(struct tvled_taskbar_waiter *w,uint64_t now,
    uint64_t render_deadline,bool user_approved,enum tvled_taskbar_preflight preflight,bool marked){
    if(!w)return false;
    if(w->begun||w->terminal){tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_TERMINAL);return false;}
    w->begun=true;
    if(!user_approved){tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_NOT_APPROVED);return false;}
    if(!tvled_taskbar_preflight_known(preflight)||(!marked&&preflight!=TVLED_TASKBAR_ENABLED)){
        tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_PREFLIGHT);return false;
    }
    w->initial_preflight=preflight;
    if(render_deadline<=now){tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_LEASE);return false;}
    const uint64_t remaining=render_deadline-now;
    w->deadline=now+(remaining<TVLED_TASKBAR_LIMIT_MS?remaining:TVLED_TASKBAR_LIMIT_MS);
    w->last_sample=now;return true;
}
// The V7.3 natural-hide-only path has no Mark receipt. It cannot use the
// disabled setting; V7.4+ uses begin_marked with the verified Mark receipt.
static inline bool tvled_taskbar_begin(struct tvled_taskbar_waiter *w,uint64_t now,
    uint64_t render_deadline,bool user_approved,enum tvled_taskbar_preflight preflight){
    return tvled_taskbar_begin_internal(w,now,render_deadline,user_approved,preflight,false);
}
static inline enum tvled_taskbar_result tvled_taskbar_observe_internal(
    struct tvled_taskbar_waiter *w,uint64_t now,const struct tvled_taskbar_sample *s,
    bool order_only,bool manual_stable){
    if(!w)return TVLED_TASKBAR_REJECT;
    if(!w->begun||w->terminal)return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_TERMINAL);
    if(!s)return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_READBACK);
    if(!s->lease_current)return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_LEASE);
    if(!s->ongoing)return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_STOPPED);
    if(!s->pre_ready||!s->foreground||!s->identity_timing_ok||!s->fse_geometry_ok||!s->cursor_clear)
        return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_CONTEXT);
    if(s->competing)return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_COMPETING);
    if(!s->read_complete||!s->prepared_nv0_sdr0)
        return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_READBACK);
    if(!tvled_taskbar_preflight_known(w->initial_preflight)||s->preflight!=w->initial_preflight)
        return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_PREFLIGHT);
    if(now<w->last_sample)return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_CLOCK);
    if(now>=w->deadline)return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_TIMEOUT);
    const bool new_sample=!w->sampled||now!=w->last_sample;
    const bool gap=w->sampled&&now-w->last_sample>TVLED_TASKBAR_MAX_GAP_MS;
    w->last_sample=now;w->sampled=true;
    const bool clear=s->overlaps==TVLED_TASKBAR_OVERLAP_CLEAR;
    const bool primary=s->overlaps==TVLED_TASKBAR_OVERLAP_PRIMARY_ONLY;
    const bool benign_order=order_only&&s->overlaps==TVLED_TASKBAR_OVERLAP_UNKNOWN;
    if(manual_stable){
        // Separate manual diagnostic: complete core and positively evidenced
        // shell/order-only facts must remain stable. Unlike strict CLEAR, a
        // shell-only result confers NO ordinary READY permission.
        if(!w->manual_shell_experiment||(!clear&&!primary&&!benign_order))
            return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_FOREIGN);
        if(gap||!w->stable_reads||w->stable_overlap!=s->overlaps){
            w->stable_reads=1;w->stable_since=now;w->stable_overlap=s->overlaps;
        }else if(new_sample)++w->stable_reads;
        if(w->stable_reads>=2&&now-w->stable_since>=TVLED_TASKBAR_STABLE_MS){
            w->terminal=true;w->reason=TVLED_TASKBAR_REASON_NONE;
            return clear?TVLED_TASKBAR_PROCEED_TO_READY:TVLED_TASKBAR_EXPERIMENT_SHELL_ONLY;
        }
        if(w->wait_samples==~0u)return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_TIMEOUT);
        ++w->wait_samples;return TVLED_TASKBAR_WAIT;
    }
    if(benign_order){
        // Strict retry only; uncertain z-order can never prove clearance.
        if(w->wait_samples==~0u)return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_TIMEOUT);
        ++w->wait_samples;return TVLED_TASKBAR_WAIT;
    }
    switch(s->overlaps){
    case TVLED_TASKBAR_OVERLAP_PRIMARY_ONLY:
        if(w->wait_samples==~0u)return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_TIMEOUT);
        ++w->wait_samples;
        return TVLED_TASKBAR_WAIT;
    case TVLED_TASKBAR_OVERLAP_CLEAR:
        w->terminal=true;w->reason=TVLED_TASKBAR_REASON_NONE;
        return TVLED_TASKBAR_PROCEED_TO_READY;
    default:
        return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_FOREIGN);
    }
}
static inline enum tvled_taskbar_result tvled_taskbar_observe(
    struct tvled_taskbar_waiter *w,uint64_t now,const struct tvled_taskbar_sample *s){
    return tvled_taskbar_observe_internal(w,now,s,false,false);
}

/* V7.4 documented ITaskbarList2::MarkFullscreenWindow ownership contract.
 * The native caller, not this module, executes the OS call. A claim is latched
 * BEFORE that call; ambiguous failures must not be retried or treated as a
 * success. HWND and session identify the one independently qualified owner.
 */
struct tvled_taskbar_marker {
    uint64_t hwnd,session,tray_identity;
    uint32_t tray_pid;
    bool premark_gated,manual_shell_experiment;
    enum tvled_taskbar_preflight initial_preflight;
    bool mark_attempted,mark_rejected,mark_receipt_seen,mark_confirmed,wait_claimed;
    bool unmark_attempted,unmark_receipt_seen,unmark_confirmed;
};
static inline bool tvled_taskbar_same_owner(const struct tvled_taskbar_marker *m,
    uint64_t hwnd,uint64_t session,bool own_hwnd_current){
    return m&&own_hwnd_current&&hwnd&&session&&m->hwnd==hwnd&&m->session==session;
}
static inline bool tvled_taskbar_hard_admitted(const struct tvled_taskbar_sample *s){
    return s&&s->pre_ready&&s->lease_current&&s->ongoing&&s->foreground&&
        s->identity_timing_ok&&s->fse_geometry_ok&&s->read_complete&&
        s->prepared_nv0_sdr0&&!s->competing&&s->cursor_clear&&
        tvled_taskbar_preflight_known(s->preflight);
}
static inline bool tvled_taskbar_mark_admitted(const struct tvled_taskbar_sample *s){
    return tvled_taskbar_hard_admitted(s)&&
        (s->overlaps==TVLED_TASKBAR_OVERLAP_CLEAR||s->overlaps==TVLED_TASKBAR_OVERLAP_PRIMARY_ONLY);
}
static inline bool tvled_taskbar_claim_mark_internal(struct tvled_taskbar_marker *m,
    uint64_t hwnd,uint64_t session,bool own_hwnd_current,bool user_approved,
    const struct tvled_taskbar_sample *s,bool allow_benign_order){
    if(!m||m->mark_attempted||m->mark_rejected||m->unmark_attempted)return false;
    const bool admit=tvled_taskbar_mark_admitted(s)||(allow_benign_order&&
        tvled_taskbar_hard_admitted(s)&&s->overlaps==TVLED_TASKBAR_OVERLAP_UNKNOWN);
    if(!hwnd||!session||!own_hwnd_current||!user_approved||!admit){
        m->mark_rejected=true;return false;
    }
    m->hwnd=hwnd;m->session=session;m->initial_preflight=s->preflight;m->mark_attempted=true;
    return true;
}
// Legacy pure V7.3/V7.4 model only; actual V7.4 stabilized adapter uses the
// claim_mark_stable API below, consuming a verified premark receipt.
static inline bool tvled_taskbar_claim_mark(struct tvled_taskbar_marker *m,
    uint64_t hwnd,uint64_t session,bool own_hwnd_current,bool user_approved,
    const struct tvled_taskbar_sample *s){
    return tvled_taskbar_claim_mark_internal(m,hwnd,session,own_hwnd_current,user_approved,s,false);
}
static inline bool tvled_taskbar_record_mark(struct tvled_taskbar_marker *m,
    uint64_t hwnd,uint64_t session,bool own_hwnd_current,bool success){
    if(!m||!m->mark_attempted||m->mark_receipt_seen||m->unmark_attempted)return false;
    m->mark_receipt_seen=true;
    m->mark_confirmed=success&&tvled_taskbar_same_owner(m,hwnd,session,own_hwnd_current);
    return m->mark_confirmed;
}
// V7.4 physical PRE-READY path must use this wrapper, not the pure V7.3
// observation-only entry point. Mark success is not permission to ignore a
// visible bar: it remains a blocker until the full scan reports CLEAR.
static inline bool tvled_taskbar_begin_marked(struct tvled_taskbar_waiter *w,
    struct tvled_taskbar_marker *m,uint64_t hwnd,uint64_t session,bool own_hwnd_current,
    uint64_t now,uint64_t render_deadline,bool user_approved,enum tvled_taskbar_preflight preflight){
    if(!w||!tvled_taskbar_same_owner(m,hwnd,session,own_hwnd_current)||
       !m->mark_attempted||!m->mark_receipt_seen||!m->mark_confirmed||
       m->wait_claimed||m->unmark_attempted)return false;
    // Policy must stay the same between claim, Mark receipt, and every actual
    // overlap observation. A changed/unknown policy consumes the wait claim.
    m->wait_claimed=true;
    if(!tvled_taskbar_preflight_known(preflight)||preflight!=m->initial_preflight){
        tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_PREFLIGHT);return false;
    }
    if(!tvled_taskbar_begin_internal(w,now,render_deadline,user_approved,preflight,true))return false;
    if(m->premark_gated&&m->manual_shell_experiment){
        const uint64_t remaining=render_deadline-now;
        w->deadline=now+(remaining<TVLED_TASKBAR_EXPERIMENT_LIMIT_MS?remaining:TVLED_TASKBAR_EXPERIMENT_LIMIT_MS);
        w->manual_shell_experiment=true;
    }
    return true;
}
// A Mark result can be ambiguous even if the caller didn't receive a success
// receipt. Attempt clearing it for this exact own valid HWND at most once
// when proven safe to do so. If READY was attempted/sent, confirmed disarm
// is mandatory. Unknown or residual mode7 always forbids unmarking.
static inline bool tvled_taskbar_claim_unmark(struct tvled_taskbar_marker *m,
    uint64_t hwnd,uint64_t session,bool own_hwnd_current,
    bool ready_never_sent,bool disarmed_confirmed,bool mode7_uncertain){
    if(!tvled_taskbar_same_owner(m,hwnd,session,own_hwnd_current)||
       !m->mark_attempted||m->unmark_attempted||mode7_uncertain||
       (!ready_never_sent&&!disarmed_confirmed))return false;
    m->unmark_attempted=true;
    return true;
}
static inline bool tvled_taskbar_record_unmark(struct tvled_taskbar_marker *m,
    uint64_t hwnd,uint64_t session,bool own_hwnd_current,bool success){
    if(!m||!m->unmark_attempted||m->unmark_receipt_seen)return false;
    m->unmark_receipt_seen=true;
    m->unmark_confirmed=success&&tvled_taskbar_same_owner(m,hwnd,session,own_hwnd_current);
    return m->unmark_confirmed;
}

/* PRE-MARK z-order stabilization. The default never accepts an uncertain
 * overlap list, even with affirmative benign-order evidence. Manual shell-only
 * experiment is explicit, local, and still requires complete independent core
 * evidence and a stable verified primary tray identity. Neither result grants
 * READY or physical signaling.
 */
enum tvled_taskbar_premark_result {
    TVLED_TASKBAR_PREMARK_WAIT,TVLED_TASKBAR_MARK_ELIGIBLE,TVLED_TASKBAR_PREMARK_REJECT,
};
struct tvled_taskbar_premark {
    uint64_t deadline,last_sample,stable_since,tray_identity;
    uint32_t tray_pid;
    unsigned stable_reads;
    enum tvled_taskbar_preflight initial_preflight;
    enum tvled_taskbar_overlap stable_overlap;
    enum tvled_taskbar_reason reason;
    bool begun,sampled,terminal,eligible,consumed,manual_shell_experiment;
};
static inline enum tvled_taskbar_premark_result tvled_taskbar_premark_fail(
    struct tvled_taskbar_premark *g,enum tvled_taskbar_reason reason){
    g->terminal=true;g->eligible=false;g->stable_reads=0;g->reason=reason;
    return TVLED_TASKBAR_PREMARK_REJECT;
}
static inline bool tvled_taskbar_premark_begin_policy(struct tvled_taskbar_premark *g,
    uint64_t now,uint64_t render_deadline,bool approved,bool manual_shell_experiment){
    if(!g)return false;
    if(g->begun||g->terminal){tvled_taskbar_premark_fail(g,TVLED_TASKBAR_REASON_TERMINAL);return false;}
    g->begun=true;
    if(!approved){tvled_taskbar_premark_fail(g,TVLED_TASKBAR_REASON_NOT_APPROVED);return false;}
    if(render_deadline<=now){tvled_taskbar_premark_fail(g,TVLED_TASKBAR_REASON_LEASE);return false;}
    const uint64_t limit=manual_shell_experiment?TVLED_TASKBAR_EXPERIMENT_LIMIT_MS:TVLED_TASKBAR_PREMARK_LIMIT_MS;
    const uint64_t remaining=render_deadline-now;
    g->deadline=now+(remaining<limit?remaining:limit);g->last_sample=now;
    g->manual_shell_experiment=manual_shell_experiment;return true;
}
static inline bool tvled_taskbar_premark_begin(struct tvled_taskbar_premark *g,
    uint64_t now,uint64_t render_deadline,bool approved){
    return tvled_taskbar_premark_begin_policy(g,now,render_deadline,approved,false);
}
static inline enum tvled_taskbar_premark_result tvled_taskbar_premark_observe_policy(
    struct tvled_taskbar_premark *g,uint64_t now,const struct tvled_taskbar_sample *s,
    bool transient_order_only,bool shell_only_or_order_only,uint64_t tray_identity,uint32_t tray_pid){
    if(!g)return TVLED_TASKBAR_PREMARK_REJECT;
    if(!g->begun||g->terminal)return tvled_taskbar_premark_fail(g,TVLED_TASKBAR_REASON_TERMINAL);
    if(!tvled_taskbar_hard_admitted(s)||!tray_identity||!tray_pid)
        return tvled_taskbar_premark_fail(g,TVLED_TASKBAR_REASON_CONTEXT);
    if(s->overlaps==TVLED_TASKBAR_OVERLAP_FOREIGN)
        return tvled_taskbar_premark_fail(g,TVLED_TASKBAR_REASON_FOREIGN);
    if(now<g->last_sample)return tvled_taskbar_premark_fail(g,TVLED_TASKBAR_REASON_CLOCK);
    if(now>=g->deadline)return tvled_taskbar_premark_fail(g,TVLED_TASKBAR_REASON_TIMEOUT);
    if(!g->sampled){
        g->initial_preflight=s->preflight;g->tray_identity=tray_identity;g->tray_pid=tray_pid;
    }else if(g->initial_preflight!=s->preflight||g->tray_identity!=tray_identity||g->tray_pid!=tray_pid){
        return tvled_taskbar_premark_fail(g,TVLED_TASKBAR_REASON_CONTEXT);
    }
    const bool new_sample=!g->sampled||now!=g->last_sample;
    const bool gap=g->sampled&&now-g->last_sample>TVLED_TASKBAR_MAX_GAP_MS;
    g->sampled=true;g->last_sample=now;
    const bool unknown=s->overlaps==TVLED_TASKBAR_OVERLAP_UNKNOWN;
    const bool primary=s->overlaps==TVLED_TASKBAR_OVERLAP_PRIMARY_ONLY;
    const bool clear=s->overlaps==TVLED_TASKBAR_OVERLAP_CLEAR;
    if(transient_order_only!=unknown||(!clear&&!primary&&
       !(unknown&&transient_order_only&&shell_only_or_order_only)))
        return tvled_taskbar_premark_fail(g,TVLED_TASKBAR_REASON_FOREIGN);
    if(unknown&&!g->manual_shell_experiment){g->stable_reads=0;return TVLED_TASKBAR_PREMARK_WAIT;}
    if(g->manual_shell_experiment&&(!clear&&!shell_only_or_order_only))
        return tvled_taskbar_premark_fail(g,TVLED_TASKBAR_REASON_FOREIGN);
    if(gap||!g->stable_reads||g->stable_overlap!=s->overlaps){
        g->stable_since=now;g->stable_reads=1;g->stable_overlap=s->overlaps;
    }else if(new_sample)++g->stable_reads;
    if(g->stable_reads>=2&&now-g->stable_since>=TVLED_TASKBAR_STABLE_MS){
        g->eligible=true;g->terminal=true;return TVLED_TASKBAR_MARK_ELIGIBLE;
    }
    return TVLED_TASKBAR_PREMARK_WAIT;
}
static inline enum tvled_taskbar_premark_result tvled_taskbar_premark_observe(
    struct tvled_taskbar_premark *g,uint64_t now,const struct tvled_taskbar_sample *s,
    bool transient_order_only,uint64_t tray_identity,uint32_t tray_pid){
    return tvled_taskbar_premark_observe_policy(g,now,s,transient_order_only,
        transient_order_only,tray_identity,tray_pid);
}
static inline bool tvled_taskbar_claim_mark_stable_policy(struct tvled_taskbar_marker *m,
    struct tvled_taskbar_premark *g,uint64_t hwnd,uint64_t session,bool own_hwnd_current,
    bool user_approved,const struct tvled_taskbar_sample *s,uint64_t now,uint64_t tray_identity,
    uint32_t tray_pid,bool transient_order_only,bool shell_only_or_order_only){
    if(!m||!g||g->consumed)return false;
    g->consumed=true;
    const bool valid=g->eligible&&g->terminal&&g->stable_reads>=2&&
        g->last_sample-g->stable_since>=TVLED_TASKBAR_STABLE_MS&&now>=g->last_sample&&
        now-g->last_sample<=TVLED_TASKBAR_MAX_GAP_MS&&now<g->deadline&&
        tvled_taskbar_hard_admitted(s)&&s->preflight==g->initial_preflight&&
        s->overlaps==g->stable_overlap&&g->tray_identity==tray_identity&&g->tray_pid==tray_pid;
    const bool benign=valid&&g->manual_shell_experiment&&s->overlaps==TVLED_TASKBAR_OVERLAP_UNKNOWN&&
        transient_order_only&&shell_only_or_order_only;
    const bool normal=valid&&!transient_order_only&&
        (s->overlaps==TVLED_TASKBAR_OVERLAP_CLEAR||
         (s->overlaps==TVLED_TASKBAR_OVERLAP_PRIMARY_ONLY&&(!g->manual_shell_experiment||shell_only_or_order_only)));
    if(!benign&&!normal){m->mark_rejected=true;return false;}
    if(!tvled_taskbar_claim_mark_internal(m,hwnd,session,own_hwnd_current,user_approved,s,benign))return false;
    m->premark_gated=true;m->manual_shell_experiment=g->manual_shell_experiment;
    m->tray_identity=tray_identity;m->tray_pid=tray_pid;return true;
}
static inline bool tvled_taskbar_claim_mark_stable(struct tvled_taskbar_marker *m,
    struct tvled_taskbar_premark *g,uint64_t hwnd,uint64_t session,bool own_hwnd_current,
    bool user_approved,const struct tvled_taskbar_sample *s,uint64_t now,uint64_t tray_identity,uint32_t tray_pid){
    return tvled_taskbar_claim_mark_stable_policy(m,g,hwnd,session,own_hwnd_current,user_approved,
        s,now,tray_identity,tray_pid,false,false);
}
static inline enum tvled_taskbar_result tvled_taskbar_observe_marked_resampling_policy(
    struct tvled_taskbar_waiter *w,const struct tvled_taskbar_marker *m,uint64_t now,
    const struct tvled_taskbar_sample *s,bool transient_order_only,bool shell_only_or_order_only,
    uint64_t tray_identity,uint32_t tray_pid){
    if(!w)return TVLED_TASKBAR_REJECT;
    if(!s||!m||!m->premark_gated||!m->mark_confirmed||!m->wait_claimed||m->unmark_attempted||
       m->tray_identity!=tray_identity||m->tray_pid!=tray_pid||
       m->initial_preflight!=s->preflight||w->manual_shell_experiment!=m->manual_shell_experiment)
        return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_CONTEXT);
    const bool unknown=s->overlaps==TVLED_TASKBAR_OVERLAP_UNKNOWN;
    if(transient_order_only!=unknown||(unknown&&!shell_only_or_order_only)||
       (m->manual_shell_experiment&&s->overlaps!=TVLED_TASKBAR_OVERLAP_CLEAR&&!shell_only_or_order_only))
        return tvled_taskbar_fail(w,TVLED_TASKBAR_REASON_FOREIGN);
    return tvled_taskbar_observe_internal(w,now,s,unknown&&transient_order_only&&shell_only_or_order_only,
        m->manual_shell_experiment);
}
static inline enum tvled_taskbar_result tvled_taskbar_observe_marked_resampling(
    struct tvled_taskbar_waiter *w,const struct tvled_taskbar_marker *m,uint64_t now,
    const struct tvled_taskbar_sample *s,bool transient_order_only,uint64_t tray_identity,uint32_t tray_pid){
    return tvled_taskbar_observe_marked_resampling_policy(w,m,now,s,transient_order_only,
        transient_order_only,tray_identity,tray_pid);
}
#endif

