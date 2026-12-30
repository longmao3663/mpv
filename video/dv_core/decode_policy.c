/*
 * Dual-layer independent decode policy, surface pool accounting,
 * and single-layer fault recovery (03 §3.8 / P4D / P4-08).
 */
#include "video/dv_core/decode_policy.h"

#include <string.h>

static void resolve_single_layer(struct dv_layer_decode_state *layer,
                                 enum dv_decode_pref req,
                                 const struct dv_layer_decode_caps *caps)
{
    layer->requested = req;
    layer->reason = NULL;

    bool can_native = caps && caps->d3d11va_supported &&
                      caps->surface_budget_ok && caps->format_and_crop_ok &&
                      caps->same_device_sync_ok;
    bool can_copy = caps && caps->d3d11va_copy_supported &&
                    caps->format_and_crop_ok;

    switch (req) {
    case DV_DEC_PREF_SOFTWARE:
        layer->actual = DV_ACTUAL_DEC_SOFTWARE;
        layer->transfer = DV_XFER_CPU;
        break;

    case DV_DEC_PREF_D3D11VA:
        if (can_native) {
            layer->actual = DV_ACTUAL_DEC_D3D11VA;
            layer->transfer = DV_XFER_NATIVE_SURFACE;
        } else if (can_copy) {
            layer->actual = DV_ACTUAL_DEC_D3D11VA_COPY;
            layer->transfer = DV_XFER_COPYBACK;
            layer->reason = (caps && !caps->surface_budget_ok)
                ? "surface_budget_exhausted_fallback_copyback"
                : "native_surface_unavailable_fallback_copyback";
        } else {
            /* Never report user preference as actual hwdec when unavailable. */
            layer->actual = DV_ACTUAL_DEC_SOFTWARE;
            layer->transfer = DV_XFER_CPU;
            layer->reason = "hwdec_unavailable_fallback_software";
        }
        break;

    case DV_DEC_PREF_D3D11VA_COPY:
        if (can_copy) {
            layer->actual = DV_ACTUAL_DEC_D3D11VA_COPY;
            layer->transfer = DV_XFER_COPYBACK;
        } else {
            layer->actual = DV_ACTUAL_DEC_SOFTWARE;
            layer->transfer = DV_XFER_CPU;
            layer->reason = "copyback_unavailable_fallback_software";
        }
        break;

    case DV_DEC_PREF_AUTO:
    default:
        if (can_native) {
            layer->actual = DV_ACTUAL_DEC_D3D11VA;
            layer->transfer = DV_XFER_NATIVE_SURFACE;
        } else if (can_copy) {
            layer->actual = DV_ACTUAL_DEC_D3D11VA_COPY;
            layer->transfer = DV_XFER_COPYBACK;
        } else {
            layer->actual = DV_ACTUAL_DEC_SOFTWARE;
            layer->transfer = DV_XFER_CPU;
        }
        break;
    }
}

void dv_dual_decode_init(struct dv_dual_decode_state *st)
{
    if (!st)
        return;
    memset(st, 0, sizeof(*st));
    st->bl.actual = DV_ACTUAL_DEC_UNKNOWN;
    st->bl.transfer = DV_XFER_UNKNOWN;
    st->bl.decode_gen = 1;
    st->el.actual = DV_ACTUAL_DEC_NONE;
    st->el.transfer = DV_XFER_NONE;
    st->el.decode_gen = 1;
}

void dv_dual_decode_plan(struct dv_dual_decode_state *st,
                         enum dv_decode_pref bl_req,
                         enum dv_decode_pref el_req,
                         bool el_present,
                         const struct dv_layer_decode_caps *bl_caps,
                         const struct dv_layer_decode_caps *el_caps)
{
    if (!st)
        return;
    enum dv_actual_decoder prev_bl = st->bl.actual;
    enum dv_actual_decoder prev_el = st->el.actual;

    st->el_present = el_present;
    st->device_lost = false;
    resolve_single_layer(&st->bl, bl_req, bl_caps);
    if (prev_bl != DV_ACTUAL_DEC_UNKNOWN && st->bl.actual != prev_bl)
        st->bl.decode_gen++;

    if (el_present) {
        resolve_single_layer(&st->el, el_req, el_caps);
        if (prev_el != DV_ACTUAL_DEC_NONE && prev_el != DV_ACTUAL_DEC_UNKNOWN &&
            st->el.actual != prev_el)
            st->el.decode_gen++;
    } else {
        st->el.requested = el_req;
        st->el.actual = DV_ACTUAL_DEC_NONE;
        st->el.transfer = DV_XFER_NONE;
        st->el.reason = NULL;
    }

    st->mixed_combo_valid = true;
    if (el_present &&
        st->bl.actual == DV_ACTUAL_DEC_D3D11VA &&
        st->el.actual == DV_ACTUAL_DEC_D3D11VA &&
        ((bl_caps && !bl_caps->same_device_sync_ok) ||
         (el_caps && !el_caps->same_device_sync_ok))) {
        st->mixed_combo_valid = false;
    }
}

void dv_dual_decode_handle_layer_fault(struct dv_dual_decode_state *st,
                                       bool is_el,
                                       bool copyback_ok,
                                       const char *reason)
{
    if (!st)
        return;
    struct dv_layer_decode_state *target = is_el ? &st->el : &st->bl;
    if (is_el && !st->el_present)
        return;

    /* Bump ONLY the affected layer's decode_gen; keep the sibling clock untouched. */
    target->decode_gen++;
    if (target->actual == DV_ACTUAL_DEC_D3D11VA && copyback_ok) {
        target->actual = DV_ACTUAL_DEC_D3D11VA_COPY;
        target->transfer = DV_XFER_COPYBACK;
    } else {
        target->actual = DV_ACTUAL_DEC_SOFTWARE;
        target->transfer = DV_XFER_CPU;
    }
    target->reason = reason ? reason : "layer_fault_rebuild";
}

void dv_dual_decode_handle_device_loss(struct dv_dual_decode_state *st)
{
    if (!st)
        return;
    st->device_lost = true;
    st->bl.decode_gen++;
    st->bl.actual = DV_ACTUAL_DEC_SOFTWARE;
    st->bl.transfer = DV_XFER_CPU;
    st->bl.reason = "device_lost_fallback_software";
    if (st->el_present) {
        st->el.decode_gen++;
        st->el.actual = DV_ACTUAL_DEC_SOFTWARE;
        st->el.transfer = DV_XFER_CPU;
        st->el.reason = "device_lost_fallback_software";
    }
}

struct dv_surface_pool_report dv_surface_pool_account(
    const struct dv_surface_ref *refs,
    size_t count,
    uint32_t budget_limit)
{
    struct dv_surface_pool_report rep;
    memset(&rep, 0, sizeof(rep));
    rep.budget_limit = budget_limit;
    rep.raw_references = (uint32_t)count;

    uint64_t seen[DV_MAX_POOL_SURFACES];
    size_t seen_count = 0;

    for (size_t i = 0; i < count; i++) {
        uint64_t id = refs[i].surface_id;
        if (id == 0)
            continue;
        bool found = false;
        for (size_t j = 0; j < seen_count; j++) {
            if (seen[j] == id) {
                found = true;
                break;
            }
        }
        if (!found) {
            if (seen_count < DV_MAX_POOL_SURFACES)
                seen[seen_count++] = id;
            rep.unique_surfaces++;
        }
    }

    rep.within_budget = (budget_limit == 0) || (rep.unique_surfaces <= budget_limit);
    return rep;
}

const char *dv_decode_pref_name(enum dv_decode_pref p)
{
    switch (p) {
    case DV_DEC_PREF_AUTO:         return "auto";
    case DV_DEC_PREF_SOFTWARE:     return "software";
    case DV_DEC_PREF_D3D11VA:      return "d3d11va";
    case DV_DEC_PREF_D3D11VA_COPY: return "d3d11va-copy";
    default:                       return "auto";
    }
}

const char *dv_actual_decoder_name(enum dv_actual_decoder d)
{
    switch (d) {
    case DV_ACTUAL_DEC_NONE:         return "none";
    case DV_ACTUAL_DEC_UNKNOWN:      return "unknown";
    case DV_ACTUAL_DEC_SOFTWARE:     return "software";
    case DV_ACTUAL_DEC_D3D11VA:      return "d3d11va";
    case DV_ACTUAL_DEC_D3D11VA_COPY: return "d3d11va-copy";
    case DV_ACTUAL_DEC_VAAPI:        return "vaapi";
    case DV_ACTUAL_DEC_VAAPI_COPY:   return "vaapi-copy";
    default:                         return "unknown";
    }
}

const char *dv_surface_transfer_name(enum dv_surface_transfer t)
{
    switch (t) {
    case DV_XFER_NONE:           return "none";
    case DV_XFER_UNKNOWN:        return "unknown";
    case DV_XFER_CPU:            return "cpu";
    case DV_XFER_NATIVE_SURFACE: return "native_surface";
    case DV_XFER_COPYBACK:       return "copyback";
    default:                     return "unknown";
    }
}
