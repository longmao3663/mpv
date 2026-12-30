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

#include <limits.h>
#include <string.h>
#include <stdatomic.h>

#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>

#include "common/av_common.h"
#include "common/common.h"
#include "common/msg.h"
#include "demux.h"
#include "demux/packet.h"
#include "demux/packet_pool.h"
#include "demux/stheader.h"
#include "dovi_split.h"
#include "mpv_talloc.h"
#include "video/dv_core/identity.h"

// Never reuse an AU or source-segment identity on seek, decoder re-init or stream change.
static atomic_uint_fast64_t next_au = 1;
static atomic_uint_fast64_t next_segment = 1;

struct poc_reader {
    AVCodecParserContext *pc;
    AVCodecContext *cc;
    int nal_length_size;
};

static void poc_reader_close(struct poc_reader *r)
{
    if (r->pc)
        av_parser_close(r->pc);
    r->pc = NULL;
    avcodec_free_context(&r->cc);
    r->nal_length_size = 0;
}

static int hvcc_nal_length_size(const uint8_t *data, int size)
{
    if (size >= 23 && data[0] == 1 &&
        !(data[0] == 0 && data[1] == 0 && data[2] == 1) &&
        !(data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1))
        return (data[21] & 3) + 1;
    return 0;
}

static bool poc_reader_open(struct poc_reader *r, const AVCodecParameters *par)
{
    if (!par || par->codec_id != AV_CODEC_ID_HEVC)
        return false;
    r->cc = avcodec_alloc_context3(NULL);
    r->pc = av_parser_init(AV_CODEC_ID_HEVC);
    if (!r->cc || !r->pc || avcodec_parameters_to_context(r->cc, par) < 0) {
        poc_reader_close(r);
        return false;
    }
    r->pc->flags |= PARSER_FLAG_COMPLETE_FRAMES;
    r->nal_length_size = hvcc_nal_length_size(par->extradata, par->extradata_size);
    return true;
}

static struct dv_poc_sample poc_reader_parse(struct poc_reader *r,
                                             const uint8_t *src, size_t len)
{
    struct dv_poc_sample out = { .poc = DV_POC_INVALID };
    if (!src || len == 0)
        return out;

    bool is_idr = false, is_irap = false, is_cra = false, nonzero_layer = false;
    uint8_t nal_type = 0;
    dv_hevc_inspect_au(src, len, r ? r->nal_length_size : 0,
                       &is_idr, &is_irap, &is_cra, &nonzero_layer, &nal_type);
    out.is_idr = is_idr;
    out.is_irap = is_irap;
    out.is_cra = is_cra;
    out.nonzero_layer = nonzero_layer;
    out.nal_type = nal_type;

    if (!r || !r->pc || !r->cc || nonzero_layer ||
        len > (size_t)(INT_MAX - AV_INPUT_BUFFER_PADDING_SIZE))
        return out;

    uint8_t *buf = av_mallocz(len + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!buf)
        return out;
    memcpy(buf, src, len);
    uint8_t *pout = NULL;
    int pout_size = 0;
    r->pc->output_picture_number = INT_MIN;
    r->pc->key_frame = -1;
    int used = av_parser_parse2(r->pc, r->cc, &pout, &pout_size, buf, (int)len,
                                AV_NOPTS_VALUE, AV_NOPTS_VALUE, -1);
    if (used == (int)len && pout && pout_size > 0 &&
        r->pc->output_picture_number != INT_MIN &&
        r->pc->key_frame >= 0) {
        out.poc = r->pc->output_picture_number;
        out.ok = true;
        out.param_sets_ok = true;
    }
    av_free(buf);
    return out;
}

struct mp_dovi_split {
    struct mp_log *log;
    struct demuxer *demuxer;
    struct sh_stream *bl;
    struct sh_stream *el;
    AVBSFContext *bsf;
    AVPacket *staging;

    uint64_t source_segment;
    struct poc_reader bl_reader;
    struct poc_reader el_reader;
    struct dv_poc_tracker bl_poc;
    struct dv_poc_tracker el_poc;
    struct dv_poc_aligner aligner;
};

static void mp_dovi_split_destructor(void *p)
{
    struct mp_dovi_split *s = p;
    poc_reader_close(&s->bl_reader);
    poc_reader_close(&s->el_reader);
    av_packet_free(&s->staging);
    av_bsf_free(&s->bsf);
}

static void init_source_tag(struct dv_source_picture_tag *tag,
                            enum dv_layer_role role,
                            uint64_t segment, uint64_t au_id,
                            const struct demux_packet *dp,
                            AVRational tb, bool el_expected,
                            bool pts_mirrored,
                            const struct dv_poc_sample *sample,
                            bool pos_valid, int64_t pos,
                            uint64_t anchor_rev, uint32_t err_bits)
{
    memset(tag, 0, sizeof(*tag));
    tag->magic = DV_SOURCE_PICTURE_TAG_MAGIC;
    tag->version = DV_SOURCE_PICTURE_TAG_VERSION;
    tag->layer_role = (uint8_t)role;
    tag->source_segment = segment;
    tag->au_id = au_id;
    tag->timebase_num = tb.num;
    tag->timebase_den = tb.den;
    tag->raw_pts = (dp && dp->pts != MP_NOPTS_VALUE && tb.num > 0 && tb.den > 0)
                   ? mp_pts_to_av(dp->pts, &tb) : DV_RAW_PTS_INVALID;
    tag->poc = sample && sample->ok ? sample->poc : DV_POC_INVALID;
    tag->position = pos_valid ? pos : 0;
    tag->nal_type = sample ? sample->nal_type : 0;
    tag->anchor_rev = anchor_rev;
    tag->error_bits = err_bits;
    tag->flags = DV_ID_VALID | DV_ID_SPLIT_AU;
    if (el_expected)
        tag->flags |= DV_ID_EL_EXPECTED;
    if (tag->raw_pts != DV_RAW_PTS_INVALID)
        tag->flags |= DV_ID_PTS_VALID;
    if (pts_mirrored)
        tag->flags |= DV_ID_PTS_MIRRORED;
    if (sample) {
        if (pos_valid && sample->ok)
            tag->flags |= DV_ID_POC_VALID;
        if (sample->is_idr)
            tag->flags |= DV_ID_IS_IDR;
        if (sample->is_irap)
            tag->flags |= DV_ID_IS_IRAP;
        if (sample->nonzero_layer) {
            tag->flags |= DV_ID_NONZERO_LAYER;
            tag->error_bits |= DV_SRC_ERR_NONZERO_LAYER;
        }
        if (!sample->ok)
            tag->error_bits |= DV_SRC_ERR_PARSE_FAIL;
    }
    if (err_bits & (DV_SRC_ERR_BSF_MISMATCH | DV_SRC_ERR_PKT_CORRUPT))
        tag->flags |= DV_ID_CORRUPT;
}

struct mp_dovi_split *mp_dovi_split_create(struct demuxer *demuxer,
                                           struct sh_stream *bl)
{
    if (!bl || bl->type != STREAM_VIDEO || !bl->codec ||
        !bl->codec->codec || strcmp(bl->codec->codec, "hevc") != 0)
        return NULL;

    const AVBitStreamFilter *def = av_bsf_get_by_name("dovi_split");
    if (!def) {
        MP_WARN(demuxer, "Dolby Vision EL: 'dovi_split' BSF not available in "
                         "libavcodec; rendering base layer only.\n");
        return NULL;
    }

    struct mp_dovi_split *s = talloc_zero(demuxer, struct mp_dovi_split);
    talloc_set_destructor(s, mp_dovi_split_destructor);
    s->log = demuxer->log;
    s->demuxer = demuxer;
    s->bl = bl;
    s->source_segment = atomic_fetch_add_explicit(&next_segment, 1, memory_order_relaxed);
    dv_poc_tracker_reset(&s->bl_poc);
    dv_poc_tracker_reset(&s->el_poc);
    dv_poc_aligner_reset(&s->aligner);

    s->staging = av_packet_alloc();
    if (!s->staging)
        goto fail;

    int ret = av_bsf_alloc(def, &s->bsf);
    if (ret < 0)
        goto fail;

    AVCodecParameters *par = mp_codec_params_to_av(bl->codec);
    if (!par)
        goto fail;
    ret = avcodec_parameters_copy(s->bsf->par_in, par);
    avcodec_parameters_free(&par);
    if (ret < 0)
        goto fail;
    s->bsf->time_base_in = mp_get_codec_timebase(bl->codec);

    if (av_opt_set(s->bsf, "mode", "el", AV_OPT_SEARCH_CHILDREN) < 0)
        goto fail;
    if (av_bsf_init(s->bsf) < 0)
        goto fail;

    /* Separate HEVC parsers for BL (par_in) and EL (par_out); non-fatal if unavailable. */
    poc_reader_open(&s->bl_reader, s->bsf->par_in);
    poc_reader_open(&s->el_reader, s->bsf->par_out);

    const AVCodecParameters *par_out = s->bsf->par_out;

    // Allocate the virtual EL sh_stream.
    struct sh_stream *el = demux_alloc_sh_stream(STREAM_VIDEO);
    el->codec->codec = "hevc";
    el->codec->native_tb_num = bl->codec->native_tb_num;
    el->codec->native_tb_den = bl->codec->native_tb_den;
    el->codec->fps = bl->codec->fps;
    el->codec->disp_w = par_out->width;
    el->codec->disp_h = par_out->height;
    if (par_out->extradata_size > 0) {
        el->codec->extradata = talloc_memdup(el->codec, par_out->extradata,
                                             par_out->extradata_size);
        el->codec->extradata_size = par_out->extradata_size;
    }
    for (int i = 0; i < par_out->nb_coded_side_data; i++) {
        const AVPacketSideData *sd = &par_out->coded_side_data[i];
        if (sd->type != AV_PKT_DATA_DOVI_CONF ||
            sd->size < sizeof(AVDOVIDecoderConfigurationRecord))
            continue;
        const AVDOVIDecoderConfigurationRecord *cfg = (const void *)sd->data;
        el->codec->dovi = true;
        el->codec->dv_profile = cfg->dv_profile;
        el->codec->dv_level = cfg->dv_level;
        el->codec->dv_el_present = cfg->el_present_flag;
        break;
    }
    el->title = talloc_strdup(el, "Dolby Vision enhancement layer");
    el->dependent_track = true;

    demux_add_sh_stream(demuxer, el);
    s->el = el;
    bl->codec->dovi_split_au = true;
    el->codec->dovi_split_au = true;

    // Bind BL and EL into a sh_stream_group.
    struct sh_stream_group *group = talloc_zero(bl, struct sh_stream_group);
    MP_TARRAY_APPEND(group, group->members, group->num_members, bl);
    MP_TARRAY_APPEND(group, group->members, group->num_members, el);
    bl->group = group;
    el->group = group;

    MP_VERBOSE(demuxer, "Dolby Vision Profile 7 splitter: BL stream %d, "
               "virtual EL stream %d (dependent_track, segment=%" PRIu64 ").\n",
               bl->index, el->index, s->source_segment);
    return s;

fail:
    talloc_free(s);
    return NULL;
}

void mp_dovi_split_reset(struct mp_dovi_split *s)
{
    if (!s || !s->bsf)
        return;
    av_packet_unref(s->staging);
    av_bsf_flush(s->bsf);
    poc_reader_close(&s->bl_reader);
    poc_reader_close(&s->el_reader);
    poc_reader_open(&s->bl_reader, s->bsf->par_in);
    poc_reader_open(&s->el_reader, s->bsf->par_out);
    s->source_segment = atomic_fetch_add_explicit(&next_segment, 1, memory_order_relaxed);
    dv_poc_tracker_reset(&s->bl_poc);
    dv_poc_tracker_reset(&s->el_poc);
    dv_poc_aligner_reset(&s->aligner);
}

struct sh_stream *mp_dovi_split_el_stream(struct mp_dovi_split *s)
{
    return s ? s->el : NULL;
}

struct demux_packet *mp_dovi_split_dispatch(struct mp_dovi_split *s,
                                            struct demux_packet *bl_dp)
{
    if (!s || !s->bsf || !bl_dp || !bl_dp->buffer || bl_dp->len <= 0)
        return NULL;

    // av_bsf_send_packet takes ownership of the packet's buffer, so copy it,
    // to not steal it from caller.
    bl_dp->dovi_au_id = atomic_fetch_add_explicit(&next_au, 1, memory_order_relaxed);
    bl_dp->dovi_el_expected = false;

    AVRational tb = mp_get_codec_timebase(s->bl->codec);
    bool pkt_corrupt = bl_dp->avpacket &&
                       (bl_dp->avpacket->flags & AV_PKT_FLAG_CORRUPT);
    struct dv_poc_sample bl_sample = poc_reader_parse(&s->bl_reader, bl_dp->buffer, bl_dp->len);
    int64_t bl_pos = 0;
    bool bl_pos_ok = dv_poc_tracker_push(&s->bl_poc, &bl_sample, &bl_pos);

    uint32_t bl_err = pkt_corrupt ? DV_SRC_ERR_PKT_CORRUPT : 0;
    init_source_tag(&bl_dp->dv_src_tag, DV_LAYER_BL, s->source_segment,
                    bl_dp->dovi_au_id, bl_dp, tb, false, false,
                    &bl_sample, bl_pos_ok, bl_pos, s->aligner.anchor_rev, bl_err);

    AVPacket *copy = av_packet_alloc();
    if (!copy)
        return NULL;
    int ret = av_new_packet(copy, bl_dp->len);
    if (ret < 0) {
        av_packet_free(&copy);
        return NULL;
    }
    memcpy(copy->data, bl_dp->buffer, bl_dp->len);
    copy->flags = bl_dp->keyframe ? AV_PKT_FLAG_KEY : 0;
    if (bl_dp->avpacket)
        copy->flags |= bl_dp->avpacket->flags & AV_PKT_FLAG_CORRUPT;
    /* Keep the original 8-byte BSF correlation opaque_ref verbatim. */
    copy->opaque_ref = av_buffer_alloc(sizeof(bl_dp->dovi_au_id));
    if (!copy->opaque_ref) {
        av_packet_free(&copy);
        return NULL;
    }
    memcpy(copy->opaque_ref->data, &bl_dp->dovi_au_id, sizeof(bl_dp->dovi_au_id));

    ret = av_bsf_send_packet(s->bsf, copy);
    av_packet_free(&copy);
    if (ret < 0) {
        MP_VERBOSE(s->demuxer, "dovi_split: BSF send failed: %s\n",
                   mp_strerror(AVUNERROR(ret)));
        return NULL;
    }

    ret = av_bsf_receive_packet(s->bsf, s->staging);
    if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
        // No EL NALs in this AU, nothing to emit.
        return NULL;
    }
    if (ret < 0) {
        MP_VERBOSE(s->demuxer, "dovi_split: BSF receive failed: %s; flushing.\n",
                   mp_strerror(AVUNERROR(ret)));
        av_bsf_flush(s->bsf);
        return NULL;
    }

    // The current BSF returns the props of the input AU. Never label a
    // delayed/unidentified output as belonging to this BL packet.
    if (!s->staging->opaque_ref ||
        s->staging->opaque_ref->size != sizeof(bl_dp->dovi_au_id) ||
        memcmp(s->staging->opaque_ref->data, &bl_dp->dovi_au_id,
               sizeof(bl_dp->dovi_au_id)) != 0) {
        bl_dp->dv_src_tag.error_bits |= DV_SRC_ERR_BSF_MISMATCH;
        av_packet_unref(s->staging);
        av_bsf_flush(s->bsf);
        return NULL;
    }

    struct demux_packet *dp =
        new_demux_packet_from_avpacket(s->demuxer->packet_pool, s->staging);
    if (dp) {
        struct dv_poc_sample el_sample =
            poc_reader_parse(&s->el_reader, dp->buffer, dp->len);
        int64_t el_pos = 0;
        bool el_pos_ok = dv_poc_tracker_push(&s->el_poc, &el_sample, &el_pos);

        if (bl_pos_ok && el_pos_ok) {
            dv_poc_aligner_anchor(&s->aligner,
                                  bl_pos, bl_sample.is_idr, bl_sample.param_sets_ok,
                                  el_pos, el_sample.is_idr, el_sample.param_sets_ok,
                                  true, !pkt_corrupt,
                                  bl_sample.is_cra || el_sample.is_cra);
            bl_dp->dv_src_tag.anchor_rev = s->aligner.anchor_rev;
        }

        // Mirror the BL packet's timing for container continuity, but mark it
        // explicitly as PTS_MIRRORED so nothing mistakes it for an independent clock.
        dp->dovi_au_id = bl_dp->dovi_au_id;
        bl_dp->dovi_el_expected = true;
        bl_dp->dv_src_tag.flags |= DV_ID_EL_EXPECTED;
        dp->dovi_el_expected = true;
        dp->pts = bl_dp->pts;
        dp->dts = bl_dp->dts;
        dp->duration = bl_dp->duration;
        /* Use EL's own keyframe evidence instead of blindly inheriting BL's KEY flag. */
        dp->keyframe = el_sample.nal_type ? el_sample.is_idr : false;
        dp->stream = s->el->index;

        uint32_t el_err = (dp->avpacket && (dp->avpacket->flags & AV_PKT_FLAG_CORRUPT))
                          ? DV_SRC_ERR_PKT_CORRUPT : 0;
        init_source_tag(&dp->dv_src_tag, DV_LAYER_EL, s->source_segment,
                        dp->dovi_au_id, dp, tb, true, true,
                        &el_sample, el_pos_ok, el_pos,
                        s->aligner.anchor_rev, el_err);
    }
    av_packet_unref(s->staging);
    return dp;
}
