/* SPDX-License-Identifier: GPL-2.0-or-later
 * Pure, fail-closed TV-led lease state machine. No Windows or display calls.
 * Only the experiment uses it. A stopped lease is never restarted.
 */
#ifndef MP_TVLED_LEASE_H
#define MP_TVLED_LEASE_H
#include <stdbool.h>
#include <stdint.h>

/* Public Windows SDK GET_ADVANCED_COLOR_INFO_2 flags; only the reported
 * desktop path is evaluated here, not the independent NVIDIA signal mode. */
static inline bool tvled_sdr_rgb8(uint32_t flags,uint32_t mode,
                                 uint32_t encoding,uint32_t bpc)
{
    const uint32_t forbidden=(1u<<1)|(1u<<3)|(1u<<5)|(1u<<7);
    return !(flags&forbidden)&&mode==0&&encoding==0&&bpc==8;
}
static inline bool tvled_rect_exact(int64_t left,int64_t top,
    int64_t right,int64_t bottom,int64_t target_x,int64_t target_y,
    uint32_t width,uint32_t height)
{
    return width&&height&&left==target_x&&top==target_y&&
        right==target_x+(int64_t)width&&bottom==target_y+(int64_t)height;
}
enum tvled_phase { TVLED_NEW, TVLED_PREPARING, TVLED_READY, TVLED_ACTIVE,
                   TVLED_STOPPING, TVLED_CLOSED };
enum tvled_reason { TVLED_NONE, TVLED_NORMAL, TVLED_USER_STOP,
    TVLED_FULLSCREEN, TVLED_FOCUS, TVLED_GEOMETRY, TVLED_TOPOLOGY,
    TVLED_TRANSPORT, TVLED_OCCLUDED, TVLED_DEVICE_REMOVED, TVLED_STALE,
    TVLED_FRAME, TVLED_LEASE, TVLED_IPC, TVLED_RENDER };
struct tvled_lease {
    enum tvled_phase phase;
    enum tvled_reason reason;
    bool ready_sent, pending, presented, stop_announced;
    uint64_t generation, epoch, picture;
    int64_t pts;
    uint64_t next_epoch, next_picture;
    int64_t next_pts;
};
static inline const char *tvled_reason_name(enum tvled_reason r)
{
    static const char *const text[] = {"RENDER", "NORMAL", "USER_STOP",
        "FULLSCREEN", "FOCUS", "GEOMETRY", "TOPOLOGY", "TRANSPORT",
        "OCCLUDED", "DEVICE_REMOVED", "STALE", "FRAME", "LEASE", "IPC", "RENDER"};
    return (unsigned)r < sizeof(text)/sizeof(text[0]) ? text[r] : "RENDER";
}
static inline bool tvled_stop(struct tvled_lease *s, enum tvled_reason r)
{
    if (s->phase < TVLED_STOPPING) {
        s->phase = TVLED_STOPPING;
        s->reason = r;
        s->pending = s->presented = false;
    }
    return false;
}
// Latch before IPC, including failed sends: no retry/late PLAY for this epoch.
static inline bool tvled_claim_stop_notice(struct tvled_lease *s) {
    if (!s->ready_sent || s->phase != TVLED_STOPPING || s->stop_announced)
        return false;
    s->stop_announced = true;
    return true;
}
static inline bool tvled_prepare(struct tvled_lease *s, uint64_t generation)
{
    if (s->phase != TVLED_NEW || !generation)
        return tvled_stop(s, TVLED_STALE);
    s->phase = TVLED_PREPARING;
    s->generation = generation;
    return true;
}
static inline bool tvled_ready(struct tvled_lease *s, enum tvled_reason check)
{
    if (s->phase != TVLED_PREPARING)
        return tvled_stop(s, TVLED_STALE);
    if (check != TVLED_NONE)
        return tvled_stop(s, check);
    // The supervisor may start signaling as soon as READY reaches its pipe.
    s->ready_sent = true;
    s->phase = TVLED_READY;
    return true;
}
static inline bool tvled_activate(struct tvled_lease *s, bool play,
                                  enum tvled_reason check)
{
    if (s->phase != TVLED_READY || !play)
        return tvled_stop(s, TVLED_IPC);
    if (check != TVLED_NONE)
        return tvled_stop(s, check);
    s->phase = TVLED_ACTIVE;
    return true;
}
static inline bool tvled_frame_begin(struct tvled_lease *s,
    uint64_t generation, uint64_t epoch, uint64_t picture, int64_t pts,
    bool bound_metadata, enum tvled_reason check)
{
    if (s->phase != TVLED_ACTIVE || s->pending || generation != s->generation)
        return tvled_stop(s, TVLED_STALE);
    if (check != TVLED_NONE)
        return tvled_stop(s, check);
    if (!bound_metadata || !epoch || !picture ||
        (epoch == s->epoch && (s->picture == UINT64_MAX ||
          picture != s->picture+1 || pts <= s->pts)) ||
        (epoch != s->epoch && (epoch <= s->epoch || picture != 1)))
        return tvled_stop(s, TVLED_FRAME);
    s->next_epoch=epoch; s->next_picture=picture; s->next_pts=pts;
    s->pending=true; s->presented=false;
    return true;
}
static inline bool tvled_frame_presented(struct tvled_lease *s, bool acknowledged,
                                        enum tvled_reason check)
{
    if (s->phase != TVLED_ACTIVE || !s->pending || s->presented)
        return tvled_stop(s, TVLED_STALE);
    if (!acknowledged)
        return tvled_stop(s,check == TVLED_NONE ? TVLED_RENDER : check);
    if (check != TVLED_NONE)
        return tvled_stop(s,check);
    s->presented=true;
    return true;
}
static inline bool tvled_frame_commit(struct tvled_lease *s)
{
    if (s->phase != TVLED_ACTIVE || !s->pending || !s->presented)
        return tvled_stop(s, TVLED_STALE);
    s->epoch=s->next_epoch; s->picture=s->next_picture; s->pts=s->next_pts;
    s->pending=s->presented=false;
    return true;
}
// The owner must quiesce first. No new lease on this object, even after ACK.
static inline bool tvled_close(struct tvled_lease *s, bool disarmed)
{
    if(s->phase != TVLED_STOPPING)
        return tvled_stop(s,TVLED_STALE);
    if(s->ready_sent && !disarmed) {
        s->phase=TVLED_CLOSED;
        return false;
    }
    s->phase=TVLED_CLOSED;
    return true;
}
#endif
