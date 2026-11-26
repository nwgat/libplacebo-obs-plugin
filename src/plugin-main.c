#include <obs-module.h>
#include <util/dstr.h>
#include <string.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-placebo-shader", "en-US")

struct placebo_shader_filter {
    obs_source_t *context;
    gs_effect_t *effect;
    gs_texrender_t *texrender;

    gs_eparam_t *param_image;
    gs_eparam_t *param_curve;
    gs_eparam_t *param_src_peak;
    gs_eparam_t *param_dst_peak;
    gs_eparam_t *param_exposure;
    gs_eparam_t *param_desat;
    gs_eparam_t *param_is_pq;
    gs_eparam_t *param_input_white_nits;
    gs_eparam_t *param_output_mode;
    gs_eparam_t *param_scrgb_scale;

    int curve;
    float src_peak;
    float dst_peak;
    float exposure;
    float desat;
    bool is_pq;
};

static char *get_adjacent_effect_path(const char *filename)
{
    const char *bin_path = obs_get_module_binary_path(obs_current_module());
    if (!bin_path)
        return obs_module_file(filename);

    const char *slash_fwd = strrchr(bin_path, '/');
    const char *slash_bck = strrchr(bin_path, '\\');
    const char *last_slash = slash_fwd > slash_bck ? slash_fwd : slash_bck;

    if (!last_slash)
        return obs_module_file(filename);

    struct dstr path = {0};
    dstr_ncopy(&path, bin_path, (size_t)(last_slash - bin_path + 1));
    dstr_cat(&path, filename);
    return path.array;
}

static const char *filter_get_name(void *unused)
{
    UNUSED_PARAMETER(unused);
    return "Placebo HDR-to-SDR Tone Map (Shader)";
}

static void filter_update(void *data, obs_data_t *settings)
{
    struct placebo_shader_filter *f = data;
    f->curve    = (int)obs_data_get_int(settings, "tone_map_curve");
    f->src_peak = (float)obs_data_get_double(settings, "src_peak_nits");
    f->dst_peak = (float)obs_data_get_double(settings, "dst_peak_nits");
    f->exposure = (float)obs_data_get_double(settings, "exposure");
    f->desat    = (float)obs_data_get_double(settings, "gamut_desat");
    f->is_pq    = obs_data_get_bool(settings, "input_is_pq");
}

static void *filter_create(obs_data_t *settings, obs_source_t *context)
{
    struct placebo_shader_filter *f = bzalloc(sizeof(*f));
    f->context = context;

    char *effect_path = get_adjacent_effect_path("libplacebo_tonemap.effect");
    obs_enter_graphics();
    f->effect = gs_effect_create_from_file(effect_path, NULL);
    f->texrender = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
    obs_leave_graphics();
    bfree(effect_path);

    if (!f->effect) {
        blog(LOG_ERROR, "[obs-placebo-shader] Failed to load libplacebo_tonemap.effect next to DLL");
        bfree(f);
        return NULL;
    }

    f->param_image            = gs_effect_get_param_by_name(f->effect, "image");
    f->param_curve            = gs_effect_get_param_by_name(f->effect, "tone_map_curve");
    f->param_src_peak         = gs_effect_get_param_by_name(f->effect, "src_peak_nits");
    f->param_dst_peak         = gs_effect_get_param_by_name(f->effect, "dst_peak_nits");
    f->param_exposure         = gs_effect_get_param_by_name(f->effect, "exposure");
    f->param_desat            = gs_effect_get_param_by_name(f->effect, "gamut_desat");
    f->param_is_pq            = gs_effect_get_param_by_name(f->effect, "input_is_pq");
    f->param_input_white_nits = gs_effect_get_param_by_name(f->effect, "input_white_nits");
    f->param_output_mode      = gs_effect_get_param_by_name(f->effect, "output_mode");
    f->param_scrgb_scale      = gs_effect_get_param_by_name(f->effect, "scrgb_scale");

    filter_update(f, settings);
    return f;
}

static void filter_destroy(void *data)
{
    struct placebo_shader_filter *f = data;
    if (!f)
        return;

    obs_enter_graphics();
    gs_texrender_destroy(f->texrender);
    gs_effect_destroy(f->effect);
    obs_leave_graphics();
    bfree(f);
}

static enum gs_color_space filter_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
    UNUSED_PARAMETER(data);
    UNUSED_PARAMETER(count);
    UNUSED_PARAMETER(preferred_spaces);
    /* Declare SDR output so OBS compositor does NOT run its built-in HDR tone mapper again */
    return GS_CS_SRGB;
}

static void filter_video_render(void *data, gs_effect_t *effect)
{
    UNUSED_PARAMETER(effect);
    struct placebo_shader_filter *f = data;

    obs_source_t *target = obs_filter_get_target(f->context);
    if (!target) {
        obs_source_skip_video_filter(f->context);
        return;
    }

    uint32_t width  = obs_source_get_base_width(target);
    uint32_t height = obs_source_get_base_height(target);
    if (width == 0 || height == 0) {
        obs_source_skip_video_filter(f->context);
        return;
    }

    /* Request exact HDR linear space from upstream source */
    enum gs_color_space capture_cs = GS_CS_709_SCRGB;
    float input_white_nits = 80.0f;

    if (f->is_pq) {
        /* Bypass OBS HDR conversion if source outputs raw un-tagged PQ */
        capture_cs = GS_CS_SRGB;
    } else {
        const enum gs_color_space preferred_spaces[] = {
            GS_CS_709_SCRGB,
            GS_CS_709_EXTENDED,
            GS_CS_SRGB_16F,
            GS_CS_SRGB,
        };
        enum gs_color_space src_cs = obs_source_get_color_space(
            target, sizeof(preferred_spaces) / sizeof(preferred_spaces[0]), preferred_spaces);

        if (src_cs == GS_CS_709_EXTENDED) {
            capture_cs = GS_CS_709_EXTENDED;
            input_white_nits = obs_get_video_sdr_white_level();
        } else {
            capture_cs = GS_CS_709_SCRGB;
            input_white_nits = 80.0f;
        }
    }

    gs_texrender_reset(f->texrender);
    if (!gs_texrender_begin_with_color_space(f->texrender, width, height, capture_cs)) {
        obs_source_skip_video_filter(f->context);
        return;
    }

    struct vec4 zero = {0};
    gs_clear(GS_CLEAR_COLOR, &zero, 0.0f, 0);
    gs_ortho(0.0f, (float)width, 0.0f, (float)height, -100.0f, 100.0f);
    obs_source_video_render(target);
    gs_texrender_end(f->texrender);

    gs_texture_t *src_tex = gs_texrender_get_texture(f->texrender);
    if (!src_tex) {
        obs_source_skip_video_filter(f->context);
        return;
    }

    /* Adapt output encoding automatically to OBS's active render target */
    const enum gs_color_space current_space = gs_get_color_space();
    const bool prev_srgb = gs_framebuffer_srgb_enabled();
    int output_mode = 0; /* 0 = sRGB OETF, 1 = Linear [0..1], 2 = Linear scRGB */
    float scrgb_scale = obs_get_video_sdr_white_level() / 80.0f;

    if (current_space == GS_CS_SRGB) {
        gs_enable_framebuffer_srgb(false);
        output_mode = 0;
    } else if (current_space == GS_CS_709_SCRGB) {
        output_mode = 2;
    } else {
        output_mode = 1;
    }

    gs_effect_set_texture(f->param_image, src_tex);
    gs_effect_set_int(f->param_curve, f->curve);
    gs_effect_set_float(f->param_src_peak, f->src_peak);
    gs_effect_set_float(f->param_dst_peak, f->dst_peak);
    gs_effect_set_float(f->param_exposure, f->exposure);
    gs_effect_set_float(f->param_desat, f->desat);
    gs_effect_set_bool(f->param_is_pq, f->is_pq);
    gs_effect_set_float(f->param_input_white_nits, input_white_nits);
    gs_effect_set_int(f->param_output_mode, output_mode);
    gs_effect_set_float(f->param_scrgb_scale, scrgb_scale);

    while (gs_effect_loop(f->effect, "Draw")) {
        gs_draw_sprite(src_tex, 0, width, height);
    }

    if (current_space == GS_CS_SRGB) {
        gs_enable_framebuffer_srgb(prev_srgb);
    }
}

static obs_properties_t *filter_get_properties(void *data)
{
    UNUSED_PARAMETER(data);
    obs_properties_t *props = obs_properties_create();

    obs_property_t *curve = obs_properties_add_list(
        props, "tone_map_curve", "Tone Mapping Curve",
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT
    );
    obs_property_list_add_int(curve, "BT.2390 EETF", 0);
    obs_property_list_add_int(curve, "Spline (mpv-style)", 1);
    obs_property_list_add_int(curve, "Mobius", 2);
    obs_property_list_add_int(curve, "Reinhard", 3);

    obs_properties_add_float_slider(props, "src_peak_nits", "Source Peak Brightness (nits)", 100.0, 10000.0, 50.0);
    obs_properties_add_float_slider(props, "dst_peak_nits", "Target SDR Peak (nits)", 80.0, 400.0, 5.0);
    obs_properties_add_float_slider(props, "exposure", "Exposure / Brightness", 0.25, 3.0, 0.05);
    obs_properties_add_float_slider(props, "gamut_desat", "Highlight Desaturation", 0.0, 1.0, 0.05);
    obs_properties_add_bool(props, "input_is_pq", "Input is Raw Un-tagged PQ (BT.2020)");

    return props;
}

static void filter_get_defaults(obs_data_t *settings)
{
    obs_data_set_default_int(settings, "tone_map_curve", 0);
    obs_data_set_default_double(settings, "src_peak_nits", 1000.0);
    obs_data_set_default_double(settings, "dst_peak_nits", 203.0);
    obs_data_set_default_double(settings, "exposure", 1.0);
    obs_data_set_default_double(settings, "gamut_desat", 0.15);
    obs_data_set_default_bool(settings, "input_is_pq", false);
}

static struct obs_source_info placebo_shader_info = {
    .id = "placebo_shader_tonemap",
    .type = OBS_SOURCE_TYPE_FILTER,
    .output_flags = OBS_SOURCE_VIDEO,
    .get_name = filter_get_name,
    .create = filter_create,
    .destroy = filter_destroy,
    .update = filter_update,
    .video_render = filter_video_render,
    .get_properties = filter_get_properties,
    .get_defaults = filter_get_defaults,
    .video_get_color_space = filter_get_color_space,
};

bool obs_module_load(void)
{
    obs_register_source(&placebo_shader_info);
    return true;
}
