#ifndef PUSU_RAY_QUERY_GLSL
#define PUSU_RAY_QUERY_GLSL
#extension GL_EXT_ray_query : require
layout(set=0,binding=10) uniform accelerationStructureEXT pusu_tlas;
struct GpuRayInstance { uvec4 mapping; };
layout(set=0,binding=3,std430) readonly buffer RayInstances { GpuRayInstance pusu_ray_instances[]; };
// Per fragment only: material.frag writes this before any discard/divergence.
float pusu_ray_receiver_footprint=0.0;
uint traceCount=0u, candidateCount=0u;
float historyConfidence=0.0, localVariance=0.0;

bool pusu_ray_finite(float value) { return !isnan(value)&&!isinf(value); }
vec3 pusu_ray_unit(vec3 value) {
    float scale=max(max(abs(value.x),abs(value.y)),abs(value.z));
    return pusu_finite(value)&&scale>0?normalize(value/scale):vec3(0);
}
bool pusu_ray_surface_valid(PusuSurface surface) {
    return pusu_finite(surface.position)&&pusu_finite(surface.normal)&&
           !any(isnan(surface.uv))&&!any(isinf(surface.uv))&&
           !any(isnan(surface.light_uv))&&!any(isinf(surface.light_uv))&&
           !any(isnan(surface.color))&&!any(isinf(surface.color));
}
float pusu_ray_epsilon(vec3 position) {
    // Four position ULPs, not a scene-wide fraction: detailed nearby geometry
    // remains reachable even when the admitted world/ray extent is large.
    return max(frame.quality.w,max(max(abs(position.x),abs(position.y)),abs(position.z))*4.76837158203125e-7);
}
vec3 pusu_ray_origin(vec3 position,vec3 normal,vec3 direction,float epsilon) {
    return position+normal*(dot(normal,direction)>=0?epsilon:-epsilon);
}
bool pusu_ray_triangle(in rayQueryEXT query,bool committed,out uint instance_id,out uint triangle_id) {
    uint index=committed?rayQueryGetIntersectionInstanceCustomIndexEXT(query,true):rayQueryGetIntersectionInstanceCustomIndexEXT(query,false);
    uint primitive=committed?rayQueryGetIntersectionPrimitiveIndexEXT(query,true):rayQueryGetIntersectionPrimitiveIndexEXT(query,false);
    if(index>=uint(pusu_ray_instances.length()))return false;
    uvec4 record=pusu_ray_instances[index].mapping;
    if(primitive>=record.z||record.y>=uint(triangles.length())||primitive>=uint(triangles.length())-record.y)return false;
    instance_id=record.x;triangle_id=record.y+primitive;
    return instance_id<uint(instances.length())&&triangles[triangle_id].vertices.w==instance_id;
}
bool pusu_ray_candidate(in rayQueryEXT query,vec3 origin,vec3 direction,float footprint) {
    ++candidateCount;
    if(rayQueryGetIntersectionTypeEXT(query,false)!=gl_RayQueryCandidateIntersectionTriangleEXT)return false;
    uint instance_id,triangle_id;
    if(!pusu_ray_triangle(query,false,instance_id,triangle_id))return false;
    uint coverage_id=instances[instance_id].metadata.y;
    if(coverage_id>=uint(coverages.length()))return false;
    uvec4 coverage=coverages[coverage_id].passes;
    if(coverage.w==0u||coverage.x>uint(coverage_passes.length())||coverage.y>uint(coverage_passes.length())-coverage.x)return false;
    bool front=rayQueryGetIntersectionFrontFaceEXT(query,false);
    if(coverage.z==1u&&front||coverage.z==2u&&!front)return false;
    PusuSurface surface=pusu_triangle_surface(triangle_id,rayQueryGetIntersectionBarycentricsEXT(query,false));
    if(!pusu_finite(surface.position))return false;
    // Every surviving unblended LEQUAL writer establishes depth. Later EQUAL
    // or discarded masks cannot create coverage through a hole in that depth.
    for(uint ordinal=0u;ordinal<coverage.y;++ordinal) {
        uint pass_id=coverage_passes[coverage.x+ordinal];
        if(pass_id>=uint(passes.length()))return false;
        GpuPass pass=passes[pass_id];
        if((pass.modes.z&32u)!=0u||(pass.blend.z&7u)!=3u)continue;
        // No alpha test means an actual depth-writing raster pass covers even
        // with zero alpha. Unused raw UV/normal NaNs do not erase opaque depth.
        if(pass.modes.y!=0u) {
            if(pass.binding.w>=2u&&(!pusu_finite(surface.normal)||!(dot(surface.normal,surface.normal)>0)))continue;
            vec4 color=pusu_sample_pass(instance_id,pass_id,surface,origin,direction,-2.0-max(footprint,0.0));
            if(!pusu_ray_finite(color.a)||!pusu_pass_accepts_alpha(pass_id,color.a))continue;
        }
        return true;
    }
    return false;
}
float pusu_ray_visibility(vec3 position,vec3 unit_normal,vec3 direction,float extent) {
    vec3 normal=pusu_ray_unit(unit_normal),ray=pusu_ray_unit(direction);
    if(!pusu_finite(position)||dot(normal,normal)==0||dot(ray,ray)==0||
       !pusu_ray_finite(extent)||extent<=0||!pusu_ray_finite(pusu_ray_receiver_footprint))return 1.0;
    float epsilon=pusu_ray_epsilon(position);
    if(extent<=epsilon)return 1.0;
    vec3 origin=pusu_ray_origin(position,normal,ray,epsilon);
    if(!pusu_finite(origin))return 1.0;
    rayQueryEXT query;
    ++traceCount;
    rayQueryInitializeEXT(query,pusu_tlas,gl_RayFlagsTerminateOnFirstHitEXT|gl_RayFlagsCullBackFacingTrianglesEXT,
                          0xff,origin,epsilon*0.25,ray,extent);
    while(rayQueryProceedEXT(query))if(pusu_ray_candidate(query,origin,ray,pusu_ray_receiver_footprint))rayQueryConfirmIntersectionEXT(query);
    return rayQueryGetIntersectionTypeEXT(query,true)==gl_RayQueryCommittedIntersectionNoneEXT?1.0:0.0;
}
vec3 pusu_area_lighting(vec3 position,vec3 face) {
    vec3 normal=pusu_ray_unit(face);
    if(dot(normal,frame.camera_time.xyz-position)<0)normal=-normal;
    vec3 gain=vec3(0);
    float epsilon=pusu_ray_epsilon(position);
    for(int i=0;i<frame.area_lights.length();++i) {
        GpuAreaLight light=frame.area_lights[i];
        if(light.center_area.w<=0)break;
        vec3 delta=light.center_area.xyz-position;
        float distance=length(delta);
        if(!pusu_ray_finite(distance)||distance<=4.0*epsilon)continue;
        vec3 direction=delta/distance;
        float receiver=dot(normal,direction),emitter=-dot(light.normal.xyz,direction);
        if(receiver<=0||emitter<=0)continue;
        // Projected disk approximation. The far field falls as A*cos/(pi*d^2).
        float projected=light.center_area.w*emitter;
        float factor=receiver*projected/(3.14159265*distance*distance+projected);
        float visible=pusu_ray_visibility(position,normal,direction,distance-2.0*epsilon);
        gain+=pusu_decode(light.color.rgb)*(light.color.a*factor*visible);
    }
    return 0.20*min(gain,vec3(1));
}
// Short upward rays approximate ground contact under animated meshes without
// introducing a scene light. Reach is one player hull radius in world units.
float pusu_contact_visibility(vec3 position,vec3 face) {
    const float reach=11.0;
    float epsilon=pusu_ray_epsilon(position);
    vec3 n=pusu_ray_unit(face);
    if(!pusu_finite(position)||epsilon>=reach||!pusu_ray_finite(pusu_ray_receiver_footprint))return 1.0;
    if(dot(n,frame.camera_time.xyz-position)<0)n=-n;
    if(n.z<=0.0)return 1.0;
    vec3 origin=position+n*epsilon;
    vec3 up=vec3(0,0,1);
    rayQueryEXT query;
    ++traceCount;
    rayQueryInitializeEXT(query,pusu_tlas,gl_RayFlagsCullBackFacingTrianglesEXT,2,origin,epsilon*0.25,up,reach);
    while(rayQueryProceedEXT(query))
        if(pusu_ray_candidate(query,origin,up,pusu_ray_receiver_footprint))rayQueryConfirmIntersectionEXT(query);
    if(rayQueryGetIntersectionTypeEXT(query,true)==gl_RayQueryCommittedIntersectionNoneEXT)return 1.0;
    return 1.0-0.30*n.z*(1.0-smoothstep(0.0,reach,rayQueryGetIntersectionTEXT(query,true)));
}
// One cosine-weighted continuation per first hit. Stratify the six
// directions in the hit plane, independent of frame number and TLAS order.
vec3 pusu_bounce_direction(uint triangle_id,vec3 incoming,int i,out vec3 normal) {
    GpuTriangle t=triangles[triangle_id];
    mat3 model=mat3(instances[t.vertices.w].model);
    vec3 a=pusu_vertex(t.source,t.vertices.x).position;
    vec3 ab=model*(pusu_vertex(t.source,t.vertices.y).position-a);
    vec3 ac=model*(pusu_vertex(t.source,t.vertices.z).position-a);
    normal=pusu_ray_unit(cross(ab,ac));
    if(dot(normal,incoming)>0)normal=-normal;
    vec3 tangent=pusu_ray_unit(cross(abs(normal.z)<0.9?vec3(0,0,1):vec3(1,0,0),normal));
    float r2=(float(i)+0.5)/6.0,phi=2.39996323*float(i);
    return sqrt(1.0-r2)*normal+sqrt(r2)*(cos(phi)*tangent+sin(phi)*cross(normal,tangent));
}
// One deterministic rotation per receiver pixel and frame. The regular AO
// and diffuse paths keep the authored fixed axes and do not use this sequence.
vec3 pusu_ao_rotation() {
    uvec2 xy=uvec2(gl_FragCoord.xy);
    uint h=xy.x*0x9e3779b9u+xy.y*0x85ebca6bu+frame.ao.z*0xc2b2ae35u;
    h^=h>>16;h*=0x7feb352du;h^=h>>15;h*=0x846ca68bu;h^=h>>16;
    return vec3(h&1023u,(h>>10)&1023u,h>>20)*vec3(1.0/1024.0,1.0/1024.0,1.0/4096.0);
}
#ifdef PUSU_PHYSICAL
#include "physical_direct.glsl"
#include "baked_light.glsl"
#include "transport.glsl"
const float guideRange=1.0;
#else
const float guideRange=0.20;
float pusu_ray_ambient_visibility(vec3 position,vec3 face,out vec3 indirect) {
    indirect=vec3(0);
    bool receiver=draw.flags==4u;
    bool ao=(frame.flags.y&2u)!=0u,gi=(!receiver||frame.ao.w!=0u)&&(frame.flags.y&4u)!=0u;
    // One character hull width. Short-range contact only, since the base
    // material may already include baked shadows and direct illumination.
    const float radius=22.0,reach=4.0*radius;
    float epsilon=pusu_ray_epsilon(position);
    vec3 normal=pusu_ray_unit(face);
    if(!pusu_finite(position)||dot(normal,normal)==0||epsilon>=radius||
       !pusu_ray_finite(pusu_ray_receiver_footprint))return 1.0;
    if(dot(normal,frame.camera_time.xyz-position)<0)normal=-normal;
    vec3 origin=position+normal*epsilon;
    // Opposite vertex pairs of an icosahedron. Choose the hemisphere
    // facing this geometric normal. No frame seed or screen-space rotation.
    const float a=0.5257311121,b=0.8506508084;
    const vec3 axes[6]=vec3[6](vec3(0,a,b),vec3(0,-a,b),vec3(a,b,0),
                               vec3(-a,b,0),vec3(b,0,a),vec3(b,0,-a));
    vec4 rotation=vec4(0,0,0,1);
    if(receiver) {
        vec3 u=pusu_ao_rotation();
        vec2 angle=u.yz*6.28318530718;
        rotation=vec4(sqrt(1.0-u.x)*vec2(sin(angle.x),cos(angle.x)),
                      sqrt(u.x)*vec2(sin(angle.y),cos(angle.y)));
    }
    float weight=0.0,occlusion=0.0;
    for(int i=0;i<6;++i) {
        vec3 axis=axes[i];
        if(receiver)axis+=2.0*cross(rotation.xyz,cross(rotation.xyz,axis)+rotation.w*axis);
        float cosine=dot(normal,axis);
        if(cosine==0.0)continue;
        vec3 ray=axis*sign(cosine);
        weight+=abs(cosine);
        // Finish traversal for the nearest covered hit so distance
        // falloff is independent of acceleration structure traversal order.
        vec3 start=origin,throughput=vec3(abs(cosine));
        float bias=epsilon,path=0.0;
        bool second=gi&&(frame.flags.y&64u)!=0u;
        for(int segment=0;segment<(second?2:1);++segment) {
            rayQueryEXT query;
            rayQueryInitializeEXT(query,pusu_tlas,gl_RayFlagsCullBackFacingTrianglesEXT,0xff,start,bias*0.25,ray,gi?reach:radius);
            while(rayQueryProceedEXT(query))
                if(pusu_ray_candidate(query,start,ray,pusu_ray_receiver_footprint))rayQueryConfirmIntersectionEXT(query);
            if(rayQueryGetIntersectionTypeEXT(query,true)==gl_RayQueryCommittedIntersectionNoneEXT)break;
            float distance=rayQueryGetIntersectionTEXT(query,true);
            if(ao&&segment==0)occlusion+=abs(cosine)*(1.0-smoothstep(0.0,radius,distance));
            if(!gi)break;
            uint instance_id,triangle_id;
            if(!pusu_ray_triangle(query,true,instance_id,triangle_id))break;
            PusuSurface hit=pusu_triangle_surface(triangle_id,rayQueryGetIntersectionBarycentricsEXT(query,true));
            if(!pusu_ray_surface_valid(hit))break;
            // Cone covering 1/6 of a hemisphere. Diameter = 2*t*tan(acos(5/6)).
            path+=distance;
            float footprint=max(pusu_ray_receiver_footprint,1.32665*path);
            vec3 albedo;
            vec3 color=pusu_evaluate_hit(instance_id,hit,start,ray,-2.0-footprint,true,albedo).rgb;
            if(!pusu_finite(color))break;
            color=clamp(color,0,1);
            throughput*=1.0-smoothstep(0.0,reach,distance);
            indirect+=throughput*(frame.flags.x!=0u?color:pusu_decode(color));
            if(!second||segment!=0||!any(greaterThan(albedo,vec3(0))))break;
            vec3 n;
            ray=pusu_bounce_direction(triangle_id,ray,i,n);
            bias=pusu_ray_epsilon(hit.position);
            if(dot(n,n)==0||bias>=radius||!pusu_finite(ray))break;
            start=hit.position+n*bias;
            throughput*=0.20*albedo;
        }
    }
    // Retain the retail bake. Bound additional diffuse gain to 20% in linear light.
    if(weight>0.0)indirect=min(indirect*(0.20/weight),vec3(0.20));
    return weight>0.0?1.0-0.30*occlusion/weight:1.0;
}
#endif
// Single-sample receiver RGBA32F: age + visibility/2, positive clip W,
// octahedral normal as an exact 20-bit integer, stable world geometry ID + 1.
float pusu_ao_pack(vec3 n) {
    n/=abs(n.x)+abs(n.y)+abs(n.z);
    if(n.z<0.0)n.xy=(1.0-abs(n.yx))*mix(vec2(-1),vec2(1),greaterThanEqual(n.xy,vec2(0)));
    float base=frame.ao.w!=0u?256.0:1024.0;
    vec2 code=round(clamp(n.xy*0.5+0.5,0.0,1.0)*(base-1.0));
    return code.x+code.y*base;
}
vec3 pusu_ao_unpack(float code) {
    float base=frame.ao.w!=0u?256.0:1024.0;
    vec2 xy=vec2(mod(code,base),floor(code/base))*(2.0/(base-1.0))-1.0;
    vec3 n=vec3(xy,1.0-abs(xy.x)-abs(xy.y));
    if(n.z<0.0)n.xy=(1.0-abs(n.yx))*mix(vec2(-1),vec2(1),greaterThanEqual(n.xy,vec2(0)));
    return normalize(n);
}
// Joint mode keeps depth intact. Each other channel stores an exact 24-bit
// integer: 8 bits of sqrt-encoded diffuse over a 16-bit guide field.
vec4 pusu_encode_receiver(vec4 guide,vec3 diffuse) {
    if(frame.ao.w==0u)return guide;
    guide.x=floor(guide.x)*2048.0+round(clamp((fract(guide.x)*2.0-0.70)/0.30,0.0,1.0)*2047.0);
    guide.xzw+=65536.0*round(sqrt(clamp(diffuse/guideRange,0.0,1.0))*255.0);
    return guide;
}
bool pusu_ao_tap(ivec2 pixel,ivec2 size,vec3 normal,float depth,out vec4 guide,out vec3 diffuse) {
    if(any(lessThan(pixel,ivec2(0)))||any(greaterThanEqual(pixel,size)))return false;
    guide=texelFetch(images[frame.ao.x],pixel,0);
    diffuse=vec3(0);
    if(frame.ao.w!=0u) {
        vec3 rgb=floor(guide.xzw/65536.0)/255.0;
        diffuse=rgb*rgb*guideRange;
        guide.xzw=mod(guide.xzw,65536.0);
#ifdef PUSU_PHYSICAL
        // Use the same fractional precision at every age through 24.
        float halfVisibility=0.35+0.15*mod(guide.x,2048.0)/2047.0;
        guide.x=floor(guide.x/2048.0)+round(halfVisibility*524288.0)/524288.0;
#else
        guide.x=floor(guide.x/2048.0)+0.35+0.15*mod(guide.x,2048.0)/2047.0;
#endif
    }
    return guide.w==float(instances[draw.instance].metadata.x+1u)&&
           abs(abs(guide.y)-depth)<=clamp(depth*0.003,0.03,1.0)&&
           dot(normal,pusu_ao_unpack(guide.z))>0.985;
}
// The previous frame's estimate at this receiver: bilinear over the matching history texels.
// False when the pixel is off the previous view, moved too far, or no texel matches.
bool pusu_ao_history(vec3 position,vec3 normal,out vec3 irradiance,out float visibility,out float age) {
    irradiance=vec3(0);visibility=0.0;age=0.0;
    vec4 clip=frame.ao_previous_projection*vec4(position,1);
    if(!(clip.w>0.0)||any(isnan(clip))||any(isinf(clip))||any(greaterThan(abs(clip.xyz),vec3(clip.w))))return false;
    ivec2 size=textureSize(images[frame.ao.x],0);
    // Material vertex clip Z is remapped to [0,w]. Vulkan viewport height is negative.
    vec2 uv=clip.xy/clip.w*vec2(0.5,-0.5)+0.5;
    if(length(uv-gl_FragCoord.xy/vec2(size))>0.12)return false;
    vec2 pixel=uv*vec2(size)-0.5;
    ivec2 base=ivec2(floor(pixel));
    vec2 phase=fract(pixel);
    float sum=0.0,weight=0.0;
    for(int y=0;y<2;++y)for(int x=0;x<2;++x) {
        vec4 old;vec3 rgb;
        if(!pusu_ao_tap(base+ivec2(x,y),size,normal,clip.w,old,rgb))continue;
        float w=(x==0?1.0-phase.x:phase.x)*(y==0?1.0-phase.y:phase.y);
        irradiance+=w*rgb;
        sum+=w*fract(old.x)*2.0;
        age+=w*floor(old.x);
        weight+=w;
    }
    if(weight<0.25)return false;
    irradiance/=weight;visibility=sum/weight;age=round(age/weight);
    return true;
}
vec4 pusu_ao_receiver(vec3 position,vec3 face) {
    vec3 normal=pusu_ray_unit(face);
    if(dot(normal,normal)==0.0||!pusu_finite(position)||
       instances[draw.instance].metadata.x>=(frame.ao.w!=0u?0xffffu:0xffffffu))return vec4(0);
    if(dot(normal,frame.camera_time.xyz-position)<0.0)normal=-normal;
    vec3 diffuse;
#ifdef PUSU_PHYSICAL
    // A repeated frozen frame keeps this pixel's stored estimate bit for bit.
    // Only its age grows, so a still image never changes and no rays are spent.
    if((frame.ao.y&2u)!=0u&&(instances[draw.instance].metadata.w&16u)==0u) {
        ivec2 size=textureSize(images[frame.ao.x],0),pixel=ivec2(gl_FragCoord.xy);
        vec4 old;vec3 unused;
        if(pusu_ao_tap(pixel,size,normal,1.0/gl_FragCoord.w,old,unused)) {
            vec4 stored=texelFetch(images[frame.ao.x],pixel,0);
            if(floor(old.x)<30.0)stored.x+=frame.ao.w!=0u?2048.0:1.0;
            return stored;
        }
    }
    // Keep the same strata across camera cuts, motion and rest. Newly
    // exposed pixels still trace fresh paths; they never borrow invalid taps.
    if(frame.ao.w!=0u&&frame.transport.x<=3u&&
       (instances[draw.instance].metadata.w&16u)==0u)
        receiverSamples=max(1,int(frame.transport.z)/2);
    // Half the paths: once a pixel's history has settled (8 frames), it traces on alternate frames in a
    // checkerboard of 8x8 tiles (whole shader waves, so the skipped half really costs nothing) that
    // flips every frame, and carries its reprojected estimate forward in between. Each pixel still adds
    // a new path every second frame; the bounce pass was the largest cost of the frame (5 of 21 ms at 4K).
    if(frame.ao.y!=0u&&frame.ao.w!=0u&&frame.transport.x<=3u&&(instances[draw.instance].metadata.w&16u)==0u&&
       (((uint(gl_FragCoord.x)>>3)+(uint(gl_FragCoord.y)>>3)+frame.ao.z)&1u)!=0u) {
        vec3 kept;float visibility,age;
        if(pusu_ao_history(position,normal,kept,visibility,age)&&age>=8.0)
            return pusu_encode_receiver(vec4(min(age+1.0,30.0)+0.5*visibility,1.0/gl_FragCoord.w,pusu_ao_pack(normal),
                                             float(instances[draw.instance].metadata.x+1u)),kept);
    }
#endif
    float current=pusu_ray_ambient_visibility(position,face,diffuse);
    vec4 result=vec4(1.0+0.5*current,1.0/gl_FragCoord.w,pusu_ao_pack(normal),
                     float(instances[draw.instance].metadata.x+1u));
    if(frame.ao.y==0u)return pusu_encode_receiver(result,diffuse);
#ifdef PUSU_PHYSICAL
    if((instances[draw.instance].metadata.w&16u)!=0u)return pusu_encode_receiver(result,diffuse);
    // Bounce light is the whole ambient term on this path, so its estimate
    // is accumulated over frames below like the legacy signal.
#endif
    vec3 irradiance;float previous,age;
    if(!pusu_ao_history(position,normal,irradiance,previous,age))return pusu_encode_receiver(result,diffuse);
    // A moving blocker can change visibility even on a stationary receiver.
    float delta=abs(current-previous);
#ifdef PUSU_PHYSICAL
    // One or two rays per frame differ from their own mean by more than any
    // moving blocker; geometry, depth and normal tests reject stale history.
    float count=min(age+1.0,30.0);
#else
    if(delta>0.15)return pusu_encode_receiver(result,diffuse);
    float count=min(age+1.0,delta>0.075?4.0:24.0);
#endif
    if(frame.ao.w!=0u) {
        vec3 prior=irradiance;
        float change=length(prior-diffuse);
#ifdef PUSU_PHYSICAL
        // A single path can return a sunlit wall or nothing. Rejecting on
        // that difference would keep exactly the noisy samples.
        float blend=1.0-1.0/min(count,24.0);
#else
        float blend=(1.0-1.0/min(count,12.0))*(1.0-smoothstep(0.025,0.085,change));
#endif
        diffuse=mix(diffuse,prior,blend);
    }
    result.x=count+0.5*mix(previous,current,1.0/count);
    return pusu_encode_receiver(result,diffuse);
}
float pusu_ao_spatial(vec3 position,vec3 face,out vec3 indirect) {
    ivec2 pixel=ivec2(gl_FragCoord.xy);
    ivec2 size=textureSize(images[frame.ao.x],0);
    vec3 normal=pusu_ray_unit(face);
    if(dot(normal,frame.camera_time.xyz-position)<0.0)normal=-normal;
    float depth=1.0/gl_FragCoord.w;
    vec4 center;
    if(!pusu_ao_tap(pixel,size,normal,depth,center,indirect))return -1.0;
    float visibility=fract(center.x)*2.0;
    historyConfidence=clamp((floor(center.x)-1.0)/11.0,0.0,1.0);
#ifdef PUSU_PHYSICAL
    float centerWeight=referenceMode()?4.0:1.5;
#else
    const float centerWeight=4.0;
#endif
    float moment=centerWeight*visibility*visibility;
    vec3 sum=centerWeight*indirect;float support=centerWeight;
    float total=centerWeight*visibility,weight=centerWeight;
    for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x) {
        if(x==0&&y==0)continue;
        vec4 neighbor;vec3 rgb;
        if(!pusu_ao_tap(pixel+ivec2(x,y),size,normal,depth,neighbor,rgb))continue;
        float v=fract(neighbor.x)*2.0;
        float edge=smoothstep(0.02,0.08,abs(v-visibility));
#ifdef PUSU_PHYSICAL
        // A single near hit changes visibility by up to 0.22. Rejecting all
        // such neighbors isolates noisy pixels even on one continuous wall.
        if(frame.transport.x<=3u&&frame.transport.z<=4u)
            edge*=frame.transport.z<=2u?0.25:0.5;
#endif
        float w=(x==0||y==0?1.0+0.25*centerWeight:1.0)*(1.0-edge);
        if(frame.ao.w!=0u) {
            float rangeWeight=1.0-smoothstep(0.015,0.065,length(rgb-indirect)*(0.20/guideRange));
#ifdef PUSU_PHYSICAL
            if(!referenceMode())rangeWeight=max(rangeWeight,0.65);
#endif
            float tap=w*rangeWeight;
            sum+=tap*rgb;
            support+=tap;
        }
        total+=v*w;
        moment+=v*v*w;
        weight+=w;
    }
    indirect=sum/support;
    localVariance=max(0.0,moment/weight-(total/weight)*(total/weight));
    return clamp(total/weight,0.70,1.0);
}
vec3 pusu_ray_reflection(uint instance_id,uint pass_id,PusuSurface surface,vec3 incident,vec3 probe_rgb,float lod) {
    // The physical path traces every authored cube pass, captured or not.
    if(frame.flags.z==0u||((passes[pass_id].modes.z&8u)==0u&&
       (frame.transport.x==0u||passes[pass_id].binding.z==0u)))return probe_rgb;
    vec3 normal=pusu_ray_unit(surface.normal),incoming=pusu_ray_unit(incident);
    vec3 direction=reflect(incoming,normal);
    // Derivatives precede every per-pixel exit and divergent traversal.
    float spread=max(length(dFdx(direction)),length(dFdy(direction)));
    // Physical path: a rougher pane or polish reads its reflection from a wider cone.
    if(frame.transport.x!=0u)spread+=0.5*passes[pass_id].pbr.x*passes[pass_id].pbr.x;
    float initial=max(length(dFdx(surface.position)),length(dFdy(surface.position)));
    if(!pusu_ray_surface_valid(surface)||dot(normal,normal)==0||dot(incoming,incoming)==0||
       !pusu_ray_finite(spread)||!pusu_ray_finite(initial))return probe_rgb;
    // Transparent receivers need not belong to the admitted-AS bounds. The
    // camera-to-AS diagonal plus camera-to-receiver distance covers them too.
    vec3 camera_delta=surface.position-frame.camera_time.xyz;
    float camera_scale=max(max(abs(camera_delta.x),abs(camera_delta.y)),abs(camera_delta.z));
    float camera_distance=camera_scale>0?length(camera_delta/camera_scale)*camera_scale:0.0;
    float epsilon=pusu_ray_epsilon(surface.position),extent=frame.light_direction.w+camera_distance;
    if(!pusu_ray_finite(extent)||extent<=epsilon)return probe_rgb;
    vec3 origin=pusu_ray_origin(surface.position,normal,direction,epsilon);
    if(!pusu_finite(origin))return probe_rgb;
    rayQueryEXT query;
    rayQueryInitializeEXT(query,pusu_tlas,gl_RayFlagsCullBackFacingTrianglesEXT,0xff,origin,epsilon*0.25,direction,extent);
    while(rayQueryProceedEXT(query)) {
        float candidate_distance=rayQueryGetIntersectionTEXT(query,false);
        float candidate_footprint=initial+spread*candidate_distance;
        if(pusu_ray_finite(candidate_footprint)&&pusu_ray_candidate(query,origin,direction,candidate_footprint))rayQueryConfirmIntersectionEXT(query);
    }
    if(rayQueryGetIntersectionTypeEXT(query,true)==gl_RayQueryCommittedIntersectionNoneEXT)return probe_rgb;
    uint hit_instance,hit_triangle;
    if(!pusu_ray_triangle(query,true,hit_instance,hit_triangle))return probe_rgb;
    PusuSurface hit=pusu_triangle_surface(hit_triangle,rayQueryGetIntersectionBarycentricsEXT(query,true));
    if(!pusu_ray_surface_valid(hit))return probe_rgb;
    float distance=rayQueryGetIntersectionTEXT(query,true);
    float footprint=max(initial+spread*distance,epsilon);
    if(!pusu_ray_finite(footprint))return probe_rgb;
    // <=-2 is the shared evaluator's physical world-footprint convention;
    // -1 remains implicit raster sampling, nonnegative values explicit mip LOD.
    vec3 unused;
    vec4 color=pusu_evaluate_hit(hit_instance,hit,origin,direction,-2.0-footprint,false,unused);
    if(!pusu_finite(color.rgb))return probe_rgb;
    // Hit algebra accumulates linear working color in HDR mode, whereas this
    // function replaces an encoded raw sample BEFORE the receiver's algebra.
    if(frame.flags.x!=0u)color.rgb=mix(12.92*color.rgb,1.055*pow(max(color.rgb,vec3(0)),vec3(1.0/2.4))-0.055,
                                    greaterThan(color.rgb,vec3(0.0031308)));
    return color.rgb;
}
vec3 pusu_enhanced_directional(uint instance_id,PusuSurface surface,vec3 legacy_albedo_proxy) {
    if(frame.flags.w==0u||instances[instance_id].metadata.y>=uint(coverages.length()))return vec3(0);
    uint coverage_id=instances[instance_id].metadata.y;
    if(coverages[coverage_id].passes.w==0u||!pusu_ray_surface_valid(surface)||!pusu_finite(legacy_albedo_proxy))return vec3(0);
    vec3 normal=pusu_ray_unit(surface.normal),light=frame.light_direction.xyz;
    if(dot(normal,normal)==0)return vec3(0);
    float cosine=max(dot(normal,light),0.0);
    if(cosine<=0||frame.light_color.w<=0||
       !pusu_finite(pusu_ray_origin(surface.position,normal,light,pusu_ray_epsilon(surface.position)))||
       ((frame.flags.y&1u)!=0u&&!pusu_ray_finite(pusu_ray_receiver_footprint)))return vec3(0);
    float visibility=(frame.flags.y&1u)!=0u?pusu_ray_visibility(surface.position,normal,light,frame.light_direction.w):1.0;
    vec3 radiance=pusu_decode(max(legacy_albedo_proxy,vec3(0)))*frame.light_color.rgb*frame.light_color.w*cosine*visibility;
    // The material caller adds this exactly once on its eligible base pass;
    // nothing here multiplies/subtracts the original bake, grid or shadow stages.
    return radiance;
}
#endif
