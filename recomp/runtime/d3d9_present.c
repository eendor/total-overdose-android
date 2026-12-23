#include "d3d9_internal.h"
#include "android_perfhint.h"
#include "frame_pacer.h"
#include "recomp_diag.h"
#include "recomp_profile.h"
#include "tod_hud.h"

#include <android/log.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>

static _Atomic int g_fps_limit = -1;
static atomic_bool g_stretch_to_fill;
static atomic_uint clock_generation;

// Called by Android on activity/surface changes, between render-thread presents.
void d3d_reset_frame_clock(void) { atomic_fetch_add(&clock_generation, 1); }

void d3d_set_stretch_to_fill(bool stretch) {
    atomic_store_explicit(&g_stretch_to_fill, stretch, memory_order_relaxed);
}

void d3d_set_fps_limit(int fps) {
    if (fps < -1) fps = 0;
    if (fps > 240) fps = 240;
    if (atomic_exchange_explicit(&g_fps_limit, fps, memory_order_relaxed) != fps)
        d3d_reset_frame_clock();
    recomp_perfhint_set_target_ns(fps > 0 ? (1000000000LL / fps) : 16666667LL);
    recomp_android_log(ANDROID_LOG_INFO, "recomp", "Frame pacing: %s (setting %d)",
                       fps < 0 ? "Unlimited" : fps == 0 ? "VSync" : "capped", fps);
}

static int64_t present_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void pace_frame(D3dDevice *dev, int fps) {
    if (fps <= 0) {
        dev->pace_deadline_ns = 0;
        return;
    }
    static FramePacer pacer;   // GL thread only
    static int divisor = 1;
    int64_t now = present_now_ns();
    int64_t work_ns = dev->last_present_ns > 0 ? now - dev->last_present_ns : 0;
    if (tod_scene() == TOD_SCENE_VIDEO) work_ns = 0;   // videos run at 30 by design
    int64_t period_ns = frame_pacer_period(&pacer, fps, work_ns);
    if (pacer.divisor != divisor) {
        divisor = pacer.divisor;
        recomp_perfhint_set_target_ns(1000000000LL / fps * divisor);
        recomp_android_log(ANDROID_LOG_INFO, "recomp", "Frame pacing: steady %d FPS", fps / divisor);
    }
    if (dev->pace_deadline_ns <= 0 || now - dev->pace_deadline_ns > period_ns * 2) {
        dev->pace_deadline_ns = now + period_ns;
        return;
    }
    int64_t target = dev->pace_deadline_ns;
    if (target > now) {
        struct timespec deadline = { .tv_sec = target / 1000000000LL,
                                     .tv_nsec = target % 1000000000LL };
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL) == EINTR) {}
        now = present_now_ns();
    }
    dev->pace_deadline_ns = (now - target < period_ns) ? (target + period_ns) : (now + period_ns);
}

struct D3dCompositor {
    GLuint program, sampler, lookup;
    GLint height, source, destination, gamma;
    bool ramp_ready;
    uint16_t ramp[3][256];
};

static const char vertex_shader[] =
    "#version 300 es\n"
    "void main() {\n"
    "  vec2 corner = vec2(gl_VertexID == 1 ? 3.0 : -1.0,\n"
    "                     gl_VertexID == 2 ? 3.0 : -1.0);\n"
    "  gl_Position = vec4(corner, 0.0, 1.0);\n"
    "}\n";

static const char fragment_shader[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform sampler2D scene, ramp;\n"
    "uniform bool gamma;\n"
    "uniform vec4 source, destination;\n"
    "uniform float height;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "  vec2 p = vec2(gl_FragCoord.x, height - gl_FragCoord.y);\n"
    "  vec2 t = (p - destination.xy) / destination.zw;\n"
    "  vec3 rgb = vec3(0);\n"
    "  if (all(greaterThanEqual(t, vec2(0))) && all(lessThan(t, vec2(1)))) {\n"
    "    rgb = texture(scene, source.xy + t * source.zw).rgb;\n"
    "    if (gamma) {\n"
    "      vec3 g = (rgb * 255.0 + 0.5) / 256.0;\n"
    "      rgb = vec3(texture(ramp, vec2(g.r, .5)).r,\n"
    "                 texture(ramp, vec2(g.g, .5)).g,\n"
    "                 texture(ramp, vec2(g.b, .5)).b);\n"
    "    }\n"
    "  }\n"
    "  color = vec4(rgb, 1.0);\n"
    "}\n";

static D3dCompositor *compositor(D3dDevice *dev) {
    if (dev->compositor) return dev->compositor;
    D3dCompositor *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->program = d3d_link_program(vertex_shader, fragment_shader);
    if (!c->program) {
        free(c);
        return NULL;
    }
    glGenSamplers(1, &c->sampler);
    glSamplerParameteri(c->sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glSamplerParameteri(c->sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glSamplerParameteri(c->sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(c->sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenTextures(1, &c->lookup);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, c->lookup);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGB8, 256, 1);

    glUseProgram(c->program);
    glUniform1i(glGetUniformLocation(c->program, "scene"), 0);
    glUniform1i(glGetUniformLocation(c->program, "ramp"), 1);
    c->height = glGetUniformLocation(c->program, "height");
    c->source = glGetUniformLocation(c->program, "source");
    c->destination = glGetUniformLocation(c->program, "destination");
    c->gamma = glGetUniformLocation(c->program, "gamma");
    dev->compositor = c;
    return c;
}

void d3d_present_destroy(D3dDevice *dev) {
    D3dCompositor *c = dev->compositor;
    if (!c) return;
    glDeleteProgram(c->program);
    glDeleteSamplers(1, &c->sampler);
    glDeleteTextures(1, &c->lookup);
    free(c);
}

static void composite(D3dDevice *dev, D3dCompositor *c, const D3dSurface *surface,
                      GlesFrame frame, int width, int height,
                      bool gamma, const uint16_t ramp[3][256]) {
    glUseProgram(c->program);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, c->lookup);
    glBindSampler(1, c->sampler);
    if (gamma && (!c->ramp_ready || memcmp(c->ramp, ramp, sizeof(c->ramp)))) {
        uint8_t rgb[256][3];
        for (unsigned i = 0; i < 256; ++i)
            for (unsigned ch = 0; ch < 3; ++ch) rgb[i][ch] = (ramp[ch][i] + 128) / 257;
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 1, GL_RGB, GL_UNSIGNED_BYTE, rgb);
        memcpy(c->ramp, ramp, sizeof(c->ramp));
        c->ramp_ready = true;
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, surface->image->name);
    glBindSampler(0, c->sampler);
    const D3dLevel *level = &surface->image->sub[0];
    GlesRect src = frame.source, dst = frame.destination;
    glUniform1f(c->height, (float)height);
    glUniform4f(c->source, (float)src.left / level->width, (float)src.top / level->height,
                (float)(src.right - src.left) / level->width,
                (float)(src.bottom - src.top) / level->height);
    glUniform4f(c->destination, dst.left, dst.top, dst.right - dst.left, dst.bottom - dst.top);
    glUniform1i(c->gamma, gamma);
    glViewport(0, 0, width, height);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glBindVertexArray(dev->vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

// GL thread. d3d_record_present validated the call and sent the backbuffer's
// pending CPU writes ahead of it.
uint32_t d3d_present_frame(D3dDevice *dev, D3dSurface *surface, D3dRect from,
                           bool has_dst, D3dRect requested) {
    int width, height;
    unsigned generation = atomic_load_explicit(&clock_generation, memory_order_relaxed);
    if (dev->clock_generation != generation) {
        dev->last_present_ns = dev->pace_deadline_ns = 0;
        dev->clock_generation = generation;
    }
    // The scene's render pass ends here anyway, so the fences cost nothing.
    d3d_fence_upload_streams(dev);
    // Discard the offscreen depth/stencil tile buffer before switching to the
    // onscreen framebuffer so TBDR GPUs (PowerVR GE8320, Mali, Adreno) skip
    // writing transient depth/stencil data out to RAM every frame.
    if (dev->gl_fbo_bound && dev->gl_fbo_depth_tex) {
        static const GLenum discard_ds[] = { GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT };
        glBindFramebuffer(GL_FRAMEBUFFER, dev->framebuffer);
        glInvalidateFramebuffer(GL_FRAMEBUFFER, dev->gl_fbo_stencil ? 2 : 1, discard_ds);
    }
    int fps_limit = atomic_load_explicit(&g_fps_limit, memory_order_relaxed);
    // Capped frames also swap on vsync, which gives them an even spacing.
    int swap_iv = fps_limit >= 0 ? 1 : 0;
    if (!gles_begin_present(swap_iv, &width, &height) ||
        width <= 0 || height <= 0) return D3D_OCCLUDED;

    uint32_t surf_gen = gles_surface_generation();
    if (dev->gl_surface_gen != surf_gen) {
        dev->gl_surface_gen = surf_gen;
        d3d_invalidate_gl_cache(dev);
    }

    if (!dev->gpu_info_recorded) {
        dev->gpu_info_recorded = true;
        recomp_diag_set_gpu((const char *)glGetString(GL_RENDERER),
                            (const char *)glGetString(GL_VERSION));
    }
    GlesRect safe = gles_safe_rect(width, height);
    // An explicit guest destination still takes precedence.
    bool stretch = !has_dst && atomic_load_explicit(&g_stretch_to_fill, memory_order_relaxed);
    GlesFrame frame = gles_frame_layout((GlesRect){from.left, from.top, from.right, from.bottom},
                                        safe, width, height, stretch);
    if (has_dst) {
        frame.destination = (GlesRect){ safe.left + requested.left, safe.top + requested.top,
                                        safe.left + requested.right, safe.top + requested.bottom };
    }
    GlesRect to = frame.destination;
    if (to.right <= to.left || to.bottom <= to.top) return D3D_INVALIDCALL;
    uint16_t ramp[3][256];
    bool gamma = gles_get_gamma(ramp);

    D3dCompositor *c = gamma ? compositor(dev) : NULL;
    if (c) {
        if (!d3d_prepare_image(surface->image)) {
            d3d_invalidate_gl_cache(dev);
            return D3D_INVALIDCALL;
        }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        composite(dev, c, surface, frame, width, height, gamma, ramp);
    } else {
        if (dev->gl_read_fb_bound && surface->image->name != 0 &&
            dev->gl_read_fb_tex == surface->image->name &&
            dev->gl_read_fb_face == surface->face &&
            dev->gl_read_fb_level == surface->level &&
            surface->image->uploaded_lod == surface->image->r_lod) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, dev->read_fb);
        } else {
            if (!d3d_attach(GL_READ_FRAMEBUFFER, dev->read_fb, surface, NULL, false)) {
                dev->gl_read_fb_bound = false;
                d3d_invalidate_gl_cache(dev);
                return D3D_INVALIDCALL;
            }
            dev->gl_read_fb_bound = true;
            dev->gl_read_fb_tex = surface->image->name;
            dev->gl_read_fb_face = surface->face;
            dev->gl_read_fb_level = surface->level;
        }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        if (to.left || to.top || to.right != width || to.bottom != height) {
            const float black[] = {0, 0, 0, 1};
            glClearBufferfv(GL_COLOR, 0, black);
        }
        // Guest row zero is GL row zero. Convert to Android top-left pixels
        // once here; the touch layer inverts the very same source/dest mapping.
        // Use GL_NEAREST for 1:1 native-scale blits to avoid a 4-tap filter pass.
        bool one_to_one = (from.right - from.left) == (to.right - to.left) &&
                          (from.bottom - from.top) == (to.bottom - to.top);
        glBlitFramebuffer(from.left, from.top, from.right, from.bottom, to.left,
                          height - to.top, to.right, height - to.bottom, GL_COLOR_BUFFER_BIT,
                          one_to_one ? GL_NEAREST : GL_LINEAR);
    }
    d3d_invalidate_gl_cache(dev);
    int64_t now_ns = present_now_ns();
    // Re-applied every 2 s because Android resets affinity when the app
    // returns from the background. Pins this GL thread and the last thread
    // that recorded commands (the game's render thread).
    static int64_t affinity_due_ns;
    if (now_ns >= affinity_due_ns) {
        affinity_due_ns = now_ns + 2000000000LL;
        recomp_cpu_prefer_fast(0);
        recomp_cpu_prefer_fast(gles_last_submitter_tid());
    }
    // ADPF wants the work duration. The FPS counter needs the entire interval,
    // including eglSwapBuffers and the limiter. Mixing those clocks inflated FPS.
    int64_t previous = dev->last_present_ns;
    if (previous > 0) recomp_perfhint_frame_done(now_ns - previous);
    uint32_t draws = dev->frame_draws;
    dev->frame_draws = 0;
    if (!gles_end_present(++dev->frame, width, height)) {
        dev->last_present_ns = dev->pace_deadline_ns = 0;
        return D3D_OCCLUDED;
    }
    pace_frame(dev, fps_limit);
    dev->last_present_ns = present_now_ns();
    if (previous > 0)
        recomp_diag_record_frame(dev->last_present_ns - previous, draws,
                                 (int)surface->image->sub[0].width,
                                 (int)surface->image->sub[0].height,
                                 width, height, fps_limit, gles_get_render_scale());
    if (dev->frame == 1)
        recomp_android_log(ANDROID_LOG_INFO, "recomp",
                            "First present: source %d,%d–%d,%d -> %d,%d–%d,%d (%dx%d surface)",
                            from.left, from.top, from.right, from.bottom, to.left, to.top,
                            to.right, to.bottom, width, height);
    gles_set_presented_frame(frame);
    recomp_boot_presented();
    return S_OK;
}
