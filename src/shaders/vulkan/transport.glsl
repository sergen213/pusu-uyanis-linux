// All signals are scene linear. The baked term is a boundary condition, not an
// emitter at every vertex of a path: only the terminal hit returns that term.
const float tau=6.28318530718;
bool referenceMode() { return frame.transport.x==5u; }
float pathRandom(inout uint state) {
    state=state*747796405u+2891336453u;
    uint x=((state>>((state>>28u)+4u))^state)*277803737u;
    return float((x>>22u)^x)*(1.0/4294967296.0);
}
vec3 skyRadiance(vec3 dir) {
    // No sky in the level means no incoming radiance at infinity. Sky is
    // sampled only on a full-extent miss, never on a short AO miss.
    float elevation=clamp(dir.z,0.0,1.0);
    vec3 horizon=frame.fog_parameters.w!=0.0?pusu_decode(frame.fog_color.rgb):vec3(0.18);
    return frame.optics.z*mix(horizon,vec3(0.16,0.20,0.26),elevation)*smoothstep(-0.05,0.15,dir.z);
}
vec3 hemisphere(vec3 n,float radius2,float angle) {
    vec3 t=normalize(cross(abs(n.z)<0.95?vec3(0,0,1):vec3(1,0,0),n));
    return n*sqrt(max(0.0,1.0-radius2))+sqrt(radius2)*(cos(angle)*t+sin(angle)*cross(n,t));
}
vec3 glossyDirection(vec3 n,vec3 view,float roughness,float u,float angle) {
    float a=roughness*roughness;
    vec3 h=hemisphere(n,a*a*u/max(1.0-u+a*a*u,1e-6),angle);
    return reflect(-view,h);
}
// GGX NDF sampling: cancel D and convert the half-vector PDF to solid angle.
vec3 glossyWeight(vec3 n,vec3 view,vec3 ray,vec3 paint,vec4 mat) {
    float nv=dot(n,view),nl=dot(n,ray);
    if(min(nv,nl)<=0.0)return vec3(0);
    vec3 h=normalize(view+ray);
    float a=max(mat.x*mat.x,0.0025),a2=a*a;
    float sv=sqrt(nv*nv*(1.0-a2)+a2),sl=sqrt(nl*nl*(1.0-a2)+a2);
    float vh=max(0.0,dot(view,h));
    return physicalFresnel(paint,mat,vh)*(2.0*nl*vh/max(dot(n,h)*(nl*sv+nv*sl),1e-8));
}
// Smooth shading normal on the viewed side of the geometric one. Where the
// interpolated normal leans too far from the face (or is missing) the face wins.
vec3 pusu_shading_normal(vec3 smooth_normal,vec3 facet,vec3 view) {
    vec3 n=pusu_ray_unit(smooth_normal);
    if(dot(n,facet)<0.0)n=-n;
    return dot(n,facet)<0.25||dot(n,view)<=0.0?facet:n;
}
// A direction sampled around a smooth normal may dip under the real face:
// mirror it back above the face instead of shooting into the surface.
vec3 pusu_above(vec3 ray,vec3 facet) {
    float below=dot(ray,facet);
    return below<0.0?ray-2.0*below*facet:ray;
}
vec3 tracedSky=vec3(0);
// Footprint growth per unit distance of a reflection ray (radians, roughly).
float pusuSpecularSpread=0.004;
vec3 tracePath(vec3 pos,vec3 normal,vec3 ray,int limit,bool specular,inout uint seed,out float occlusion) {
    vec3 sum=vec3(0),throughput=vec3(1);
    occlusion=0.0;
    float cone=pusu_ray_receiver_footprint;
    for(int bounce=0;bounce<limit;++bounce) {
        float eps=pusu_ray_epsilon(pos);
        vec3 origin=pos+normal*eps;
        rayQueryEXT q;
        ++traceCount;
        rayQueryInitializeEXT(q,pusu_tlas,gl_RayFlagsCullBackFacingTrianglesEXT,0xff,origin,eps*0.25,ray,frame.light_direction.w);
        while(rayQueryProceedEXT(q))if(pusu_ray_candidate(q,origin,ray,cone))rayQueryConfirmIntersectionEXT(q);
        if(rayQueryGetIntersectionTypeEXT(q,true)==gl_RayQueryCommittedIntersectionNoneEXT) {
            // Sky light is direct light in the bake. A diffuse gather must not
            // collect it a second time; reflections still see the sky.
            vec3 sky=specular?throughput*skyRadiance(ray):vec3(0);
            tracedSky+=sky;
            sum+=sky;
            break;
        }
        float distance=rayQueryGetIntersectionTEXT(q,true);
        if(bounce==0)occlusion=1.0-smoothstep(0.0,frame.optics.x,distance);
        uint id,tri;
        if(!pusu_ray_triangle(q,true,id,tri))break;
        // A bake that already holds soft light holds the level's own occlusion
        // too; only characters and props, which it never saw, occlude again.
        if(bounce==0&&bakedSoftLight()&&(instances[id].metadata.w&4u)!=0u)occlusion=0.0;
        PusuSurface hit=pusu_triangle_surface(tri,rayQueryGetIntersectionBarycentricsEXT(q,true));
        if(!pusu_ray_surface_valid(hit))break;
        cone+=distance*(specular?pusuSpecularSpread:0.15);
        vec3 paint;
        vec3 baked=pusu_evaluate_hit(id,hit,origin,ray,-2.0-cone,true,paint).rgb;
        if(!pusu_finite(baked))break;
        if(frame.flags.x==0u)baked=pusu_decode(baked);
        vec4 material=passes[instances[id].ranges.x].pbr;
        // A lamp face seen by a diffuse ray is that lamp's direct light, which
        // the bake already put on the receiver. Only reflections show it.
        if(!specular&&material.w>0.0&&!referenceMode())break;
        bool last=bounce+1==limit||!any(greaterThan(paint,vec3(0)));
        // With no explicit emitters every hit returns its bake, which holds its
        // direct light and a flat ambient floor standing in for all bounced light.
        // A further hit traces part of that bounce, so the floor it replaces is
        // taken back out once per continued bounce. Only returning the last hit
        // used to drop the first hit's own light (a sunlit floor seen from shade).
        const bool bakedOnly=!hasDirectSources();
        if(bakedOnly) {
            vec3 floorLight=bounce>0?pusu_decode(vec3(lightData[0].w)):vec3(0);
            sum+=throughput*(max(baked,vec3(0))-floorLight+paint*material.w);
            if(last)break;
        }
        vec3 facet;
        pusu_bounce_direction(tri,ray,0,facet);
        if(dot(facet,facet)==0.0)break;
        // Shade with the interpolated vertex normal so low-poly curves light
        // smoothly; the triangle's own normal still offsets the next ray.
        vec3 shading=pusu_shading_normal(hit.normal,facet,-ray);
        if(!bakedOnly) {
            float visibility;
            vec3 outgoing=physicalDirect(hit.position,shading,facet,-ray,paint,material,1,visibility);
            // Quads sampled explicitly by NEE must not also contribute on a diffuse hit.
            bool explicitLight=false;
            if(!specular&&material.w>0.0) {
                for(int i=0;i<frame.area_lights.length();++i) {
                    GpuAreaLight light=frame.area_lights[i];
                    if(light.center_area.w<=0.0)break;
                    if(light.normal.w==0.0&&light.axis_u.w==float(instances[id].metadata.x+1u))explicitLight=true;
                }
            }
            if(!explicitLight)outgoing+=paint*material.w;
            if(last)outgoing+=max(baked,vec3(0));
            sum+=throughput*outgoing;
            if(last)break;
        }
        pos=hit.position;normal=facet;
        vec3 f=physicalFresnel(paint,material,max(0.0,-dot(shading,ray)));
        float probability=referenceMode()?clamp(max(f.r,max(f.g,f.b)),0.05,0.95):0.0;
        specular=pathRandom(seed)<probability;
        float u=pathRandom(seed),angle=tau*pathRandom(seed);
        if(specular) {
            vec3 view=-ray;
            ray=glossyDirection(shading,view,material.x,u,angle);
            if(dot(ray,normal)<=0.0)break;
            throughput*=glossyWeight(shading,view,ray,paint,material)/probability;
        } else {
            ray=pusu_above(hemisphere(shading,u,angle),normal);
            throughput*=paint*(1.0-f)*((1.0-material.y)/(1.0-probability));
        }
        if(referenceMode()&&bounce>=2) {
            float survival=clamp(max(throughput.r,max(throughput.g,throughput.b)),0.05,0.95);
            if(pathRandom(seed)>=survival)break;
            throughput/=survival;
        }
    }
    // A floor taken out where the next hit is darker than it must not go below zero.
    return max(sum,vec3(0));
}
// Joint filtering distributes paths across nearby receivers, never skipping
// a receiver: a new blocker must be visible even at a fixed camera.
int receiverSamples=0;
// False: trace occlusion only, return no gathered bounce (see physicalSurface).
bool pusuGatherBounce=true;
// Interpolated vertex normal of the pixel being shaded, zero when unknown.
vec3 pusuShadingNormal=vec3(0);
float pusu_ray_ambient_visibility(vec3 position,vec3 face,out vec3 indirect) {
    indirect=vec3(0);
    vec3 n=pusu_ray_unit(face);
    if(dot(n,n)==0.0)return 1.0;
    vec3 toward=frame.camera_time.xyz-position;
    if(dot(n,toward)<0.0)n=-n;
    // Gather around the smooth normal, start every ray off the real face.
    vec3 around=dot(pusuShadingNormal,pusuShadingNormal)>0.0?
        pusu_shading_normal(pusuShadingNormal,n,pusu_ray_unit(toward)):n;
#ifdef PUSU_EARLY
#ifdef PUSU_GUIDE
    const bool guide=true;
#else
    const bool guide=false;
#endif
#else
    bool guide=draw.flags==4u;
#endif
    bool gi=(frame.flags.y&4u)!=0u&&(!guide||frame.ao.w!=0u)&&pusuGatherBounce;
    int depth=(frame.flags.y&64u)==0u?1:referenceMode()?8:frame.transport.x>=4u?3:2;
    int count=guide&&receiverSamples>0?receiverSamples:int(frame.transport.z);
    uint seed=17u;
    if(referenceMode()||guide)seed=uint(gl_FragCoord.x)*19937u+uint(gl_FragCoord.y)*62003u;
    if(referenceMode())seed+=frame.transport.w*1299709u;
    // Decorrelate nearby rays without white-noise clusters. A 3x3 footprint
    // covers nine angular strata and the radial sequence runs across them.
    vec2 xi=vec2(0.5,0);
    if(guide&&!referenceMode()) {
        vec2 p=floor(gl_FragCoord.xy);
        xi=fract(vec2(dot(p,vec2(0.75487767,0.56984029)),dot(p,vec2(1.0,3.0))/9.0)+0.5);
        // With a valid history every frame contributes new directions. Each
        // 3x3 block shifts its strata by its own whole step per frame: the
        // block still covers all nine, but no screen-wide diagonal pattern
        // survives accumulation (a common shift kept it as visible stripes).
        if(frame.ao.y!=0u) {
            uvec2 block=uvec2(p)/3u;
            uint h=block.x*0x9e3779b9u^block.y*0x85ebca6bu^frame.ao.z*0xc2b2ae35u;
            h^=h>>16;h*=0x7feb352du;h^=h>>15;h*=0x846ca68bu;h^=h>>16;
            xi=fract(xi+vec2(float(h&1023u)/1024.0,float((h>>10)%9u)/9.0));
            seed+=frame.ao.z*1299709u;
        }
    }
    float rotation=tau*(referenceMode()?pathRandom(seed):xi.y);
    float blocked=0.0;
    for(int i=0;i<count;++i) {
        float u=(float(i)+(referenceMode()?pathRandom(seed):xi.x))/float(count);
        vec3 ray=pusu_above(hemisphere(around,u,rotation+2.39996323*float(i)),n);
        float occ;
        // One path into a lamp face must not outweigh every other frame.
        if(gi)indirect+=min(tracePath(position,n,ray,depth,false,seed,occ),vec3(referenceMode()?1e6:1.0));
        else if(bakedSoftLight()) {
            float t=bakedTrace(position+n*pusu_ray_epsilon(position),ray,frame.optics.x,objectMask,true);
            occ=t>=0.0?1.0-smoothstep(0.0,frame.optics.x,t):0.0;
        } else occ=1.0-pusu_ray_visibility(position,n,ray,frame.optics.x);
        blocked+=occ;
    }
    indirect/=float(count);
    return (frame.flags.y&2u)!=0u?1.0-0.22*blocked/float(count):1.0;
}
