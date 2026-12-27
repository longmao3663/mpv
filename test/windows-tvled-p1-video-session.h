// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>
#include <d3d11.h>
#ifdef __cplusplus
extern "C" {
#endif
struct AVFrame;
enum p1_video_status { P1_EOF, P1_STOP, P1_SEEK, P1_REJECT, P1_IO_TIMEOUT };
enum p1_video_action { P1_CONTINUE=0, P1_REQUEST_STOP=1, P1_REQUEST_SEEK=2, P1_SINK_ERROR=3 };
struct p1_video_request {
    const char *local_path;
    ID3D11Device *device; // strict D3D11VA both layers; use the rendering device
    int64_t seek_us; // relative to BL stream start, 0 means start
    unsigned epoch, io_timeout_ms; // timeout per blocking operation, not movie lifetime
    void *opaque;
    int (*poll)(void *); // nonblocking, any thread; STOP or SEEK cancels I/O
    int (*pair)(void *,unsigned epoch,struct AVFrame *,struct AVFrame *,
                int64_t absolute_pts_us,int64_t media_us); // synchronous, borrowed until return
};
struct p1_video_receipt {
    uint64_t pairs,preroll,bl_packets,el_packets;
    int64_t first_us,last_us;
    unsigned bl_queue_peak,el_queue_peak,bl_ledger_peak,el_ledger_peak;
    int line,averror;
};
enum p1_video_status p1_video_run(const struct p1_video_request *,struct p1_video_receipt *);
#ifdef __cplusplus
}
#endif
