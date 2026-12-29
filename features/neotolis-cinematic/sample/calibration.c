#include "calibration.h"
#include "core/nt_core.h"
#include "graphics/nt_gfx.h"
#include "input/nt_input.h"
#include "hash/nt_hash.h"
#include "window/nt_window.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static nt_pipeline_t pipeline;
static nt_pipeline_t display;
static nt_vertex_input_t input;
static nc_shot shot;

static const char vertex[] =
    "precision highp float;\n"
    "out vec2 uv;\n"
    "void main(){vec2 p=vec2(gl_VertexID==1?2.:0.,gl_VertexID==2?2.:0.);"
    "uv=(p-.5)*vec2(3.55555556,2.);gl_Position=vec4(2.*p-1.,0.,1.);}\n";

static const char fragment[] =
    "precision highp float;\n"
    "in vec2 uv; out vec4 color; layout(std140) uniform Draw { vec4 cue; };\n"
    "void main(){\n"
    "vec2 p=uv*cue.w; float t=cue.x; float d=length(p);"
    "vec3 gold=vec3(1.,.53,.12), aqua=vec3(.14,.88,.88);"
    "vec3 c=vec3(.035,.024,.09)+vec3(.15,.05,.22)*exp(-1.4*d*d);"
    "float ring=abs(length(p*vec2(1.,2.4))-.93);"
    "c+=aqua*(.5*exp(-340.*ring)+.12*exp(-25.*ring));"
    "vec2 v=(p-vec2(cue.y,.3875*sin(t)))/.175;"
    "float r=length(v);c+=gold*.44*exp(-2.*r);"
    "if(r<1.){vec3 n=vec3(v,sqrt(1.-r*r));"
    "float light=max(0.,dot(n,normalize(vec3(-.45,.7,.5))));"
    "c=gold*(.32+.76*light)+vec3(.8)*pow(light,24.)+aqua*.45*pow(r,6.);}"
    "float age=abs(t-1.57079633);"
    "for(int i=0;i<20;i++){float a=2.4*float(i);vec2 q=p-vec2(0.,.3875);"
    "q-=vec2(cos(a),sin(a))*age*(.45+.03*float(i));"
    "c+=mix(gold,aqua,fract(a))*exp(-95.*length(q))*exp(-age*2.);}"
    "c+=cue.z*vec3(.94,.83,.7)*exp(-.8*d*d);color=vec4(c,1.);}\n";

static bool draw(nc_frame frame, float state[4]) {
    state[0] = ((float)frame.index - (float)shot.marker) / (float)frame.fps * 3.2F + 1.57079633F;
    state[1] = 0.93F * cosf(state[0]);
    state[2] = frame.accent ? 1.F : 0.F;
    state[3] = 1.F - .12F * sinf(state[0]);
    nt_gfx_begin_pass(&(nt_pass_desc_t){.target=frame.target,.clear_color = {0,0,0,1}, .clear_depth = 1.F});
    nt_gfx_bind_pipeline(pipeline);
    nt_gfx_bind_vertex_input(input);
    nt_gfx_bind_uniform_block(NT_GFX_SLOT_DRAW, state, 4U * sizeof(float));
    nt_gfx_draw(0,3);
    nt_gfx_end_pass();
    if (frame.present) {
        nt_gfx_begin_pass(&(nt_pass_desc_t){.clear_depth=1.F});
        nt_gfx_bind_pipeline(display);
        nt_gfx_bind_vertex_input(input);
        nt_gfx_texture_binding_t binding = {.name=nt_hash32_str("image_source"),
            .texture=nt_gfx_render_target_color(frame.target),.sampler=NT_SAMPLER_DEFAULT};
        nt_gfx_apply_texture_bindings(&binding,1);
        nt_gfx_draw(0,3);
        nt_gfx_end_pass();
    }
    return true;
}

int nc_calibrate(nc_shot config_shot, int argc, char **argv) {
    shot = config_shot;
    if (argc != 2) return 2;
    nc_mode mode;
    if (!strcmp(argv[1],"preview")) mode = NC_PREVIEW;
    else if (!strcmp(argv[1],"export")) mode = NC_EXPORT;
    else if (!strcmp(argv[1],"delayed")) mode = NC_DELAYED;
    else return 2;
    if (nt_engine_init(&(nt_engine_config_t){.app_name="Neotolis Cinematic"}) != NT_OK) return 1;
    g_nt_window.title = "Neotolis Cinematic | Calibration";
    g_nt_window.width = mode == NC_PREVIEW ? shot.width : 320;
    g_nt_window.height = mode == NC_PREVIEW ? shot.height : 180;
    nt_window_init();
    nt_input_init();
    nt_window_set_vsync(NT_VSYNC_OFF);
    nt_gfx_desc_t config = nt_gfx_desc_defaults();
    config.max_render_targets = 1;
    nt_gfx_init(&config);
    nt_shader_t vs = nt_gfx_make_shader(&(nt_shader_desc_t){.type=NT_SHADER_VERTEX,.source=vertex,.label="calibration.vert"});
    nt_shader_t fs = nt_gfx_make_shader(&(nt_shader_desc_t){.type=NT_SHADER_FRAGMENT,.source=fragment,.label="calibration.frag"});
    nt_program_t program = nt_gfx_make_program(vs,fs,"calibration");
    nt_shader_t copy = nt_gfx_make_shader(&(nt_shader_desc_t){.type=NT_SHADER_FRAGMENT,.label="preview.frag",
        .source="precision highp float; uniform highp sampler2D image_source; out vec4 color;\n"
                "void main(){ color=texelFetch(image_source,ivec2(gl_FragCoord.xy),0); }\n"});
    nt_program_t screen = nt_gfx_make_program(vs,copy,"preview");
    display = nt_gfx_make_pipeline(&(nt_pipeline_desc_t){.program=screen,.depth_func=NT_DEPTH_ALWAYS});
    pipeline = nt_gfx_make_pipeline(&(nt_pipeline_desc_t){.program=program,.depth_func=NT_DEPTH_ALWAYS});
    input = nt_gfx_make_vertex_input(&(nt_vertex_input_desc_t){0});
    for (int i=0; i<240 && (!nt_gfx_program_ready(program) || !nt_gfx_program_ready(screen)); ++i) {
        nt_window_poll();
        nt_gfx_begin_frame(g_nt_window.fb_width,g_nt_window.fb_height);
        nt_gfx_end_frame();
        nt_window_swap_buffers();
    }
    bool ok = nt_gfx_program_ready(program) && nt_gfx_program_ready(screen) && nc_run(&shot,mode,draw);
    nt_gfx_destroy_vertex_input(input);
    nt_gfx_destroy_program(screen);
    nt_gfx_destroy_shader(copy);
    nt_gfx_destroy_program(program);
    nt_gfx_destroy_shader(fs);
    nt_gfx_destroy_shader(vs);
    nt_gfx_shutdown();
    nt_input_shutdown();
    nt_window_shutdown();
    nt_engine_shutdown();
    if (!ok) fprintf(stderr,"Calibration failed\n");
    return ok ? 0 : 1;
}
