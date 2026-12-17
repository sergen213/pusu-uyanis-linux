#version 460
#extension GL_GOOGLE_include_directive : require
#ifdef PUSU_RAY_QUERY
#extension GL_EXT_ray_query : require
#extension GL_EXT_samplerless_texture_functions : require
#endif
#ifdef PUSU_EARLY
layout(early_fragment_tests) in;
#endif
#include "material_eval.glsl"
#ifdef PUSU_RAY_QUERY
#include "ray_query.glsl"
#ifdef PUSU_PHYSICAL
#include "physical_surface.glsl"
#endif
#endif
#ifdef PUSU_WATER
#include "water.glsl" // water hook
#endif
layout(location=0) in vec3 coordinates;
layout(location=1) in vec4 vertex_color;
layout(location=2) in vec3 world_position;
layout(location=3) in vec3 world_normal;
layout(location=4) in vec2 base_uv;
layout(location=5) in vec2 lm_uv;
layout(location=6) in float fog_depth;
#ifdef PUSU_FSR_INPUTS
layout(location=7) in vec3 current_xyw;
layout(location=8) in vec3 previous_xyw;
layout(location=0) out vec2 motion;
layout(location=1) out float reactive;
#else
layout(location=0) out vec4 output_color;
#endif
void main() {
    PusuSurface s;s.position=world_position;s.normal=world_normal;s.uv=base_uv;s.light_uv=lm_uv;s.color=vertex_color;s.triangle_id=0xffffffffu;s.barycentrics=vec2(0);
#ifdef PUSU_RAY_QUERY
    vec3 dx=dFdx(s.position),dy=dFdy(s.position);
    pusu_ray_receiver_footprint=max(length(dx),length(dy));
#endif
    GpuPass p=passes[draw.pass];
#ifdef PUSU_WATER
    if((draw.flags&64u)!=0u){output_color=pusu_water(s,fog_depth);return;} // water hook
#endif
#ifndef PUSU_GUIDE
    vec4 raw=pusu_sample_coordinates(draw.pass,coordinates,-1);
#endif
#ifdef PUSU_FSR_INPUTS
    vec4 c=pusu_modulate_pass(draw.instance,draw.pass,s,raw);
    if(!pusu_pass_accepts_alpha(draw.pass,c.a))discard;
    motion=vec2(0);
    reactive=0.9;
    if((draw.flags&8u)!=0u||current_xyw.z<=0||previous_xyw.z<=0||
        !pusu_finite(current_xyw)||!pusu_finite(previous_xyw))return;
    // UV displacement toward the previous sample. The negative viewport flips Y.
    vec2 uv_delta=(previous_xyw.xy/previous_xyw.z-current_xyw.xy/current_xyw.z)*vec2(0.5,-0.5);
    if(any(greaterThan(abs(uv_delta),vec2(1)))||any(isnan(uv_delta)))return;
    motion=uv_delta;
    reactive=(draw.flags&16u)!=0u?0.8:(draw.flags&32u)!=0u?clamp(c.a,0.1,0.9):0.0;
#else
#ifdef PUSU_GUIDE
    {
#elif defined(PUSU_EARLY)
    if(false) {
#else
    if(draw.flags==4u) {
#endif
#ifndef PUSU_GUIDE
        vec4 base=pusu_modulate_pass(draw.instance,draw.pass,s,raw);
        if(!pusu_pass_accepts_alpha(draw.pass,base.a))discard;
#endif
        output_color=vec4(0);
#ifdef PUSU_PHYSICAL
        // Receiver derivatives and implicit alpha samples are complete.
        if(gl_HelperInvocation)return;
#endif
        if((p.modes.z&16u)!=0u&&(instances[draw.instance].metadata.w&8u)!=0u) {
#ifdef PUSU_RAY_QUERY
            if((frame.flags.y&32u)!=0u) {
#ifdef PUSU_PHYSICAL
                pusuShadingNormal=s.normal;
#endif
                output_color=pusu_ao_receiver(s.position,cross(dx,dy));
            }
            else
#endif
            if(instances[draw.instance].metadata.x<0xffffffu)
                output_color=vec4(0,1.0/gl_FragCoord.w,0,float(instances[draw.instance].metadata.x+1u));
            // Animated materials still receive AO but never lend color to another frame.
            if((instances[draw.instance].metadata.w&16u)!=0u)output_color.y=-output_color.y;
        }
        return;
    }
#ifndef PUSU_GUIDE
#ifdef PUSU_RAY_QUERY
#ifdef PUSU_PHYSICAL
    // An authored cube base pass (window glass) is a reflection, not a lit
    // albedo: it takes the traced mirror image below in place of its probe.
    if((p.modes.z&16u)!=0u&&p.binding.z==0u) {
        output_color=physicalSurface(s,p,raw,cross(dx,dy),fog_depth);
        return;
    }
#endif
    if(((p.modes.z&8u)!=0u||(frame.transport.x!=0u&&p.binding.z!=0u))&&frame.flags.z!=0u) {
        // The authored cube image is the window's look at every angle; a pane
        // is a mirror only in its Fresnel share. Taking the traced image at full
        // strength turned the dark recess around each pane (and the curtain
        // alpha pattern) into black stripes. Blend them in linear light.
        vec3 normal=pusu_ray_unit(cross(dx,dy)),toward=pusu_ray_unit(frame.camera_time.xyz-s.position);
        if(dot(normal,toward)<0.0)normal=-normal;
        // A smooth vertex normal can bend the mirror direction below the real
        // face at grazing angles; that ray hits the surface itself and drew
        // dotted dark bands. Reflect about the face there instead.
        PusuSurface mirror=s;
        vec3 n=pusu_ray_unit(s.normal);
        if(dot(n,normal)<0.0)n=-n;
        if(dot(normal,normal)>0.0&&(dot(n,n)==0.0||dot(reflect(-toward,n),normal)<=0.0))mirror.normal=normal;
        vec3 traced=pusu_ray_reflection(draw.instance,draw.pass,mirror,s.position-frame.camera_time.xyz,raw.rgb,0);
        float rough=p.pbr.x,ior=p.pbr.z>1.0?p.pbr.z:1.5,f0=mix(pow((ior-1.0)/(ior+1.0),2.0),1.0,p.pbr.y);
        // Fresnel limited by roughness (a rough coat never reaches full grazing
        // reflectance), and the single traced ray only for smooth finishes: it
        // has no blur of its own, so painted metal, plastic or worn steel took a
        // sharp mirror image. Rough surfaces keep their authored blurry cube.
        float c0=dot(normal,normal)>0.0?abs(dot(normal,toward)):1.0;
        float fresnel=f0+(max(1.0-rough,f0)-f0)*pow(1.0-c0,5.0);
        fresnel*=1.0-smoothstep(0.2,0.45,rough);
        // Water (smooth, IOR below 1.4) keeps its full traced reflection: its
        // look belongs to the water renderer. A wet rough wall is not water.
        if(ior<1.4&&rough<0.2)fresnel=1.0;
        raw.rgb=pusu_encode(mix(pusu_decode(raw.rgb),pusu_decode(traced),fresnel));
    }
#endif
    vec4 c=pusu_modulate_pass(draw.instance,draw.pass,s,raw);
    if(!pusu_pass_accepts_alpha(draw.pass,c.a))discard;
    vec3 legacy_albedo_proxy=c.rgb;
#ifdef PUSU_RAY_QUERY
#ifndef PUSU_PHYSICAL
    // An authored cube base pass (window glass) is drawn by this variant on
    // the physical path too: it gets the traced reflection above and nothing
    // from the legacy lighting, whose guide encoding differs.
    bool legacy=frame.transport.x==0u;
    if(legacy&&(p.modes.z&128u)!=0u&&frame.area_lights[0].center_area.w>0) {
        vec3 gain=pusu_area_lighting(s.position,cross(dx,dy));
        if(any(greaterThan(gain,vec3(0))))c.rgb=pusu_encode(pusu_decode(c.rgb)+gain);
    }
    if(legacy&&(p.modes.z&16u)!=0u&&(frame.flags.y&8u)!=0u&&(instances[draw.instance].metadata.w&4u)!=0u) {
        float contact=pusu_contact_visibility(s.position,cross(dx,dy));
        if(contact<1.0)c.rgb=pusu_encode(pusu_decode(c.rgb)*contact);
    }
    if(legacy&&(p.modes.z&16u)!=0u&&(frame.flags.y&6u)!=0u) {
        vec3 indirect=vec3(0);
        float filtered=-1.0;
        if((frame.flags.y&32u)!=0u&&(instances[draw.instance].metadata.w&8u)!=0u)
            filtered=pusu_ao_spatial(s.position,cross(dx,dy),indirect);
        float visibility=1.0;
        // A missing guide or unfiltered GI uses the fixed ray directions.
        if(filtered<0.0||((frame.flags.y&4u)!=0u&&frame.ao.w==0u))
            visibility=pusu_ray_ambient_visibility(s.position,cross(dx,dy),indirect);
        if(filtered>=0.0)visibility=filtered;
        if(visibility<1.0||any(greaterThan(indirect,vec3(0))))
            c.rgb=pusu_encode(pusu_decode(c.rgb)*(visibility+indirect));
    }
#endif
#endif
    c=pusu_fog_pass(draw.pass,c,fog_depth);
    if(frame.flags.x!=0u)c.rgb=pusu_decode(c.rgb);
#ifdef PUSU_RAY_QUERY
    if((p.modes.z&16u)!=0u&&frame.flags.w!=0u) {
        vec3 radiance=pusu_enhanced_directional(draw.instance,s,legacy_albedo_proxy);
        if(frame.flags.x!=0u)c.rgb+=radiance;
        else if(any(greaterThan(radiance,vec3(0))))c.rgb=pusu_encode(pusu_decode(c.rgb)+radiance);
    }
#endif
    output_color=c;
#endif
#endif
}
