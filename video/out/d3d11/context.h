#pragma once

#include <dxgi1_6.h>

#include "video/out/gpu/context.h"

// Get the underlying D3D11 swap chain from an RA context. The returned swap chain is
// refcounted and must be released by the caller.
IDXGISwapChain *ra_d3d11_ctx_get_swapchain(struct ra_ctx *ra);

struct vo_windows_display;
bool ra_d3d11_ctx_get_windows_display(struct ra_ctx *ra, struct vo_windows_display *display);
bool ra_d3d11_ctx_get_output_desc(struct ra_ctx *ra, DXGI_OUTPUT_DESC1 *desc);
bool ra_d3d11_ctx_set_output_space(struct ra_ctx *ra, int color_space);
bool ra_d3d11_ctx_can_request_hdr10(struct ra_ctx *ra);
bool ra_d3d11_ctx_can_request_cb1_hdr10(struct ra_ctx *ra);
HRESULT ra_d3d11_ctx_set_hdr10_metadata(struct ra_ctx *ra,
                                       const DXGI_HDR_METADATA_HDR10 *metadata);

// Sets pl_d3d11_swapchain_params according to requested d3d11-output-format for
// an RA context.
struct pl_d3d11_swapchain_params;
void ra_d3d11_ctx_set_swapchain_params(struct ra_ctx *ra,
                                       struct pl_d3d11_swapchain_params *params);
