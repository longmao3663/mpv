/*
 * This file is part of mpv.
 *
 * mpv is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * mpv is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with mpv.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <libavutil/buffer.h>
#include <libavutil/frame.h>

#include "common/common.h"
#include "common/msg.h"
#include "demux/stheader.h"
#include "f_decoder_wrapper.h"
#include "f_enhancement_pair.h"
#include "dovi_pair_identity.h"
#include "filter_internal.h"
#include "video/dv_core/identity.h"
#include "video/mp_image.h"
#include "osdep/threads.h"
#include "osdep/timer.h"

// Number of frames held for matching.
#define QUEUE_MAX MP_ENHANCEMENT_PAIR_QUEUE_MAX
// Initial wait budget for the first unmatched BL (also covers 1-7 frame short tails).
#define EL_QUEUE_WAIT_SEC 0.5

struct priv {
    struct mp_decoder_wrapper *el_dec;
    struct mp_pin *el_in; // el_dec->f->pins[0]

    // BL/EL frames decoded but not yet emitted as a pair.
    struct mp_image **bl_pending;
    int num_bl_pending;
    struct mp_image **el_pending;
    int num_el_pending;

    bool bl_eof;
    bool el_eof;

    // DV Core 4-step DV-03 queue controller & shadow divergence stats.
    struct dv_pair_queue_ctrl qctrl;
    struct dv_shadow_state shadow;
    enum dv_pair_mode pair_mode;
    bool poc_whitelisted;
    uint64_t current_epoch;
    struct mp_enhancement_pair_context pair_ctx;

    // Single lock-protected wakeup timer thread.
    mp_mutex wait_lock;
    mp_cond wait_cond;
    mp_thread wait_thread;
    bool wait_initialized, wait_thread_valid, wait_stop;
    bool wait_expired;
    int64_t wait_deadline;
    uint64_t wait_gen;
};

static MP_THREAD_VOID pair_wait_thread(void *ptr)
{
    struct mp_filter *f = ptr;
    struct priv *p = f->priv;
    mp_mutex_lock(&p->wait_lock);
    while (!p->wait_stop) {
        if (!p->wait_deadline) {
            mp_cond_wait(&p->wait_cond, &p->wait_lock);
            continue;
        }
        int64_t deadline = p->wait_deadline;
        uint64_t gen = p->wait_gen;
        if (mp_time_ns() < deadline) {
            mp_cond_timedwait_until(&p->wait_cond, &p->wait_lock, deadline);
            continue;
        }
        if (p->wait_gen != gen || p->wait_stop)
            continue;
        p->wait_deadline = 0;
        p->wait_expired = true;
        mp_mutex_unlock(&p->wait_lock);
        mp_filter_wakeup(f);
        mp_mutex_lock(&p->wait_lock);
    }
    mp_mutex_unlock(&p->wait_lock);
    MP_THREAD_RETURN();
}

static void timer_reset(struct priv *p)
{
    if (!p->wait_thread_valid)
        return;
    mp_mutex_lock(&p->wait_lock);
    p->wait_gen++;
    p->wait_deadline = 0;
    p->wait_expired = false;
    mp_cond_signal(&p->wait_cond);
    mp_mutex_unlock(&p->wait_lock);
}

static void timer_arm(struct priv *p)
{
    if (!p->wait_thread_valid)
        return;
    mp_mutex_lock(&p->wait_lock);
    if (!p->wait_deadline && !p->wait_expired) {
        p->wait_deadline = mp_time_ns_add(mp_time_ns(), EL_QUEUE_WAIT_SEC);
        mp_cond_signal(&p->wait_cond);
    }
    mp_mutex_unlock(&p->wait_lock);
}

static bool timer_take_expired(struct priv *p)
{
    if (!p->wait_thread_valid)
        return true;
    mp_mutex_lock(&p->wait_lock);
    bool expired = p->wait_expired;
    mp_mutex_unlock(&p->wait_lock);
    return expired;
}

static struct dv_frame_identity build_frame_id(const struct priv *p,
                                               const struct mp_image *img,
                                               enum dv_layer_role fallback_role)
{
    if (img->dv_id_valid) {
        struct dv_frame_identity id = img->dv_id;
        if (id.layer_role == DV_LAYER_UNKNOWN)
            id.layer_role = (uint8_t)fallback_role;
        // REV-008: fill missing/unset group revision from active pair context
        // instead of leaving 0 wildcard when an authoritative group is bound.
        if (p && p->pair_ctx.active) {
            if (id.stream_group_revision == 0 && p->pair_ctx.stream_group_revision != 0)
                id.stream_group_revision = p->pair_ctx.stream_group_revision;
            if (id.source_segment == 0 && p->pair_ctx.source_segment != 0)
                id.source_segment = p->pair_ctx.source_segment;
            if (id.timeline_epoch == 0 && p->pair_ctx.timeline_epoch != 0)
                id.timeline_epoch = p->pair_ctx.timeline_epoch;
        }
        if (img->dovi_pair_corrupt)
            id.flags |= DV_ID_CORRUPT;
        return id;
    }
    const bool have_ctx = p && p->pair_ctx.active;
    struct dv_frame_identity id = {
        .session_id = have_ctx && p->pair_ctx.session_id ? p->pair_ctx.session_id : 1,
        .timeline_epoch = have_ctx ? p->pair_ctx.timeline_epoch : (p ? p->current_epoch : 1),
        .source_segment = have_ctx ? p->pair_ctx.source_segment : 1,
        .stream_group_revision = have_ctx ? p->pair_ctx.stream_group_revision : 0,
        .decode_gen = 1,
        .au_id = img->dovi_au_id,
        .raw_pts = DV_RAW_PTS_INVALID,
        .pts_sec = img->dovi_pair_pts,
        .layer_role = (uint8_t)fallback_role,
        .flags = DV_ID_VALID,
    };
    if (img->dovi_split_au)
        id.flags |= DV_ID_SPLIT_AU;
    if (img->dovi_el_expected)
        id.flags |= DV_ID_EL_EXPECTED;
    if (img->dovi_pair_pts_valid)
        id.flags |= DV_ID_PTS_VALID;
    if (img->dovi_pair_corrupt)
        id.flags |= DV_ID_CORRUPT;
    return id;
}

static void drain_pin(struct mp_filter *f, struct mp_pin *pin,
                      struct mp_image ***queue, int *num, bool *eof)
{
    while (!*eof && *num < QUEUE_MAX) {
        if (!mp_pin_out_request_data(pin))
            return;
        struct mp_frame fr = mp_pin_out_read(pin);
        if (fr.type == MP_FRAME_EOF) {
            *eof = true;
            return;
        }
        if (fr.type != MP_FRAME_VIDEO) {
            mp_frame_unref(&fr);
            continue;
        }
        struct mp_image *im = fr.data;
        MP_TRACE(f, "pair input %s au=%" PRIu64 " split=%d pts=%.6f valid=%d corrupt=%d\n",
                 pin == f->ppins[0] ? "BL" : "EL", im->dovi_au_id,
                 im->dovi_split_au, im->dovi_pair_pts, im->dovi_pair_pts_valid,
                 im->dovi_pair_corrupt);
        MP_TARRAY_APPEND(f->priv, *queue, *num, im);
    }
}

static void pop_head(struct mp_image ***queue, int *num)
{
    talloc_free((*queue)[0]);
    int remain = *num - 1;
    if (remain > 0)
        memmove(&(*queue)[0], &(*queue)[1], remain * sizeof((*queue)[0]));
    *num = remain;
}

static struct mp_image *take_head(struct mp_image ***queue, int *num)
{
    struct mp_image *img = (*queue)[0];
    int remain = *num - 1;
    if (remain > 0)
        memmove(&(*queue)[0], &(*queue)[1], remain * sizeof((*queue)[0]));
    *num = remain;
    return img;
}

static void drain_all_el(struct priv *p)
{
    while (p->num_el_pending)
        pop_head(&p->el_pending, &p->num_el_pending);
}

static struct AVBufferRef *find_av_dovi_meta(const struct mp_image *img)
{
    if (!img)
        return NULL;
    for (int i = 0; i < img->num_ff_side_data; i++) {
        if (img->ff_side_data[i].type == AV_FRAME_DATA_DOVI_METADATA)
            return img->ff_side_data[i].buf;
    }
    return NULL;
}

static void retain_dovi_side_data_from_el(struct mp_image *bl, const struct mp_image *el)
{
    if (!bl || !el || bl->params.no_dovi)
        return;
    if (!bl->dovi && el->dovi) {
        bl->dovi = av_buffer_ref(el->dovi);
        if (bl->dovi) {
            bl->params.repr.dovi = (void *)bl->dovi->data;
            bl->params.repr.sys = el->params.repr.sys;
            bl->params.color.primaries = el->params.color.primaries;
            bl->params.color.transfer = el->params.color.transfer;
            bl->params.color.hdr.min_luma = el->params.color.hdr.min_luma;
            bl->params.color.hdr.max_luma = el->params.color.hdr.max_luma;
            bl->params.color.hdr.max_pq_y = el->params.color.hdr.max_pq_y;
            bl->params.color.hdr.avg_pq_y = el->params.color.hdr.avg_pq_y;
        }
    }
    if (!bl->dovi_raw_rpu && el->dovi_raw_rpu)
        bl->dovi_raw_rpu = av_buffer_ref(el->dovi_raw_rpu);

    /* Ensure original AVDOVIMetadata stays accessible even when EL pixels are dropped (MEL). */
    struct AVBufferRef *el_meta = find_av_dovi_meta(el);
    if (el_meta && !find_av_dovi_meta(bl)) {
        AVBufferRef *dup = av_buffer_ref(el_meta);
        if (dup) {
            struct mp_ff_side_data mpsd = {
                .type = AV_FRAME_DATA_DOVI_METADATA,
                .buf = dup,
            };
            MP_TARRAY_APPEND(NULL, bl->ff_side_data, bl->num_ff_side_data, mpsd);
        }
    }
}

static void pair_process(struct mp_filter *f)
{
    struct priv *p = f->priv;
    struct mp_pin *in = f->ppins[0];
    struct mp_pin *out = f->ppins[1];

    drain_pin(f, in, &p->bl_pending, &p->num_bl_pending, &p->bl_eof);
    drain_pin(f, p->el_in, &p->el_pending, &p->num_el_pending, &p->el_eof);

    while (mp_pin_in_needs_data(out)) {
        struct dv_frame_identity bl_ids[QUEUE_MAX];
        struct dv_frame_identity el_ids[QUEUE_MAX];
        for (int i = 0; i < p->num_bl_pending; i++)
            bl_ids[i] = build_frame_id(p, p->bl_pending[i], DV_LAYER_BL);
        for (int i = 0; i < p->num_el_pending; i++)
            el_ids[i] = build_frame_id(p, p->el_pending[i], DV_LAYER_EL);

        bool el_possible = !p->el_eof;
        bool expired = timer_take_expired(p);
        struct dv_queue_action act = dv_pair_queue_step(
            &p->qctrl, p->pair_mode, p->poc_whitelisted, NULL,
            bl_ids, p->num_bl_pending, el_ids, p->num_el_pending,
            p->bl_eof, p->el_eof, true, el_possible, expired,
            p->current_epoch, true);

        if (act.reset_timer)
            timer_reset(p);
        if (act.arm_timer)
            timer_arm(p);

        switch (act.kind) {
        case DV_QACT_EOF:
            if (act.drain_el)
                drain_all_el(p);
            mp_pin_in_write(out, MP_EOF_FRAME);
            return;

        case DV_QACT_NEED_INPUT:
        case DV_QACT_WAIT:
            return;

        case DV_QACT_DROP_BL:
            pop_head(&p->bl_pending, &p->num_bl_pending);
            break;

        case DV_QACT_DROP_EL:
            if (act.el_index >= 0 && act.el_index < p->num_el_pending) {
                talloc_free(p->el_pending[act.el_index]);
                MP_TARRAY_REMOVE_AT(p->el_pending, p->num_el_pending, act.el_index);
            }
            break;

        case DV_QACT_MATCH: {
            struct mp_image *el = p->el_pending[act.el_index];
            MP_TARRAY_REMOVE_AT(p->el_pending, p->num_el_pending, act.el_index);
            struct mp_image *bl = take_head(&p->bl_pending, &p->num_bl_pending);
            struct dv_frame_identity bl_id = build_frame_id(p, bl, DV_LAYER_BL);
            struct dv_frame_identity el_id = build_frame_id(p, el, DV_LAYER_EL);
            struct dv_pair_decision decision = dv_pair_decide(
                p->pair_mode, p->poc_whitelisted, NULL, &bl_id, &el_id, &p->shadow);

            struct AVBufferRef *bl_meta = find_av_dovi_meta(bl);
            struct AVBufferRef *el_meta = find_av_dovi_meta(el);
            struct dv_rpu_layer_input bl_rpu = {
                .raw_rpu_present = !!bl->dovi_raw_rpu,
                .raw_rpu_size = bl->dovi_raw_rpu ? bl->dovi_raw_rpu->size : 0,
                .parsed_meta = bl_meta ? bl_meta->data : NULL,
                .parsed_meta_size = bl_meta ? bl_meta->size : 0,
                .frame_healthy = !bl->dovi_pair_corrupt,
            };
            struct dv_rpu_layer_input el_rpu = {
                .raw_rpu_present = !!el->dovi_raw_rpu,
                .raw_rpu_size = el->dovi_raw_rpu ? el->dovi_raw_rpu->size : 0,
                .parsed_meta = el_meta ? el_meta->data : NULL,
                .parsed_meta_size = el_meta ? el_meta->size : 0,
                .frame_healthy = !el->dovi_pair_corrupt,
            };
            bool drop_el_pixels = bl->params.no_enhancement_layer;
            struct dv_rpu_evidence rpu = dv_metadata_resolve(
                &bl_rpu, &el_rpu, decision.paired, drop_el_pixels);

            if (rpu.conflict) {
                decision.paired = false;
                decision.health_flags |= DV_PAIR_HEALTH_RPU_CONFLICT;
                decision.health_flags &= ~DV_PAIR_HEALTH_RESIDUAL_ALLOWED;
                decision.reason_code = DV_PAIR_REASON_RPU_CONFLICT;
            } else if (decision.paired && rpu.valid) {
                decision.health_flags |= DV_PAIR_HEALTH_RPU_VALID;
                /* Always retain raw/parsed metadata refs BEFORE dropping EL pixels (MEL). */
                if (rpu.source_layer == DV_LAYER_EL)
                    retain_dovi_side_data_from_el(bl, el);
            }

            if (rpu.el_type == DV_EL_MEL)
                drop_el_pixels = true;

            bl->dv_pair = decision;
            bl->dv_pair_valid = true;

            MP_VERBOSE(f, "associated BL/EL au=%" PRIu64 "/%" PRIu64 " key=%u el_type=%s rpu=%s\n",
                       bl->dovi_au_id, el->dovi_au_id, decision.key_kind,
                       dv_el_type_name(rpu.el_type), dv_rpu_origin_name(rpu.origin));

            if (decision.paired && !drop_el_pixels && !bl->params.no_enhancement_layer) {
                mp_image_unrefp(&bl->enhancement_layer);
                bl->enhancement_layer = el;
            } else {
                mp_image_unrefp(&bl->enhancement_layer);
                talloc_free(el);
            }
            mp_pin_in_write(out, MAKE_FRAME(MP_FRAME_VIDEO, bl));
            break;
        }

        case DV_QACT_EMIT_BL: {
            if (act.drain_el)
                drain_all_el(p);
            struct mp_image *bl = take_head(&p->bl_pending, &p->num_bl_pending);
            struct dv_frame_identity bl_id = build_frame_id(p, bl, DV_LAYER_BL);
            struct dv_pair_decision decision = {
                .paired = false,
                .key_kind = DV_PAIR_KEY_NONE,
                .reason_code = act.reason,
                .unified_bl_pts = bl->pts,
                .bl = bl_id,
                .health_flags = bl->dovi_pair_corrupt
                                ? DV_PAIR_HEALTH_BL_CORRUPT
                                : DV_PAIR_HEALTH_BL_VALID,
            };
            bl->dv_pair = decision;
            bl->dv_pair_valid = true;
            mp_image_unrefp(&bl->enhancement_layer);
            MP_VERBOSE(f, "emitting unmatched BL %.6f reason=%s (bl=%d el=%d)\n",
                       bl->pts, dv_pair_reason_name(act.reason),
                       p->num_bl_pending, p->num_el_pending);
            mp_pin_in_write(out, MAKE_FRAME(MP_FRAME_VIDEO, bl));
            break;
        }
        }
    }
}

static void pair_reset(struct mp_filter *f)
{
    struct priv *p = f->priv;
    timer_reset(p);
    dv_pair_queue_ctrl_reset(&p->qctrl);
    while (p->num_bl_pending)
        pop_head(&p->bl_pending, &p->num_bl_pending);
    drain_all_el(p);
    p->bl_eof = false;
    p->el_eof = false;
}

void mp_enhancement_pair_set_context(struct mp_filter *f,
                                     const struct mp_enhancement_pair_context *ctx)
{
    if (!f || !ctx)
        return;
    struct priv *p = f->priv;
    bool epoch_changed = p->pair_ctx.active && ctx->active &&
        (p->pair_ctx.timeline_epoch != ctx->timeline_epoch ||
         p->pair_ctx.stream_group_revision != ctx->stream_group_revision);
    p->pair_ctx = *ctx;
    if (ctx->active && ctx->timeline_epoch != 0)
        p->current_epoch = ctx->timeline_epoch;
    if (epoch_changed)
        pair_reset(f);
}

void mp_enhancement_pair_reinit_hwdec(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (p->el_dec)
        mp_decoder_wrapper_control(p->el_dec, VDCTRL_REINIT, NULL);
    mp_filter_reset(f);
}

static void pair_destroy(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (p->wait_thread_valid) {
        mp_mutex_lock(&p->wait_lock);
        p->wait_stop = true;
        p->wait_deadline = 0;
        p->wait_gen++;
        mp_cond_signal(&p->wait_cond);
        mp_mutex_unlock(&p->wait_lock);
        mp_thread_join(p->wait_thread);
    }
    if (p->wait_initialized) {
        mp_cond_destroy(&p->wait_cond);
        mp_mutex_destroy(&p->wait_lock);
    }
    while (p->num_bl_pending)
        pop_head(&p->bl_pending, &p->num_bl_pending);
    drain_all_el(p);
}

static const struct mp_filter_info pair_filter = {
    .name = "enhancement_pair",
    .priv_size = sizeof(struct priv),
    .process = pair_process,
    .reset = pair_reset,
    .destroy = pair_destroy,
};

struct mp_filter *mp_enhancement_pair_create(struct mp_filter *parent,
                                             struct sh_stream *el_sh)
{
    if (!el_sh)
        return NULL;

    struct mp_filter *f = mp_filter_create(parent, &pair_filter);
    if (!f)
        return NULL;
    mp_filter_add_pin(f, MP_PIN_IN,  "in");
    mp_filter_add_pin(f, MP_PIN_OUT, "out");

    struct priv *p = f->priv;
    dv_pair_queue_ctrl_reset(&p->qctrl);
    p->pair_mode = DV_PAIR_MODE_OFF;
    p->poc_whitelisted = false;
    p->current_epoch = 0;

    p->el_dec = mp_decoder_wrapper_create(f, el_sh);
    if (p->el_dec)
        mp_decoder_wrapper_set_extra_hw_frames(p->el_dec, QUEUE_MAX);
    if (!p->el_dec || !mp_decoder_wrapper_reinit(p->el_dec)) {
        MP_WARN(f, "Failed to set up enhancement-layer decoder; "
                "rendering base layer only.\n");
        talloc_free(f);
        return NULL;
    }
    mp_mutex_init(&p->wait_lock);
    mp_cond_init(&p->wait_cond);
    p->wait_initialized = true;
    if (mp_thread_create(&p->wait_thread, pair_wait_thread, f)) {
        MP_WARN(f, "Could not create EL queue timer; rendering base layer only.\n");
        talloc_free(f);
        return NULL;
    }
    p->wait_thread_valid = true;
    p->el_in = p->el_dec->f->pins[0];
    mp_pin_set_manual_connection_for(p->el_in, f);

    return f;
}
