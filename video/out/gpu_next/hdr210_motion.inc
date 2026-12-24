static pl_tex hdr210_smooth_render(struct mppl_video *p, const struct vo_frame *frame)
{
    struct hdr210_compare *c = &p->hdr210;
    struct mp_image *current = frame->current;
    double duration = frame->ideal_frame_vsync_duration;
    double phase = frame->ideal_frame_vsync;
    double nominal = frame->approx_duration;
    if (frame->frame_id != c->smooth_id) {
        mp_image_unrefp(&c->smooth_past);
        if (frame->frame_id == c->smooth_id + 1)
            c->smooth_past = c->smooth_current;
        else
            mp_image_unrefp(&c->smooth_current);
        c->smooth_current = mp_image_new_ref(current);
        c->smooth_id = frame->frame_id;
    }
    if (duration <= 0 || nominal <= 0 || !isfinite(phase))
        return NULL;

    struct mp_image *samples[HDR210_SMOOTH_MAX_INPUTS];
    float weights[HDR210_SMOOTH_MAX_INPUTS];
    int count = 0;
    double covered = 0;
    for (int i = phase < 0 ? -1 : 0; i < frame->num_frames && count < HDR210_SMOOTH_MAX_INPUTS; i++) {
        struct mp_image *image = i < 0 ? c->smooth_past : frame->frames[i];
        if (!image)
            return NULL;
        double begin = image->pts - current->pts;
        double end = i + 1 < frame->num_frames ? frame->frames[i + 1]->pts - current->pts : INFINITY;
        if (begin >= phase + duration)
            break;
        if (end <= begin || (isfinite(end) && end - begin > 1.5 * nominal) ||
            image->hdr210_smooth_motion != current->hdr210_smooth_motion ||
            image->hdr210_sdr_peak != current->hdr210_sdr_peak ||
            !mp_image_params_equal(&image->params, &current->params))
            return NULL;
        double weight = hdr210_smooth_overlap(begin, end, phase, duration);
        if (weight > 1e-6) {
            samples[count] = image;
            weights[count++] = weight;
            covered += weight;
        }
    }
    if (!count || covered < 0.99999 || (count == 1 && samples[0] == current))
        return NULL;

    // HDR mapping feeds linear light directly to the weighted blend.
    // The SDR path keeps the recovered signed-power blend and its inverse.
    bool linear = current->params.color.transfer == PL_COLOR_TRC_LINEAR;
    const char *transfer = linear ?
        "vec3 sm_decode(vec3 x) { return x; } vec3 sm_encode(vec3 x) { return x; }\n" :
        "vec3 sm_decode(vec3 x) { return sign(x) * pow(abs(x), vec3(2.22222233)); }"
        "vec3 sm_encode(vec3 x) { return sign(x) * pow(abs(x), vec3(0.45)); }\n";
    static const char *const names[] = {"sm0", "sm1", "sm2", "sm3"};
    static const char *const weight_names[] = {"weight0", "weight1", "weight2", "weight3"};
    static const char *const terms[] = {
        "sum += weight0 * sm_decode(texelFetch(sm0, pos, 0).rgb);\n",
        "sum += weight1 * sm_decode(texelFetch(sm1, pos, 0).rgb);\n",
        "sum += weight2 * sm_decode(texelFetch(sm2, pos, 0).rgb);\n",
        "sum += weight3 * sm_decode(texelFetch(sm3, pos, 0).rgb);\n",
    };
    char shader_body[512] = "ivec2 pos = ivec2(gl_FragCoord.xy); vec3 sum = vec3(0.0);\n";
    struct pl_source_frame source[HDR210_SMOOTH_MAX_INPUTS];
    struct pl_frame mapped[HDR210_SMOOTH_MAX_INPUTS];
    struct pl_shader_desc textures[HDR210_SMOOTH_MAX_INPUTS];
    struct pl_shader_var vars[HDR210_SMOOTH_MAX_INPUTS];
    int num_mapped = 0, num_acquired = 0;
    bool ok = false;
    for (int i = 0; i < count; i++) {
        struct mp_image *ref = mp_image_new_ref(samples[i]);
        struct frame_priv *fp = talloc_zero(ref, struct frame_priv);
        ref->priv = fp;
        fp->p = p;
        fp->hwdec_slot = &c->smooth_slots[i];
        source[i] = (struct pl_source_frame){.pts = ref->pts, .frame_data = ref};
        pl_tex upload[4] = {0};
        if (!map_frame(p->gpu, upload, &source[i], &mapped[i]))
            goto done;
        num_mapped++;
        if (!mapped[i].acquire || !mapped[i].acquire(p->gpu, &mapped[i]))
            goto done;
        num_acquired++;
        pl_tex tex = mapped[i].planes[0].texture;
        if (mapped[i].num_planes != 1 || !tex || tex->params.w != current->w || tex->params.h != current->h)
            goto done;
        textures[i] = (struct pl_shader_desc){
            .desc = {.name = names[i], .type = PL_DESC_SAMPLED_TEX},
            .binding = {.object = tex, .sample_mode = PL_TEX_SAMPLE_NEAREST},
        };
        vars[i] = (struct pl_shader_var){.var = pl_var_float(weight_names[i]), .data = &weights[i], .dynamic = true};
        weights[i] /= covered;
        strcat(shader_body, terms[i]);
    }
    strcat(shader_body, "color = vec4(sm_encode(sum), 1.0);\n");
    pl_fmt fmt = pl_find_fmt(p->gpu, PL_FMT_FLOAT, 4, 16, 0,
                             PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE);
    if (!fmt || !pl_tex_recreate(p->gpu, &c->smooth_tex, pl_tex_params(
            .w = current->w, .h = current->h, .format = fmt,
            .sampleable = true, .renderable = true)))
        goto done;
    if (!c->smooth_dispatch)
        c->smooth_dispatch = pl_dispatch_create(p->pllog, p->gpu);
    pl_dispatch_reset_frame(c->smooth_dispatch);
    pl_shader shader = pl_dispatch_begin(c->smooth_dispatch);
    if (pl_shader_custom(shader, &(struct pl_custom_shader){
            .description = linear ? "HDR210 linear Smooth Motion" : "HDR210 Smooth Motion",
            .header = transfer,
            .body = shader_body, .output = PL_SHADER_SIG_COLOR,
            .descriptors = textures, .num_descriptors = count,
            .variables = vars, .num_variables = count,
        })) {
        ok = pl_dispatch_finish(c->smooth_dispatch, pl_dispatch_params(
            .shader = &shader, .target = c->smooth_tex));
    }
    pl_dispatch_abort(c->smooth_dispatch, &shader);
    if (ok)
        MP_TRACE(p, "HDR210 Smooth Motion pts=%.9f phase=%.9f duration=%.9f inputs=%d weights=%.6f,%.6f,%.6f,%.6f\n",
                 current->pts, phase, duration, count, weights[0], count > 1 ? weights[1] : 0,
                 count > 2 ? weights[2] : 0, count > 3 ? weights[3] : 0);

done:
    for (int i = 0; i < num_acquired; i++)
        mapped[i].release(p->gpu, &mapped[i]);
    for (int i = 0; i < num_mapped; i++)
        unmap_frame(p->gpu, &mapped[i], &source[i]);
    return ok ? c->smooth_tex : NULL;
}
