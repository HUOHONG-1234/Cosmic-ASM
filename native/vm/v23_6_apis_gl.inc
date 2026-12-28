/* v23.6 "Youmu" — OpenGL 1.1 fixed-function builtins.
 *
 * Thin wrappers over native/gui/gl.h (WGL on Windows, unavailable stubs
 * elsewhere).  Enum arguments accept either the OpenGL integer constant or a
 * name ("triangles", "depth_test", "GL_DEPTH_TEST", "front-and-back", ...;
 * case and '_'/'-'/' ' separators are ignored, a leading "gl" is optional).
 * All entry points run on the main thread (WGL contexts are thread-bound);
 * drawing/state calls fail with a clear message when no context is open. */

#define GL_CLEAR_COLOR 0x00004000u
#define GL_CLEAR_DEPTH 0x00000100u
#define GL_CLEAR_STENCIL 0x00000400u
#define GL_CAP_BLEND 0x0BE2
#define GL_CAP_CULL_FACE 0x0B44

typedef struct { const char *name; int value; } GlEnumName;

static void gl_guard(Vm *vm) {
    if (vm->is_task_worker) vm_fail(vm, "OpenGL is only available on the main thread");
}

static void gl_need(Vm *vm, const char *who) {
    if (!gl_is_open()) vm_fail(vm, "%s: OpenGL: no open context (call gl_open or gl_open_offscreen first)", who);
}

static int gl_ci(int c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    return c;
}

/* Compare ignoring case and '_' '-' ' ' separators. */
static int gl_norm_eq(const char *a, const char *b) {
    for (;;) {
        while (*a == '_' || *a == '-' || *a == ' ') a++;
        while (*b == '_' || *b == '-' || *b == ' ') b++;
        int ca = gl_ci((unsigned char)*a), cb = gl_ci((unsigned char)*b);
        if (ca != cb) return 0;
        if (!ca) return 1;
        a++;
        b++;
    }
}

static int gl_enum_lookup(const char *s, const GlEnumName *tbl, int n, int *out) {
    if ((s[0] == 'g' || s[0] == 'G') && (s[1] == 'l' || s[1] == 'L')) {
        const char *rest = s + 2;
        if (*rest == '_') rest++;
        for (int i = 0; i < n; i++)
            if (gl_norm_eq(rest, tbl[i].name)) { *out = tbl[i].value; return 1; }
    }
    for (int i = 0; i < n; i++)
        if (gl_norm_eq(s, tbl[i].name)) { *out = tbl[i].value; return 1; }
    return 0;
}

static int gl_enum_arg_tbl(Vm *vm, Value *args, int argc, int i, const char *who,
                           const GlEnumName *tbl, int n) {
    if (i >= argc) { vm_fail_or_warn(vm, "%s expects more arguments", who); return 0; }
    Value v = args[i];
    if (v.tag == V_INT) return (int)v.u.i;
    if (v.tag == V_FLOAT) return (int)v.u.f;
    if (v.tag == V_TEXT) {
        int out = 0;
        if (gl_enum_lookup(v.u.s, tbl, n, &out)) return out;
        vm_fail(vm, "%s: unknown OpenGL name '%s'", who, v.u.s);
        return 0;
    }
    vm_fail(vm, "%s expects an OpenGL name or integer constant", who);
    return 0;
}

#define GL_ENUM_ARG(vm, args, argc, i, who, tbl) \
    gl_enum_arg_tbl(vm, args, argc, i, who, tbl, (int)(sizeof(tbl) / sizeof((tbl)[0])))

static const GlEnumName GL_BEGIN_MODES[] = {
    {"points", 0x0000}, {"lines", 0x0001}, {"line_loop", 0x0002}, {"line_strip", 0x0003},
    {"triangles", 0x0004}, {"triangle_strip", 0x0005}, {"triangle_fan", 0x0006},
    {"quads", 0x0007}, {"quad_strip", 0x0008}, {"polygon", 0x0009},
};
static const GlEnumName GL_CAPS[] = {
    {"alpha_test", 0x3000}, {"auto_normal", 0x0D80}, {"blend", 0x0BE2}, {"clip_plane0", 0x3000 + 1},
    {"color_material", 0x0B57}, {"cull_face", 0x0B44}, {"depth_test", 0x0B71}, {"dither", 0x0BD0},
    {"fog", 0x0B60}, {"lighting", 0x0B50}, {"line_smooth", 0x0B20}, {"normalize", 0x0C10},
    {"polygon_offset_fill", 0x8037}, {"polygon_smooth", 0x0B41}, {"scissor_test", 0x0C11},
    {"stencil_test", 0x0B90}, {"texture_1d", 0x0DE0}, {"texture_2d", 0x0DE1},
    {"light0", 0x4000}, {"light1", 0x4001}, {"light2", 0x4002}, {"light3", 0x4003},
    {"light4", 0x4004}, {"light5", 0x4005}, {"light6", 0x4006}, {"light7", 0x4007},
};
static const GlEnumName GL_CLEAR_MASKS[] = {
    {"color", GL_CLEAR_COLOR}, {"depth", GL_CLEAR_DEPTH}, {"stencil", GL_CLEAR_STENCIL},
    {"color_depth", GL_CLEAR_COLOR | GL_CLEAR_DEPTH},
};
static const GlEnumName GL_DEPTH_FUNCS[] = {
    {"never", 0x0200}, {"less", 0x0201}, {"equal", 0x0202}, {"lequal", 0x0203},
    {"greater", 0x0204}, {"notequal", 0x0205}, {"gequal", 0x0206}, {"always", 0x0207},
};
static const GlEnumName GL_CULL_MODES[] = {
    {"off", 0}, {"back", 0x0405}, {"front", 0x0404}, {"front_and_back", 0x0408},
};
static const GlEnumName GL_FACES[] = {
    {"front", 0x0404}, {"back", 0x0405}, {"front_and_back", 0x0408},
};
static const GlEnumName GL_FRONT_DIRS[] = {
    {"cw", 0x0900}, {"ccw", 0x0901},
};
static const GlEnumName GL_BLEND_FUNCS[] = {
    {"zero", 0}, {"one", 1}, {"src_color", 0x0300}, {"one_minus_src_color", 0x0301},
    {"src_alpha", 0x0302}, {"one_minus_src_alpha", 0x0303}, {"dst_alpha", 0x0304},
    {"one_minus_dst_alpha", 0x0305}, {"dst_color", 0x0306}, {"one_minus_dst_color", 0x0307},
    {"src_alpha_saturate", 0x0308},
};
static const GlEnumName GL_SHADE_MODELS[] = {
    {"flat", 0x1D00}, {"smooth", 0x1D01},
};
static const GlEnumName GL_POLY_MODES[] = {
    {"point", 0x1B00}, {"line", 0x1B01}, {"fill", 0x1B02},
};
static const GlEnumName GL_MATRIX_MODES[] = {
    {"modelview", 0x1700}, {"projection", 0x1701}, {"texture", 0x1702},
};
static const GlEnumName GL_TEX_PNAMES[] = {
    {"min_filter", 0x2801}, {"mag_filter", 0x2800}, {"wrap_s", 0x2802}, {"wrap_t", 0x2803},
};
static const GlEnumName GL_TEX_PARAMS[] = {
    {"nearest", 0x2600}, {"linear", 0x2601},
    {"nearest_mipmap_nearest", 0x2700}, {"nearest_mipmap_linear", 0x2701},
    {"linear_mipmap_nearest", 0x2702}, {"linear_mipmap_linear", 0x2703},
    {"repeat", 0x2901}, {"clamp", 0x2900}, {"clamp_to_edge", 0x812F},
};
static const GlEnumName GL_TEX_ENV_MODES[] = {
    {"modulate", 0x2100}, {"decal", 0x2101}, {"replace", 0x1E01}, {"blend", 0x0BE2}, {"add", 0x0104},
};

/* ---------- lifecycle / info ---------- */

static Value bi_gl_available(Vm *vm, Value *args, int argc) {
    (void)vm; (void)args; (void)argc;
    return v_int(gl_available());
}
static Value bi_gl_open(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    const char *title = arg_str(vm, args, argc, 0, "gl_open");
    int w = (int)arg_int(vm, args, argc, 1, "gl_open"), h = (int)arg_int(vm, args, argc, 2, "gl_open");
    if (!gl_open(title, w, h)) vm_fail(vm, "gl_open failed: %s", gl_last_error());
    return v_int(1);
}
static Value bi_gl_open_offscreen(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    int w = (int)arg_int(vm, args, argc, 0, "gl_open_offscreen"), h = (int)arg_int(vm, args, argc, 1, "gl_open_offscreen");
    if (!gl_open_offscreen(w, h)) vm_fail(vm, "gl_open_offscreen failed: %s", gl_last_error());
    return v_int(1);
}
static Value bi_gl_close(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); gl_close(); return v_none(); }
static Value bi_gl_is_open(Vm *vm, Value *args, int argc) { (void)vm; (void)args; (void)argc; return v_int(gl_is_open()); }
static Value bi_gl_is_window(Vm *vm, Value *args, int argc) { (void)vm; (void)args; (void)argc; return v_int(gl_is_window()); }
static Value bi_gl_should_close(Vm *vm, Value *args, int argc) { (void)vm; (void)args; (void)argc; return v_int(gl_should_close()); }
static Value bi_gl_poll(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); return v_int(gl_poll()); }
static Value bi_gl_swap(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); gl_need(vm, "gl_swap"); gl_swap(); return v_none(); }
static Value bi_gl_resize(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    int w = (int)arg_int(vm, args, argc, 0, "gl_resize"), h = (int)arg_int(vm, args, argc, 1, "gl_resize");
    if (!gl_resize(w, h)) vm_fail(vm, "gl_resize failed: %s", gl_last_error());
    return v_int(1);
}
static Value bi_gl_set_title(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_set_title");
    gl_set_title(arg_str(vm, args, argc, 0, "gl_set_title"));
    return v_none();
}
static Value bi_gl_width(Vm *vm, Value *args, int argc) { (void)vm; (void)args; (void)argc; return v_int(gl_width()); }
static Value bi_gl_height(Vm *vm, Value *args, int argc) { (void)vm; (void)args; (void)argc; return v_int(gl_height()); }
static Value bi_gl_last_error(Vm *vm, Value *args, int argc) { (void)args; (void)argc; return vm_text(vm, gl_last_error()); }
static Value bi_gl_version(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); return vm_text(vm, gl_version()); }
static Value bi_gl_renderer(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); return vm_text(vm, gl_renderer()); }
static Value bi_gl_vendor(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); return vm_text(vm, gl_vendor()); }
static Value bi_gl_get_error(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); return v_int(gl_get_error()); }
static Value bi_gl_finish(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); gl_need(vm, "gl_finish"); gl_finish(); return v_none(); }
static Value bi_gl_flush(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); gl_need(vm, "gl_flush"); gl_flush(); return v_none(); }

/* ---------- state ---------- */

static Value bi_gl_clear_color(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_clear_color(arg_f(vm, args, argc, 0, "gl_clear_color"), arg_f(vm, args, argc, 1, "gl_clear_color"),
                   arg_f(vm, args, argc, 2, "gl_clear_color"), arg_f(vm, args, argc, 3, "gl_clear_color"));
    return v_none();
}
/* Mask for gl_clear: no argument = color+depth; a name ("color", "depth",
 * "stencil", "color|depth", ...) or an integer bitmask otherwise. */
static unsigned int gl_clear_mask(Vm *vm, Value *args, int argc) {
    if (argc < 1 || args[0].tag == V_NONE) return GL_CLEAR_COLOR | GL_CLEAR_DEPTH;
    Value v = args[0];
    if (v.tag == V_INT) return (unsigned int)v.u.i;
    if (v.tag == V_FLOAT) return (unsigned int)v.u.f;
    if (v.tag != V_TEXT) vm_fail(vm, "gl_clear expects an OpenGL name or integer mask");
    int n = (int)(sizeof(GL_CLEAR_MASKS) / sizeof(GL_CLEAR_MASKS[0]));
    const char *s = v.u.s;
    unsigned int mask = 0;
    while (*s) {
        while (*s == '|' || *s == ',' || *s == '+' || *s == ' ') s++;
        if (!*s) break;
        const char *start = s;
        while (*s && *s != '|' && *s != ',' && *s != '+' && *s != ' ') s++;
        size_t len = (size_t)(s - start);
        if (len >= 64) vm_fail(vm, "gl_clear: unknown mask name");
        char tok[64];
        memcpy(tok, start, len);
        tok[len] = 0;
        int found = 0;
        if (!gl_enum_lookup(tok, GL_CLEAR_MASKS, n, &found))
            vm_fail(vm, "gl_clear: unknown mask name '%s'", tok);
        mask |= (unsigned int)found;
    }
    return mask;
}

static Value bi_gl_clear(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_clear");
    unsigned int mask = gl_clear_mask(vm, args, argc);
    gl_clear(mask);
    return v_none();
}
static Value bi_gl_viewport(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_viewport");
    gl_viewport((int)arg_int(vm, args, argc, 0, "gl_viewport"), (int)arg_int(vm, args, argc, 1, "gl_viewport"),
                (int)arg_int(vm, args, argc, 2, "gl_viewport"), (int)arg_int(vm, args, argc, 3, "gl_viewport"));
    return v_none();
}
static Value bi_gl_enable(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_enable");
    gl_enable(GL_ENUM_ARG(vm, args, argc, 0, "gl_enable", GL_CAPS));
    return v_none();
}
static Value bi_gl_disable(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_disable");
    gl_disable(GL_ENUM_ARG(vm, args, argc, 0, "gl_disable", GL_CAPS));
    return v_none();
}
static Value bi_gl_depth_func(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_depth_func");
    gl_depth_func(GL_ENUM_ARG(vm, args, argc, 0, "gl_depth_func", GL_DEPTH_FUNCS));
    return v_none();
}
static Value bi_gl_depth_write(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_depth_write");
    gl_depth_mask((argc > 0 && v_truthy(&args[0])) ? 1 : 0);
    return v_none();
}
static Value bi_gl_cull_face(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_cull_face");
    int mode = GL_ENUM_ARG(vm, args, argc, 0, "gl_cull_face", GL_CULL_MODES);
    if (mode == 0) {
        gl_disable(GL_CAP_CULL_FACE);
    } else {
        gl_enable(GL_CAP_CULL_FACE);
        gl_cull_face(mode);
    }
    return v_none();
}
static Value bi_gl_front_face(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_front_face");
    gl_front_face(GL_ENUM_ARG(vm, args, argc, 0, "gl_front_face", GL_FRONT_DIRS));
    return v_none();
}
static Value bi_gl_blend_func(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_blend_func");
    int src = GL_ENUM_ARG(vm, args, argc, 0, "gl_blend_func", GL_BLEND_FUNCS);
    int dst = GL_ENUM_ARG(vm, args, argc, 1, "gl_blend_func", GL_BLEND_FUNCS);
    gl_blend_func(src, dst);
    return v_none();
}
static Value bi_gl_shade_model(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_shade_model");
    gl_shade_model(GL_ENUM_ARG(vm, args, argc, 0, "gl_shade_model", GL_SHADE_MODELS));
    return v_none();
}
static Value bi_gl_polygon_mode(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_polygon_mode");
    int mode = GL_ENUM_ARG(vm, args, argc, 0, "gl_polygon_mode", GL_POLY_MODES);
    int face = argc > 1 ? GL_ENUM_ARG(vm, args, argc, 1, "gl_polygon_mode", GL_FACES) : 0x0408;
    gl_polygon_mode(face, mode);
    return v_none();
}
static Value bi_gl_line_width(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_line_width");
    gl_line_width(arg_f(vm, args, argc, 0, "gl_line_width"));
    return v_none();
}
static Value bi_gl_point_size(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_point_size");
    gl_point_size(arg_f(vm, args, argc, 0, "gl_point_size"));
    return v_none();
}

/* ---------- matrices ---------- */

static Value bi_gl_matrix_mode(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_matrix_mode");
    gl_matrix_mode(GL_ENUM_ARG(vm, args, argc, 0, "gl_matrix_mode", GL_MATRIX_MODES));
    return v_none();
}
static Value bi_gl_load_identity(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); gl_need(vm, "gl_load_identity"); gl_load_identity(); return v_none(); }
static Value bi_gl_push_matrix(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); gl_need(vm, "gl_push_matrix"); gl_push_matrix(); return v_none(); }
static Value bi_gl_pop_matrix(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); gl_need(vm, "gl_pop_matrix"); gl_pop_matrix(); return v_none(); }
static void gl_matrix16_arg(Vm *vm, Value *args, int argc, int i, const char *who, double out[16]) {
    ArrayVal *a = arg_arr(vm, args, argc, i, who);
    if (a->len < 16) vm_fail(vm, "%s expects an array of 16 numbers", who);
    for (int k = 0; k < 16; k++) out[k] = a->data[k];
}
static Value bi_gl_load_matrix(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_load_matrix");
    double m[16];
    gl_matrix16_arg(vm, args, argc, 0, "gl_load_matrix", m);
    gl_load_matrix(m);
    return v_none();
}
static Value bi_gl_mult_matrix(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_mult_matrix");
    double m[16];
    gl_matrix16_arg(vm, args, argc, 0, "gl_mult_matrix", m);
    gl_mult_matrix(m);
    return v_none();
}
static Value bi_gl_translate(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_translate");
    double x = arg_num(vm, args, argc, 0, "gl_translate"), y = arg_num(vm, args, argc, 1, "gl_translate");
    double z = argc > 2 ? arg_num(vm, args, argc, 2, "gl_translate") : 0.0;
    gl_translate(x, y, z);
    return v_none();
}
static Value bi_gl_rotate(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_rotate");
    double deg = arg_num(vm, args, argc, 0, "gl_rotate");
    double x = arg_num(vm, args, argc, 1, "gl_rotate"), y = arg_num(vm, args, argc, 2, "gl_rotate");
    double z = argc > 3 ? arg_num(vm, args, argc, 3, "gl_rotate") : 0.0;
    gl_rotate(deg, x, y, z);
    return v_none();
}
static Value bi_gl_scale(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_scale");
    double x = arg_num(vm, args, argc, 0, "gl_scale"), y = arg_num(vm, args, argc, 1, "gl_scale");
    double z = argc > 2 ? arg_num(vm, args, argc, 2, "gl_scale") : 1.0;
    gl_scale(x, y, z);
    return v_none();
}
static Value bi_gl_ortho(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_ortho");
    gl_ortho(arg_num(vm, args, argc, 0, "gl_ortho"), arg_num(vm, args, argc, 1, "gl_ortho"),
             arg_num(vm, args, argc, 2, "gl_ortho"), arg_num(vm, args, argc, 3, "gl_ortho"),
             arg_num(vm, args, argc, 4, "gl_ortho"), arg_num(vm, args, argc, 5, "gl_ortho"));
    return v_none();
}
static Value bi_gl_frustum(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_frustum");
    gl_frustum(arg_num(vm, args, argc, 0, "gl_frustum"), arg_num(vm, args, argc, 1, "gl_frustum"),
               arg_num(vm, args, argc, 2, "gl_frustum"), arg_num(vm, args, argc, 3, "gl_frustum"),
               arg_num(vm, args, argc, 4, "gl_frustum"), arg_num(vm, args, argc, 5, "gl_frustum"));
    return v_none();
}

/* ---------- immediate mode ---------- */

static Value bi_gl_begin(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_begin");
    gl_begin(GL_ENUM_ARG(vm, args, argc, 0, "gl_begin", GL_BEGIN_MODES));
    return v_none();
}
static Value bi_gl_end(Vm *vm, Value *args, int argc) { (void)args; (void)argc; gl_guard(vm); gl_need(vm, "gl_end"); gl_end(); return v_none(); }
static Value bi_gl_vertex(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_vertex");
    gl_vertex(arg_num(vm, args, argc, 0, "gl_vertex"), arg_num(vm, args, argc, 1, "gl_vertex"), 0.0);
    return v_none();
}
static Value bi_gl_vertex3(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_vertex3");
    gl_vertex(arg_num(vm, args, argc, 0, "gl_vertex3"), arg_num(vm, args, argc, 1, "gl_vertex3"),
              arg_num(vm, args, argc, 2, "gl_vertex3"));
    return v_none();
}
static Value bi_gl_color(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_color");
    gl_color(arg_num(vm, args, argc, 0, "gl_color"), arg_num(vm, args, argc, 1, "gl_color"),
             arg_num(vm, args, argc, 2, "gl_color"), 1.0);
    return v_none();
}
static Value bi_gl_color4(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_color4");
    gl_color(arg_num(vm, args, argc, 0, "gl_color4"), arg_num(vm, args, argc, 1, "gl_color4"),
             arg_num(vm, args, argc, 2, "gl_color4"), arg_num(vm, args, argc, 3, "gl_color4"));
    return v_none();
}
static Value bi_gl_tex_coord(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_tex_coord");
    gl_tex_coord(arg_num(vm, args, argc, 0, "gl_tex_coord"), arg_num(vm, args, argc, 1, "gl_tex_coord"));
    return v_none();
}
static Value bi_gl_normal(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_normal");
    gl_normal(arg_num(vm, args, argc, 0, "gl_normal"), arg_num(vm, args, argc, 1, "gl_normal"),
              arg_num(vm, args, argc, 2, "gl_normal"));
    return v_none();
}

/* ---------- textures ---------- */

static Value bi_gl_texture_create(Vm *vm, Value *args, int argc) {
    (void)args; (void)argc;
    gl_guard(vm);
    gl_need(vm, "gl_texture_create");
    return v_int(gl_texture_create());
}
static Value bi_gl_texture_bind(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_texture_bind");
    gl_texture_bind((unsigned int)arg_int(vm, args, argc, 0, "gl_texture_bind"));
    return v_none();
}
static Value bi_gl_texture_delete(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_texture_delete");
    gl_texture_delete((unsigned int)arg_int(vm, args, argc, 0, "gl_texture_delete"));
    return v_none();
}
static Value bi_gl_texture_upload(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_texture_upload");
    int w = (int)arg_int(vm, args, argc, 0, "gl_texture_upload"), h = (int)arg_int(vm, args, argc, 1, "gl_texture_upload");
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) vm_fail(vm, "gl_texture_upload: invalid size %dx%d", w, h);
    BinArg b = bin_arg(vm, args, argc, 2, "gl_texture_upload", 0);
    size_t need = (size_t)w * (size_t)h * 4u;
    if (b.len != need) {
        bin_release(&b);
        vm_fail(vm, "gl_texture_upload expects %zu bytes (w*h*4) for %dx%d, got %zu", need, w, h, b.len);
    }
    gl_texture_image_2d(w, h, b.data);
    bin_release(&b);
    return v_none();
}
static Value bi_gl_texture_param(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_texture_param");
    int pname = GL_ENUM_ARG(vm, args, argc, 0, "gl_texture_param", GL_TEX_PNAMES);
    int param = GL_ENUM_ARG(vm, args, argc, 1, "gl_texture_param", GL_TEX_PARAMS);
    gl_texture_param(pname, param);
    return v_none();
}
static Value bi_gl_texture_env(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_texture_env");
    gl_texture_env(GL_ENUM_ARG(vm, args, argc, 0, "gl_texture_env", GL_TEX_ENV_MODES));
    return v_none();
}

/* ---------- readback ---------- */

static Value bi_gl_read_pixels(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_read_pixels");
    int x = (int)arg_int(vm, args, argc, 0, "gl_read_pixels"), y = (int)arg_int(vm, args, argc, 1, "gl_read_pixels");
    int w = (int)arg_int(vm, args, argc, 2, "gl_read_pixels"), h = (int)arg_int(vm, args, argc, 3, "gl_read_pixels");
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) vm_fail(vm, "gl_read_pixels: invalid size %dx%d", w, h);
    size_t len = (size_t)w * (size_t)h * 4u;
    unsigned char *buf = (unsigned char *)malloc(len);
    if (!buf) vm_fail(vm, "gl_read_pixels: out of memory");
    if (!gl_read_pixels(x, y, w, h, buf)) {
        free(buf);
        vm_fail(vm, "gl_read_pixels failed: %s", gl_last_error());
    }
    Value out = bytes_new(buf, len);
    free(buf);
    return out;
}
static Value bi_gl_screenshot(Vm *vm, Value *args, int argc) {
    gl_guard(vm);
    gl_need(vm, "gl_screenshot");
    const char *path = arg_str(vm, args, argc, 0, "gl_screenshot");
    if (!gl_screenshot(path)) vm_fail(vm, "gl_screenshot failed: %s", gl_last_error());
    return v_int(1);
}
