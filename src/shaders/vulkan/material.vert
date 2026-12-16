#version 460
#extension GL_GOOGLE_include_directive : require
#include "material_eval.glsl"
// Opaque depth-only and shaded draws must agree, including subpixel snaps.
invariant gl_Position;
layout(location=0) in vec3 position;
layout(location=1) in vec2 uv;
layout(location=2) in vec2 light_uv;
layout(location=3) in vec3 normal;
layout(location=4) in vec4 color;
layout(location=0) out vec3 coordinates;
layout(location=1) out vec4 vertex_color;
layout(location=2) out vec3 world_position;
layout(location=3) out vec3 world_normal;
layout(location=4) out vec2 base_uv;
layout(location=5) out vec2 lm_uv;
layout(location=6) out float fog_depth;
#ifdef PUSU_FSR_INPUTS
layout(location=7) out vec3 current_xyw;
layout(location=8) out vec3 previous_xyw;
#endif
void main() {
    PusuSurface s;s.position=position;s.normal=normal;s.uv=uv;s.light_uv=light_uv;s.color=color;s.triangle_id=0xffffffffu;s.barycentrics=vec2(0);
    s=pusu_world_surface(draw.instance,s);
    bool ui=(draw.flags&1u)!=0u;
    coordinates=pusu_coordinates(draw.pass,s,ui?vec3(0):frame.camera_time.xyz,vec3(0));
    vertex_color=color;world_position=s.position;world_normal=s.normal;base_uv=uv;lm_uv=light_uv;
    fog_depth=abs((frame.view*vec4(s.position,1)).z);
    vec4 clip;
    if(ui){vec2 size=(draw.flags&2u)!=0u?vec2(float(draw.flags>>2),uintBitsToFloat(draw.history_layer)):vec2(1024,768);clip=vec4(s.position.x*2/size.x-1,1-s.position.y*2/size.y,s.position.z,1);}
    else clip=frame.view_projection*vec4(s.position,1);
#ifdef PUSU_FSR_INPUTS
    vec3 previous=s.position;
    if(any(notEqual(draw.previous_positions,uvec2(0)))&&uint(gl_VertexIndex)<draw.history_layer) {
        VertexWords data=VertexWords(uint64_t(draw.previous_positions.x)|(uint64_t(draw.previous_positions.y)<<32));
        int k=gl_VertexIndex*3;
        previous=vec3(data.words[k],data.words[k+1],data.words[k+2]);
    }
    current_xyw=vec3(clip.xy-clip.w*draw.clip_jitter,clip.w);
    previous_xyw=(draw.previous_projection*vec4(previous,1)).xyw;
#endif
    // Keep a PL edge just below a pixel center from rounding onto the inclusive top edge.
    if(frame.quality.x>0.0 && clip.w>0.0 && (instances[draw.instance].metadata.w&4u)!=0u) {
        float half_height=frame.quality.x, grid=frame.quality.y;
        float delta=fract((1.0-clip.y/clip.w)*half_height)-0.5;
        if(delta>0.0 && delta<=0.5*grid)clip.y-=(grid-delta)*clip.w/half_height;
    }
    clip.z=(clip.z+clip.w)*0.5;gl_Position=clip;
}
