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

#include "common/common.h"
#include "common/msg.h"
#include "demux/stheader.h"
#include "f_decoder_wrapper.h"
#include "f_enhancement_pair.h"
#include "dovi_pair_identity.h"
#include "filter_internal.h"
#include "video/mp_image.h"
#include "osdep/threads.h"
#include "osdep/timer.h"

// Number of frames hold for matching.
#define QUEUE_MAX MP_ENHANCEMENT_PAIR_QUEUE_MAX
// Full BL queue does not imply EL absence: decoders run asynchronously.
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

    // One passive wakeup timer, armed only when BL backpressure would
    // otherwise force an unmatched frame. Rearm only after a match or reset.
    mp_mutex wait_lock;
    mp_cond wait_cond;
    mp_thread wait_thread;
    bool wait_initialized, wait_thread_valid, wait_stop;
    enum dovi_pair_wait_budget wait_budget;
    int64_t wait_deadline;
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
        if (mp_time_ns() < p->wait_deadline) {
            mp_cond_timedwait_until(&p->wait_cond, &p->wait_lock,
                                    p->wait_deadline);
            continue;
        }
        p->wait_deadline = 0;
        dovi_pair_wait_timeout(&p->wait_budget);
        mp_mutex_unlock(&p->wait_lock);
        mp_filter_wakeup(f);
        mp_mutex_lock(&p->wait_lock);
    }
    mp_mutex_unlock(&p->wait_lock);
    MP_THREAD_RETURN();
}

static void recover_wait_budget(struct priv *p)
{
    if (!p->wait_thread_valid)
        return;
    mp_mutex_lock(&p->wait_lock);
    p->wait_deadline = 0;
    dovi_pair_wait_recover(&p->wait_budget);
    mp_cond_signal(&p->wait_cond);
    mp_mutex_unlock(&p->wait_lock);
}

static bool wait_for_el_expired(struct priv *p)
{
    if (!p->wait_thread_valid)
        return true;
    mp_mutex_lock(&p->wait_lock);
    bool expired = p->wait_budget == DOVI_WAIT_EXHAUSTED;
    if (dovi_pair_wait_arm(&p->wait_budget)) {
        p->wait_deadline = mp_time_ns_add(mp_time_ns(), EL_QUEUE_WAIT_SEC);
        mp_cond_signal(&p->wait_cond);
    }
    mp_mutex_unlock(&p->wait_lock);
    return expired;
}

static struct dovi_pair_identity image_identity(struct mp_image *img)
{
    return (struct dovi_pair_identity) {
        .au = img->dovi_au_id,
        .pts = img->dovi_pair_pts,
        .split_au = img->dovi_split_au,
        .pts_valid = img->dovi_pair_pts_valid,
        .corrupt = img->dovi_pair_corrupt,
    };
}

static bool matches(struct mp_image *bl, struct mp_image *el)
{
    return dovi_pair_matches(image_identity(bl), image_identity(el));
}

// Pull available frames from `pin` into `queue` until either no data is
// ready or the queue is full. Sets *eof if the upstream signaled EOF.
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

// Downstream code expects the DV RPU and the related color/repr/HDR fields on
// the BL frame. In dual-track sources these are carried on the EL stream, so
// mirror them onto the BL here. This keeps DV bookkeeping local.
static void inherit_dovi_from_el(struct mp_image *bl, struct mp_image *el)
{
    if (bl->params.no_dovi || bl->dovi || !el->dovi)
        return;
    bl->dovi = av_buffer_ref(el->dovi);
    if (!bl->dovi)
        return;
    bl->params.repr.dovi = (void *)bl->dovi->data;
    bl->params.repr.sys = el->params.repr.sys;
    bl->params.color.primaries = el->params.color.primaries;
    bl->params.color.transfer = el->params.color.transfer;
    bl->params.color.hdr.min_luma = el->params.color.hdr.min_luma;
    bl->params.color.hdr.max_luma = el->params.color.hdr.max_luma;
    bl->params.color.hdr.max_pq_y = el->params.color.hdr.max_pq_y;
    bl->params.color.hdr.avg_pq_y = el->params.color.hdr.avg_pq_y;
}

static void pair_process(struct mp_filter *f)
{
    struct priv *p = f->priv;
    struct mp_pin *in = f->ppins[0];
    struct mp_pin *out = f->ppins[1];

    drain_pin(f, in, &p->bl_pending, &p->num_bl_pending, &p->bl_eof);
    drain_pin(f, p->el_in, &p->el_pending, &p->num_el_pending, &p->el_eof);

    while (mp_pin_in_needs_data(out)) {
        if (p->num_bl_pending == 0) {
            if (p->bl_eof) {
                while (p->num_el_pending)
                    pop_head(&p->el_pending, &p->num_el_pending);
                mp_pin_in_write(out, MP_EOF_FRAME);
            }
            return;
        }

        struct mp_image *bl = p->bl_pending[0];
        // Search by exact AU identity (split stream) or valid decoded PTS
        // (separate tracks). AU numbers are in decode order, not display order:
        // never use numeric AU order to discard frames when B frames reorder.
        int match = -1;
        int num_matches = 0;
        for (int i = 0; i < p->num_el_pending; i++) {
            if (matches(bl, p->el_pending[i])) {
                match = i;
                num_matches++;
            }
        }
        if (num_matches == 1) {
            // Avoid known ambiguous duplicate timestamp/AU matches.
            for (int i = 1; i < p->num_bl_pending; i++)
                if (matches(p->bl_pending[i], p->el_pending[match]))
                    num_matches++;
        }
        if (num_matches == 1) {
            recover_wait_budget(p);
            struct mp_image *el = p->el_pending[match];
            MP_TARRAY_REMOVE_AT(p->el_pending, p->num_el_pending, match);
            take_head(&p->bl_pending, &p->num_bl_pending);
            MP_VERBOSE(f, "associated BL/EL au=%" PRIu64 "/%" PRIu64 " pts=%.6f/%.6f\n",
                       bl->dovi_au_id, el->dovi_au_id, bl->pts, el->pts);
            inherit_dovi_from_el(bl, el);
            if (bl->params.no_enhancement_layer) {
                talloc_free(el);
            } else {
                bl->enhancement_layer = el;
            }
            mp_pin_in_write(out, MAKE_FRAME(MP_FRAME_VIDEO, bl));
            continue;
        }

        // Drop invalid/known stale EL. Only real timestamps can establish
        // display order; AU identities alone are insufficient for ordering.
        if (p->num_el_pending) {
            struct mp_image *el = p->el_pending[0];
            if (el->dovi_pair_corrupt ||
                (el->dovi_pair_pts_valid && bl->dovi_pair_pts_valid &&
                 el->dovi_pair_pts < bl->dovi_pair_pts - DOVI_PAIR_PTS_TOLERANCE)) {
                pop_head(&p->el_pending, &p->num_el_pending);
                continue;
            }
        }

        // Splitter explicitly knows whether this AU yielded EL data. If so,
        // do not abandon it merely because the independent EL decoder was
        // slower. The full-queue timer guarantees progress without busy waiting
        // even when demux/decode cannot deliver the expected EL. A timed out
        // episode stays BL-only (still processing incoming EL and attempting
        // exact matches) until a successful pair or seek/reset; never incur
        // the same full timeout for every frame of a damaged region.
        bool no_split_el = bl->dovi_split_au && bl->dovi_au_id &&
                           !bl->dovi_el_expected;
        bool give_up = p->el_eof || bl->dovi_pair_corrupt || no_split_el ||
                       p->num_el_pending >= QUEUE_MAX;
        if (!give_up && p->num_bl_pending >= QUEUE_MAX)
            give_up = wait_for_el_expired(p);
        if (!give_up)
            return;

        MP_VERBOSE(f, "emitting unmatched BL %.6f (bl_pending=%d el_pending=%d)\n",
                   bl->pts, p->num_bl_pending, p->num_el_pending);
        if (p->num_el_pending >= QUEUE_MAX)
            pop_head(&p->el_pending, &p->num_el_pending);
        take_head(&p->bl_pending, &p->num_bl_pending);
        bl->enhancement_layer = NULL;
        mp_pin_in_write(out, MAKE_FRAME(MP_FRAME_VIDEO, bl));
    }
}

static void pair_reset(struct mp_filter *f)
{
    struct priv *p = f->priv;
    recover_wait_budget(p);
    while (p->num_bl_pending)
        pop_head(&p->bl_pending, &p->num_bl_pending);
    while (p->num_el_pending)
        pop_head(&p->el_pending, &p->num_el_pending);
    p->bl_eof = false;
    p->el_eof = false;
}

void mp_enhancement_pair_reinit_hwdec(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (p->el_dec)
        mp_decoder_wrapper_control(p->el_dec, VDCTRL_REINIT, NULL);
    // Clear paired queues and the async EL decoder's pending output.
    // The caller seeks both streams to the same position.
    mp_filter_reset(f);
}

static void pair_destroy(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (p->wait_thread_valid) {
        mp_mutex_lock(&p->wait_lock);
        p->wait_stop = true;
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
    while (p->num_el_pending)
        pop_head(&p->el_pending, &p->num_el_pending);
    // el_dec->f is a child filter, freed by the framework after this returns.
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
