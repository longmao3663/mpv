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

#pragma once

#include "filter.h"

struct sh_stream;

// Maximum number of decoded frames the pairing filter retains while matching.
#define MP_ENHANCEMENT_PAIR_QUEUE_MAX 8

// Enhancement-layer pairing filter.
//
// Reads base-layer (BL) mp_image frames from its input pin, decodes the
// enhancement-layer (EL) stream `el_sh` via an internal mp_decoder_wrapper,
// and attaches each decoded EL frame as `mpi->enhancement_layer` of the BL
// frame with the matching split-AU identity, or valid decoded PTS for
// independent tracks. Unmatched BL frames are forwarded unchanged
// (BL-only fallback).
//
// `el_sh` must be a dependent sibling of the BL stream via sh_stream_group,
// it is auto-selected by the demuxer when the BL is selected.
//
// 1 input pin (BL frames), 1 output pin (paired BL frames). Returns NULL
// on init failure. The caller should fall back to BL-only rendering.
// REV-008: authoritative session/timeline/stream-group context supplied by
// loadfile/output_chain instead of hardcoded timeline_epoch=1, group_rev=0.
struct mp_enhancement_pair_context {
    uint64_t session_id;
    uint64_t timeline_epoch;
    uint64_t source_segment;
    uint64_t stream_group_revision;
    bool active;
};

struct mp_filter *mp_enhancement_pair_create(struct mp_filter *parent,
                                             struct sh_stream *el_sh);

// Bind/update authoritative dynamic stream group context on an active pair filter.
void mp_enhancement_pair_set_context(struct mp_filter *f,
                                     const struct mp_enhancement_pair_context *ctx);

// Apply updated global hwdec preference to the EL decoder as well as BL.
void mp_enhancement_pair_reinit_hwdec(struct mp_filter *f);
