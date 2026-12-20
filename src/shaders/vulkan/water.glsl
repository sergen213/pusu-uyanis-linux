#ifndef PUSU_WATER_GLSL
#define PUSU_WATER_GLSL
// Enhanced water surface (settings water_quality=1, Vulkan). Ported from OpenUnderworld's Enhanced water
// (render/shaders/water.frag, waves.glsl, water_surface.glsl), whose base is "Realistic Water with Traced and Simple
// Reflection and Refraction V2" by smallcableboi (godotshaders.com, CC0): Schlick Fresnel, two crossing value-noise
// normal layers, a marched refraction with a depth-scaled offset fallback, absorption and in-scatter along the
// refracted path, marched screen-space reflection, a soft waterline, GGX glints, bed caustics and the interactive
// wave field. Not ported: open-sea spectra, whitecaps, tessellation and the view from below; nothing in this game
// puts the camera under water. Lengths are metres times kWaterM world units. Shading is in linear light.
// The colour model keeps each authored liquid: its base pass tint is the colour deep water tends to, its authored
// opacity is the share of the bed hidden through 0.4 m of water, and its cube capture is the reflection fallback.
struct WaterBody {
    vec4 flow;    // xy drift in world units per second, z kind (1 still, 2 flowing, 3 sea), w ripple slope scale
    vec4 shape;   // x swell height, y surface z, z lattice columns, w lattice rows
    vec4 lattice; // xy minimum, zw reciprocal size of the light lattice
    vec4 extra;   // x first light sample
};
layout(set=1,binding=0,std140) uniform Water {
    vec4 ray_x; vec4 ray_y; vec4 ray_z; // world = camera + view depth * (ray_z + ndc.x * ray_x + ndc.y * ray_y)
    vec4 screen;      // scene width, height and their reciprocals
    vec4 clock;       // seconds, caustic strength, debug view, reserved
    vec4 ripple;      // wave field: world corner xy, world units per cell, rest surface z
    vec4 ripple_info; // cells per side, 1 while the field runs, surface z tolerance, reserved
    vec4 detail;      // detail field: world corner xy, world units per cell, 1 while it runs (same cells per side)
    WaterBody bodies[8];
    vec4 lights[576]; // two per lattice sample: direction to the light and directed luminance, directed rgb and ambient luminance
} water;
layout(set=1,binding=1) uniform sampler2D water_scene;    // the scene behind the water, in the target's own encoding
layout(set=1,binding=2) uniform sampler2D water_depth;    // its view depth in world units, 1e30 where open
layout(set=1,binding=3) uniform sampler2D water_ripples;  // r height, gb slope, a whitewater
layout(set=1,binding=4) uniform sampler2D water_caustics; // light gain on a bed plane, tile mean 1
layout(set=1,binding=5) uniform sampler2D water_noise;    // calm-surface noise tile: height, gradient
layout(set=1,binding=6) uniform sampler2D water_detail;   // detail field: r curvature, gb slope, a whitewater

const float kWaterM=55.0;
const float kWaterPi=3.14159265;
const float kWaterIor=1.333;
const float kWaterF0=0.02; // ((1.333 - 1) / (1.333 + 1))^2
const float kWaterOpen=1.0e8;
const float kWaterCausticTile=6.6*kWaterM;

float waterLattice(vec2 c) {
    uvec2 q=uvec2(ivec2(c));
    uint n=(q.x*1597334677u)^(q.y*3812015801u);
    n=(n^(n>>15))*2246822519u;
    return float(n>>8)*(1.0/16777216.0);
}
vec3 waterNoise(vec2 p) { // value noise in [0, 1] and its gradient
    vec2 i=floor(p),f=fract(p);
    vec2 u=f*f*(3.0-2.0*f),du=6.0*f*(1.0-f);
    float a=waterLattice(i),b=waterLattice(i+vec2(1,0)),c=waterLattice(i+vec2(0,1)),d=waterLattice(i+vec2(1,1));
    float k=a-b-c+d;
    return vec3(a+(b-a)*u.x+(c-a)*u.y+k*u.x*u.y,du*vec2(b-a+k*u.y,c-a+k*u.x));
}
// Four octaves of value noise from the tile (water_noise.frag): x in base lattice cells, z the height, gradient per
// cell. Its mip chain fades octaves finer than a few pixels to their mean, so far water does not shimmer.
vec3 waterFbm(vec2 x) { return texture(water_noise,x*(1.0/8.0)).rgb; }
const mat2 kWaterRot=mat2(0.8,0.6,-0.6,0.8);
const float kWaterLambdaA=2.0*kWaterM,kWaterLambdaB=1.4*kWaterM;
const float kWaterNormalAmp=0.12*kWaterM;
vec3 waterLayerA(vec2 p,float t) {
    vec3 n=waterFbm(p/kWaterLambdaA+t*vec2(0.10,0.02));
    return vec3(n.x,n.yz*(kWaterNormalAmp/kWaterLambdaA));
}
vec3 waterLayerB(vec2 p,float t) {
    vec3 n=waterFbm(kWaterRot*p/kWaterLambdaB+t*vec2(-0.04,0.12));
    return vec3(n.x,transpose(kWaterRot)*n.yz*(kWaterNormalAmp/kWaterLambdaB));
}
// The interactive field at world p: xy the height gradient, z the height, w its Laplacian (negative on crests).
// Faded over the window's outer 4 %, where its absorbing sponge lives.
vec4 waterField(vec2 p,float surface_z,float weight) {
    if(weight<=0.0||water.ripple_info.y<0.5||abs(surface_z-water.ripple.w)>water.ripple_info.z)return vec4(0.0);
    float inv=1.0/(water.ripple.z*water.ripple_info.x);
    vec2 uv=(p-water.ripple.xy)*inv;
    vec2 in2=min(uv,1.0-uv);
    float fade=smoothstep(0.0,0.04,min(in2.x,in2.y));
    if(fade==0.0)return vec4(0.0);
    float d=1.5*water.ripple.z,du=d*inv;
    vec4 c=textureLod(water_ripples,uv,0.0);
    float sx0=textureLod(water_ripples,uv-vec2(du,0.0),0.0).g,sx1=textureLod(water_ripples,uv+vec2(du,0.0),0.0).g;
    float sy0=textureLod(water_ripples,uv-vec2(0.0,du),0.0).b,sy1=textureLod(water_ripples,uv+vec2(0.0,du),0.0).b;
    return fade*weight*vec4(c.gb,c.r,(sx1-sx0+sy1-sy0)/(2.0*d));
}
float waterFieldFoam(vec2 p,float surface_z) {
    if(water.ripple_info.y<0.5||abs(surface_z-water.ripple.w)>water.ripple_info.z)return 0.0;
    vec2 uv=(p-water.ripple.xy)/(water.ripple.z*water.ripple_info.x);
    vec2 in2=min(uv,1.0-uv);
    return smoothstep(0.0,0.04,min(in2.x,in2.y))*textureLod(water_ripples,uv,0.0).a;
}
// Catmull-Rom from five bilinear taps (the corner taps dropped): an interpolating, C1 reconstruction, so ripple
// crests a few cells wide stay round and keep their height instead of the facets and kinks of plain bilinear.
vec4 waterCatmullRom(sampler2D tex,vec2 uv,float size) {
    vec2 pos=uv*size,tc=floor(pos-0.5)+0.5,f=pos-tc;
    vec2 w0=f*(-0.5+f*(1.0-0.5*f)),w1=1.0+f*f*(-2.5+1.5*f),w2=f*(0.5+f*(2.0-1.5*f)),w3=f*f*(-0.5+0.5*f);
    vec2 w12=w1+w2,t0=(tc-1.0)/size,t3=(tc+2.0)/size,t12=(tc+w2/w12)/size;
    vec4 r=textureLod(tex,vec2(t12.x,t0.y),0.0)*(w12.x*w0.y)+textureLod(tex,vec2(t0.x,t12.y),0.0)*(w0.x*w12.y)+
           textureLod(tex,t12,0.0)*(w12.x*w12.y)+textureLod(tex,vec2(t3.x,t12.y),0.0)*(w3.x*w12.y)+
           textureLod(tex,vec2(t12.x,t3.y),0.0)*(w12.x*w3.y);
    return r/(w12.x*w0.y+w0.x*w12.y+w12.x*w12.y+w3.x*w12.y+w12.x*w3.y);
}
// The detail field at world p (water.hpp water_field::detail_*): x curvature (negative on crests), yz the height
// gradient, w whitewater; faded over its window's outer 6 % and where a pixel spans more than about two of its cells.
vec4 waterDetail(vec2 p,float surface_z,float footprint) {
    if(water.detail.w<0.5||abs(surface_z-water.ripple.w)>water.ripple_info.z)return vec4(0.0);
    float extent=water.detail.z*water.ripple_info.x;
    vec2 uv=(p-water.detail.xy)/extent;
    vec2 in2=min(uv,1.0-uv);
    float fade=smoothstep(0.0,0.06,min(in2.x,in2.y))*(1.0-smoothstep(1.0,2.5,footprint/water.detail.z));
    if(fade<=0.0)return vec4(0.0);
    return fade*waterCatmullRom(water_detail,uv,water.ripple_info.x).rgba;
}
float waterDetailCurvature(vec2 p,float surface_z) { // one bilinear tap, for the bed light under the ripples
    if(water.detail.w<0.5||abs(surface_z-water.ripple.w)>water.ripple_info.z)return 0.0;
    vec2 uv=(p-water.detail.xy)/(water.detail.z*water.ripple_info.x);
    vec2 in2=min(uv,1.0-uv);
    return smoothstep(0.0,0.06,min(in2.x,in2.y))*textureLod(water_detail,uv,0.0).r;
}
// Cellular noise: x distance to the nearest feature point, y to the second, z the nearest cell's hash.
vec3 waterCells(vec2 x) {
    vec2 i=floor(x),f=fract(x);
    float d1=8.0,d2=8.0,h1=0.0;
    for(int j=-1;j<=1;++j)for(int k=-1;k<=1;++k) {
        vec2 c=i+vec2(k,j);
        float a=waterLattice(c),b=waterLattice(c+vec2(37.0,11.0));
        vec2 r=vec2(k,j)+vec2(a,b)*0.9+0.05-f;
        float d=dot(r,r);
        if(d<d1){d2=d1;d1=d;h1=waterLattice(c+vec2(5.0,71.0));}else if(d<d2)d2=d;
    }
    return vec3(sqrt(d1),sqrt(d2),h1);
}
// One size of open bubbles in froth, cells of the caller's size: x 1 inside an open bubble (the water shows), y its
// bright lip. `open` is the share of cells holding one, `drained` (0 fresh .. 1) widens them; each bubble draws its
// own radius and lip brightness from its cell's hash. `aa` is a pixel in cell units.
vec2 waterBubbles(vec2 x,float open,float drained,float aa) {
    vec3 c=waterCells(x);
    float h2=fract(c.z*7.31+0.17),h3=fract(c.z*13.7+0.41);
    float present=smoothstep(c.z-0.08,c.z+0.08,open);
    float r=(0.14+0.34*drained)*(0.55+0.9*h2);
    float inside=smoothstep(r-aa,r+aa,c.x);
    return present*vec2(1.0-inside,(inside-smoothstep(r+aa,r+aa+0.12,c.x))*(0.3+0.7*h3));
}
// Whitewater as foam, not a sheet: density (0..1, the fields' whitewater) decides how much of the foam is left. As
// in photographs of froth on still water: fresh froth is a dense, lumpy white body with only fine dark specks; as it
// drains, open bubbles of mixed sizes (2.4, 1.1 and 0.5 cm cells, which size dominates varying from place to place)
// appear, grow and join into lace, each with a lip of its own brightness; warped noise (11, 4.5 and 2 cm) cuts the
// edge into clumps and loose islands. Nothing here is centred on the impact. `q` in metres, `pixel` metres per pixel.
// Returns coverage in x, lip brightness in y and the froth's lumpy shade in z.
vec3 waterFoamPattern(vec2 q,float density,float pixel) {
    vec2 warp=vec2(waterNoise(q/0.06+vec2(1.7,9.2)).x,waterNoise(q/0.06+vec2(8.3,2.8)).x)-0.5;
    q+=0.03*warp;
    float m=0.55*waterNoise(q/0.11+vec2(3.1,7.7)).x+0.3*waterNoise(q/0.045+vec2(-5.3,2.9)).x+0.15*waterNoise(q/0.02).x;
    float arg=density-(1.0-m)-0.05;
    float aa=max(9.0*pixel,1e-3); // the noise's slope over a pixel (no derivatives: this runs in a branch)
    float island=smoothstep(-aa,aa,arg)*smoothstep(0.0,0.06,density);
    if(island<=0.0)return vec3(0.0);
    float drained=1.0-density;
    float mix_big=smoothstep(0.3,0.7,waterNoise(q/0.07+vec2(2.3,5.9)).x);
    // Bubbles under about two pixels are left to the mean below, so distant foam does not shimmer.
    float r0=smoothstep(0.8,2.0,0.024/pixel),r1=smoothstep(0.8,2.0,0.011/pixel),r2=smoothstep(0.8,2.0,0.005/pixel);
    vec2 b0=r0>0.0?waterBubbles(q/0.024+vec2(1.3,7.1),(1.1*drained-0.1)*mix_big,drained,1.5*pixel/0.024):vec2(0.0);
    vec2 b1=r1>0.0?waterBubbles(q/0.011+vec2(17.0,9.0),1.2*drained+0.08,drained,1.5*pixel/0.011):vec2(0.0);
    vec2 b2=r2>0.0?waterBubbles(q/0.005+vec2(3.7,2.2),0.9*drained+0.15*(1.0-mix_big)+0.05,0.7*drained,1.5*pixel/0.005):vec2(0.0);
    float hole=max(max(b0.x*r0,b1.x*r1),b2.x*r2);
    float lip=max(max(b0.y*r0,b1.y*r1),b2.y*r2)*(1.0-hole);
    // The unresolved sizes' share of open water, so far foam drains as near foam does.
    hole=1.0-(1.0-hole)*(1.0-0.3*drained*(3.0-r0-r1-r2)/3.0);
    // An open bubble's cap still holds a little white; the froth body is lumpy, soft clumps 1 to 3 cm across.
    float lump=0.6*waterNoise(q/0.03+vec2(4.1,1.3)).x+0.4*waterNoise(q/0.012+vec2(9.7,6.1)).x;
    return vec3(island*(1.0-0.88*hole),island*lip,0.8+0.25*lump);
}
vec3 waterWorld(vec2 uv,float view_depth) {
    vec2 ndc=vec2(2.0*uv.x-1.0,1.0-2.0*uv.y);
    return frame.camera_time.xyz+view_depth*(water.ray_z.xyz+ndc.x*water.ray_x.xyz+ndc.y*water.ray_y.xyz);
}
float waterEdgeFade(vec2 uv,float size) {
    vec2 e=clamp(min(uv,1.0-uv)/size,0.0,1.0);
    return e.x*e.y;
}
// A ray in clip space is a straight line too: one transform for its start and one for its direction.
bool waterBehind(vec4 clip,out vec2 uv,out bool inside) { // the point lies behind the copied scene at its pixel
    uv=vec2(clip.x/max(clip.w,1e-4)*0.5+0.5,0.5-0.5*clip.y/max(clip.w,1e-4));
    inside=clip.w>0.0&&all(greaterThan(uv,vec2(0.0)))&&all(lessThan(uv,vec2(1.0)));
    return textureLod(water_depth,uv,0.0).r<clip.w;
}
// The march for refraction and reflection: quadratic steps out to max_t, then a binary refinement between the last
// two. Fails when the ray leaves the screen, reaches max_t, or the refined crossing lies more than `thick` behind
// the surface found there (a foreground object in front of the ray, not the surface it reaches).
bool waterTrace(vec3 p,vec3 d,float max_t,float thick,int steps,out vec2 hit_uv,out float hit_t) {
    float prev=0.0;
    bool inside;
    vec2 uv;
    hit_uv=vec2(0.0);hit_t=0.0;
    vec4 start=frame.view_projection*vec4(p,1.0),along=frame.view_projection*vec4(d,0.0);
    for(int i=1;i<=steps;++i) {
        float s=float(i)/float(steps),t=s*s*max_t;
        bool behind=waterBehind(start+along*t,uv,inside);
        if(!inside)return false;
        if(behind) {
            float lo=prev,hi=t;
            for(int b=0;b<3;++b) {
                float mid=0.5*(lo+hi);
                if(waterBehind(start+along*mid,uv,inside))hi=mid;else lo=mid;
            }
            vec4 hit=start+along*hi;
            waterBehind(hit,hit_uv,inside);
            if(hit.w-textureLod(water_depth,hit_uv,0.0).r>thick+0.05*hi)return false;
            hit_t=hi;
            return inside;
        }
        prev=t;
    }
    return false;
}
float waterGgxD(float nh,float a) {
    float a2=a*a,d=nh*nh*(a2-1.0)+1.0;
    return a2/(kWaterPi*d*d);
}
float waterSmithV(float nv,float nl,float a) {
    float a2=a*a;
    return 0.5/max(nl*sqrt(nv*nv*(1.0-a2)+a2)+nv*sqrt(nl*nl*(1.0-a2)+a2),1e-5);
}
float waterSchlick(float c) { return kWaterF0+(1.0-kWaterF0)*pow(1.0-clamp(c,0.0,1.0),5.0); }
float waterSpecular(vec3 n,vec3 v,vec3 l,float a) {
    vec3 h=normalize(l+v);
    float nl=max(dot(n,l),0.0),nv=max(dot(n,v),1e-3);
    return waterGgxD(max(dot(n,h),0.0),a)*waterSmithV(nv,nl,a)*nl*waterSchlick(dot(v,h));
}
vec3 waterLinear(vec3 c) { return frame.flags.x!=0u?max(c,vec3(0.0)):pusu_decode(clamp(c,0.0,1.0)); }
float waterLuminance(vec3 c) { return dot(c,vec3(0.2126,0.7152,0.0722)); }
#ifdef PUSU_RAY_QUERY
// The refracted ray traced through the world where the screen march loses it (it leaves the screen or passes behind
// a foreground object): the colour of the first opaque surface and the length of water crossed. `footprint` is the
// pixel's width on the surface; derivatives must come from the caller, this runs per pixel.
bool waterRayRefraction(vec3 p,vec3 d,float max_t,float footprint,float dist,out vec3 colour,out float t) {
    colour=vec3(0.0);t=0.0;
    float epsilon=pusu_ray_epsilon(p);
    vec3 origin=p+d*epsilon*4.0;
    rayQueryEXT query;
    rayQueryInitializeEXT(query,pusu_tlas,gl_RayFlagsCullBackFacingTrianglesEXT,0xff,origin,epsilon*0.25,d,max_t);
    float spread=footprint/max(dist,1.0);
    while(rayQueryProceedEXT(query)) {
        float candidate=rayQueryGetIntersectionTEXT(query,false);
        if(pusu_ray_candidate(query,origin,d,footprint+spread*candidate))rayQueryConfirmIntersectionEXT(query);
    }
    if(rayQueryGetIntersectionTypeEXT(query,true)==gl_RayQueryCommittedIntersectionNoneEXT)return false;
    uint hit_instance,hit_triangle;
    if(!pusu_ray_triangle(query,true,hit_instance,hit_triangle))return false;
    PusuSurface hit=pusu_triangle_surface(hit_triangle,rayQueryGetIntersectionBarycentricsEXT(query,true));
    if(!pusu_ray_surface_valid(hit))return false;
    t=rayQueryGetIntersectionTEXT(query,true);
    vec3 unused;
    vec4 c=pusu_evaluate_hit(hit_instance,hit,origin,d,-2.0-(footprint+spread*t),false,unused);
    if(!pusu_finite(c.rgb))return false;
    colour=waterLinear(c.rgb);
    return true;
}
#endif
// The baked light over this body: direction to the dominant source (xyz) and its colour, from the level light grid.
void waterBakedLight(WaterBody body,vec2 p,out vec3 direction,out vec3 colour,out float directed_share) {
    vec2 size=body.shape.zw;
    vec2 g=clamp((p-body.lattice.xy)*body.lattice.zw,0.0,1.0)*(size-1.0);
    vec2 cell=min(floor(g),max(size-2.0,vec2(0.0))),f=g-cell;
    vec4 d=vec4(0.0),c=vec4(0.0);
    for(int k=0;k<4;++k) {
        vec2 o=vec2(float(k&1),float(k>>1));
        vec2 q=min(cell+o,size-1.0);
        float weight=(o.x>0.5?f.x:1.0-f.x)*(o.y>0.5?f.y:1.0-f.y);
        int index=2*(int(body.extra.x)+int(q.y)*int(size.x)+int(q.x));
        d+=weight*water.lights[index];c+=weight*water.lights[index+1];
    }
    float len=length(d.xyz);
    direction=len>1e-4?d.xyz/len:vec3(0.0,0.0,1.0);
    colour=c.rgb;
    directed_share=d.w/max(d.w+c.w,1e-4)*smoothstep(0.02,0.15,d.w);
}
// Bed caustics: the light gain where the refracted light through bed point `bed` crossed the surface. Three taps
// a little apart split the filaments' colours; the level follows the pixel's footprint and the depth.
vec3 waterCaustics(vec3 bed,float surface_z,vec3 light,float footprint,float view_depth) {
    float h=max(surface_z-bed.z,0.0)/kWaterM;
    vec3 under=refract(-light,vec3(0.0,0.0,1.0),1.0/kWaterIor);
    vec2 q=(bed.xy-under.xy*((surface_z-bed.z)/max(-under.z,0.2)))/kWaterCausticTile;
    // The tile is focused four metres down. Shallower beds lie well before the focus: broader, softer light.
    float level=log2(max(footprint*float(textureSize(water_caustics,0).x)/kWaterCausticTile,1e-6))+log2(max(h*0.5,1.0))+
        2.0*(1.0-smoothstep(0.0,0.6,h));
    vec2 o=vec2(0.006,0.004)*kWaterM/kWaterCausticTile;
    vec3 c=vec3(textureLod(water_caustics,q+o,level).r,textureLod(water_caustics,q,level).r,textureLod(water_caustics,q-o,level).r);
    // Shallow pools: the pattern forms over the first third of a metre and blurs away past ten.
    float k=smoothstep(0.0,0.35,h)*(1.0-smoothstep(10.0,35.0,h))*(1.0-smoothstep(35.0,100.0,view_depth/kWaterM));
    return mix(vec3(1.0),min(c,vec3(2.0)),k);
}
vec4 pusu_water(PusuSurface s,float fog_depth) {
    GpuInstance instance=instances[draw.instance];
    WaterBody body=water.bodies[min(draw.history_layer,7u)];
    int kind=int(body.flow.z+0.5);
    uint base=0xffffffffu,cube=0xffffffffu,lit=0xffffffffu;
    for(uint k=0u;k<instance.ranges.y;++k) {
        uint id=instance.ranges.x+k;GpuPass q=passes[id];
        if(q.binding.z!=0u){if(cube==0xffffffffu)cube=id;}
        else if(q.binding.w==1u){if(lit==0xffffffffu)lit=id;}
        else if(q.binding.w==0u&&base==0xffffffffu)base=id;
    }
    vec3 p=s.position,camera=frame.camera_time.xyz;
    float t=water.clock.x,dist=distance(camera,p);
    float footprint=length(fwidth(p.xy));
    // A pixel's longer side on the surface (fwidth's sum of both axes overstates it at grazing angles by up to 2x).
    float pixel_side=max(length(dFdx(p.xy)),length(dFdy(p.xy)));
    vec3 view=normalize(camera-p);
    vec2 uv=gl_FragCoord.xy*water.screen.zw;
    float surface_depth=1.0/gl_FragCoord.w;
    float sd0=textureLod(water_depth,uv,0.0).r;
    vec3 bed0=waterWorld(uv,sd0);
    vec3 bx=dFdx(bed0),by=dFdy(bed0);

    // The authored liquid: tint times the texture's mean colour, opacity, and the baked light where it has a lightmap.
    vec3 tint=vec3(0.447,0.780,0.792);
    float opacity=0.0;
    if(base!=0xffffffffu) {
        GpuPass b=passes[base];
        tint=textureLod(sampler2D(images[nonuniformEXT(b.binding.x)],samplers[nonuniformEXT(b.binding.y)]),vec2(0.5),16.0).rgb*b.constant_color.rgb;
        // An additive ripple image carries no opacity of its own.
        opacity=b.blend.y==1u?0.12:clamp(b.constant_color.a,0.02,0.98);
    }
    vec3 baked=vec3(1.0);
    if(lit!=0xffffffffu)baked=pusu_sample_coordinates(lit,vec3(s.light_uv,0.0),-1.0).rgb;
    vec3 deep,sigma;
    if(opacity>0.0) {
        deep=pusu_decode(clamp(tint*baked,0.0,1.0));
        // The water keeps its own hue longest. Authored tints are already strong: a gentler split than a clear sea's.
        vec3 hue=clamp(tint,0.0,1.0);
        hue/=max(max(hue.r,max(hue.g,hue.b)),1e-3);
        vec3 weight=1.0-0.7*hue;
        sigma=weight/max(dot(weight,vec3(1.0/3.0)),1e-3)*(-log(1.0-opacity)/(0.4*kWaterM));
    } else {
        // Open sea: no authored body colour, only a mirrored sky. A murky harbour teal under its own baked light.
        vec3 surface=pusu_decode(tint);
        deep=pusu_decode(vec3(0.118,0.243,0.251))*pusu_decode(clamp(baked,0.0,1.0))*2.0;
        sigma=(1.0-0.85*surface)/(2.0*kWaterM);
    }

    // Normals: the two calm layers plus the interactive field at full weight. Still water holds its layers where they
    // are (a faint, motionless texture): only disturbances move it. The canal's drift with its authored stream and the
    // sea's waves keep their clock.
    float nfade=1.0/(1.0+dist/(60.0*kWaterM));
    float tn=kind==1?0.0:t;
    vec2 drift=p.xy-body.flow.xy*t;
    vec3 la=waterLayerA(drift,tn),lb=waterLayerB(drift,tn);
    vec2 slope=0.5*(la.yz+lb.yz)*nfade*body.flow.w;
    if(body.shape.x>0.0) {
        // A slow harbour swell: two long crossing waves, slopes only (the authored mesh already heaves).
        vec2 k1=vec2(0.82,0.57)*(6.2831853/(14.0*kWaterM)),k2=vec2(-0.35,0.94)*(6.2831853/(9.0*kWaterM));
        slope+=nfade*body.shape.x*(k1*cos(dot(k1,p.xy)-0.67*t)*0.6+k2*cos(dot(k2,p.xy)-0.84*t+1.7)*0.4);
    }
    float field_fade=1.0-smoothstep(1.5,6.0,footprint/max(water.ripple.z,1.0));
    vec4 wave=waterField(p.xy,body.shape.y,field_fade); // far pixels, whose cells are subpixel, skip the taps
    // The detail field's fine ripples ride on the main field's swell: their slopes add.
    vec4 detail=waterDetail(p.xy,body.shape.y,footprint);
    slope+=wave.xy+detail.yz;
    vec3 up=normalize(s.normal);
    if(dot(up,view)<0.0)up=-up;
    // A height field's normal, (-dh/dx, -dh/dy, 1), carried onto the authored plane.
    vec3 tangent=normalize(vec3(1.0,0.0,0.0)-up*up.x),bitangent=cross(up,tangent);
    vec3 n=normalize(up-tangent*slope.x-bitangent*slope.y);
    float cos_i=max(dot(n,view),1e-3);

    bool open=sd0>=kWaterOpen;
    float depth=open?1e5:max(dot(p-bed0,up),0.0); // perpendicular water depth under this pixel
    // The reflection fade and the soft waterline belong at contact lines (a shore or a body rising through the
    // surface), not over a flat bed lying a little under it. The bed's slope from its screen derivatives gives the
    // horizontal distance to the contact; a jump in depth across a pixel is an object's outline over a deeper bed.
    vec3 bn=cross(bx,by);
    float bnu=abs(dot(bn,up));
    float run=depth*bnu/max(length(bn-up*dot(bn,up)),1e-3*bnu+1e-6);
    bool jump=max(length(bx),length(by))>16.0*footprint;
    float cdepth=open?depth:depth+kWaterM*(jump?smoothstep(0.02*kWaterM,0.1*kWaterM,depth):smoothstep(0.5*kWaterM,1.5*kWaterM,run));

    vec3 direction,light_colour;float directed;
    waterBakedLight(body,p.xy,direction,light_colour,directed);
    if(frame.flags.w!=0u&&frame.light_color.w>0.0){direction=frame.light_direction.xyz;directed=1.0;}

    // Refraction: marched where the water is deep enough to matter, else the normal offset scaled by how far the
    // bed lies behind the surface. A sample that lands in front of the surface or above it is not under the water.
    vec3 rd=refract(-view,n,1.0/kWaterIor);
    int steps=footprint>0.02*kWaterM?4:6; // march steps: far water covers few pixels per metre
    // Water too deep and dark to show its bed (the open sea, a deep cave lake): no march, no rays, no caustics.
    vec3 murk=exp(-sigma*min(2.0*depth,1e5));
    float clarity=max(max(murk.r,murk.g),murk.b);
    bool murky=open||clarity<0.004;
    // A bed that barely shows through needs no exact refraction: the offset guess below stands in for the march.
    // So does the open sea, rippled and dark, whose bed shows at most along the quay.
    bool march=!murky&&kind!=3&&clarity>0.05&&depth>0.25*kWaterM;
    vec2 ruv=uv,huv;
    float path=0.0,ht;
    bool traced=false;
    if(march&&waterTrace(p,rd,30.0*kWaterM,1.5*kWaterM,steps,huv,ht)&&
       dot(waterWorld(huv,textureLod(water_depth,huv,0.0).r)-p,up)<0.4) {
        traced=true;ruv=huv;path=ht;
    }
    vec3 traced_colour=vec3(0.0);
    bool ray_refracted=false;
#ifdef PUSU_RAY_QUERY
    // With ray queries the march's failures are traced through the world instead of guessed from the screen.
    if(!traced&&march&&frame.flags.z!=0u&&waterRayRefraction(p,rd,30.0*kWaterM,footprint,dist,traced_colour,ht)) {
        traced=ray_refracted=true;path=ht;
    }
#endif
    if(!traced) {
        float ds=open?1e5:sd0;
        ruv=uv+slope*(0.6*clamp((ds-surface_depth)/max(ds,1.0),0.0,0.25));
        float sd=textureLod(water_depth,ruv,0.0).r;
        vec3 bed=waterWorld(ruv,sd);
        if(sd<surface_depth||(sd<kWaterOpen&&dot(bed-p,up)>0.0)){ruv=uv;sd=sd0;bed=bed0;}
        path=sd>=kWaterOpen?1e5:distance(p,bed);
    }
    float rsd=textureLod(water_depth,ruv,0.0).r;
    vec3 rbed=waterWorld(ruv,rsd);
    vec3 seen=waterLinear(textureLod(water_scene,ruv,0.0).rgb);
    if(ray_refracted){rbed=p+rd*path;rsd=dist+path;seen=traced_colour;}
    float down=rsd>=kWaterOpen?1e5:max(dot(p-rbed,up),0.0);
    // Bed light. Only the flowing canal, whose surface keeps moving, has the travelling caustic pattern. Still water
    // shows none until something disturbs it: then the field's rings focus the light on the bed and it fades as they
    // settle. The open sea is deep and dark: no bed light at all.
    if(!murky&&kind!=3&&rsd<kWaterOpen&&directed>0.0&&direction.z>0.05) {
        vec3 gain=vec3(1.0);
        if(kind==2) {
            float bed_view=max(rsd,1.0);
            float pixel=bed_view*length(water.ray_y.xyz)*2.0*water.screen.w;
            gain=waterCaustics(rbed,p.z,direction,pixel,bed_view);
        }
        // The interactive field focuses the same light: rings and wakes brighten under crests (1 / |Jacobian|).
        float field_depth=p.z-rbed.z;
        if(field_depth>0.0) {
            vec3 under=refract(-direction,vec3(0.0,0.0,1.0),1.0/kWaterIor);
            vec2 q=rbed.xy-under.xy*(field_depth/max(-under.z,0.2));
            float j=1.0+field_depth*(1.0-1.0/kWaterIor)*(waterField(q,body.shape.y,field_fade).w+
                                                          waterDetailCurvature(q,body.shape.y)*(1.0-smoothstep(1.0,2.5,footprint/water.detail.z)));
            gain*=mix(1.0,1.0/max(abs(j),0.25),1.0-smoothstep(10.0*kWaterM,35.0*kWaterM,field_depth));
        }
        seen*=mix(vec3(1.0),gain,0.6*directed*water.clock.y);
    }
    vec3 transmittance=exp(-sigma*min(path,1e5));
    vec3 refracted=murky?deep:seen*transmittance*exp(-sigma*min(down,1e5))+deep*(1.0-transmittance);

    // Reflection: the level's cube capture where nothing nearer is found; ray queries where the device traces,
    // else the screen march, faded at the screen border so its end leaves no seam.
    float fresnel=waterSchlick(cos_i);
    vec3 r=reflect(-view,n);
    float ru=dot(r,up);
    vec3 rs=normalize(r+up*(abs(ru)-ru)); // a ripple can tip the mirror ray under the surface: fold it back
    vec3 fallback=vec3(0.04);
    if(cube!=0xffffffffu) {
        GpuPass c=passes[cube];
        fallback=textureLod(samplerCube(cubes[nonuniformEXT(c.binding.x)],samplers[nonuniformEXT(c.binding.y)]),rs,0.0).rgb;
    }
    vec3 reflected=pusu_decode(clamp(fallback,0.0,1.0));
    float confidence=0.0;
#ifdef PUSU_RAY_QUERY
    if(cube!=0xffffffffu&&frame.flags.z!=0u&&(passes[cube].modes.z&8u)!=0u) {
        PusuSurface mirror=s;
        mirror.normal=normalize(rs+view);
        reflected=pusu_decode(clamp(pusu_ray_reflection(draw.instance,cube,mirror,p-camera,fallback,0.0),0.0,1.0));
        confidence=1.0;
    } else
#endif
    // Looking steeply down, water mirrors a fiftieth of the light: the capture stands in and the march is saved.
    if(fresnel>0.03&&waterTrace(p+up*0.5,rs,40.0*kWaterM,2.0*kWaterM,steps,huv,ht)) {
        confidence=waterEdgeFade(huv,0.08)*(1.0-smoothstep(0.6,1.0,ht/(40.0*kWaterM)))*smoothstep(0.03,0.05,fresnel);
        reflected=mix(reflected,waterLinear(textureLod(water_scene,huv,0.0).rgb),confidence);
    }
    float shore=smoothstep(0.0,0.2*kWaterM,cdepth); // the reflection fades in off the waterline
    vec3 c=mix(refracted,reflected,clamp(fresnel,0.0,1.0)*shore);

    // Glints: the baked dominant light as a broad lamp lobe, the added directional light as a sun, and the emissive
    // windows the physical list knows. Each lobe is a GGX highlight with its own Fresnel; the sum is bounded.
    vec3 glint=vec3(0.0);
    float alpha=mix(0.10,0.04,nfade);
    if(frame.flags.w!=0u&&frame.light_color.w>0.0)
        glint+=frame.light_color.rgb*(frame.light_color.w*waterSpecular(n,view,frame.light_direction.xyz,alpha));
    else if(directed>0.0)
        // The light grid's direction drifts across a body: a broad lobe, so the drift reads as sheen, not as a crisp arc.
        glint+=light_colour*(directed*waterSpecular(n,view,direction,0.3));
    for(int i=0;i<frame.area_lights.length();++i) {
        GpuAreaLight lamp=frame.area_lights[i];
        if(lamp.center_area.w<=0.0)break;
        vec3 l=lamp.center_area.xyz-p;
        float ld=length(l),facing=-dot(lamp.normal.xyz,l/max(ld,1e-3));
        if(facing<=0.0||ld<=1.0)continue;
        // A lamp level with the water lies at the mirror's horizon: no highlight on the open surface.
        float elevation=smoothstep(0.05,0.3,dot(l,up)/ld);
        if(elevation<=0.0)continue;
        float spread=clamp(0.12+0.5*sqrt(lamp.center_area.w)/ld,0.12,0.6);
        float solid=lamp.center_area.w*facing/(kWaterPi*ld*ld+lamp.center_area.w*facing);
        float strength=elevation*lamp.color.a*solid;
        if(strength<2.0e-4)continue; // a far or dim lamp: below what the highlight can show
        glint+=pusu_decode(lamp.color.rgb)*(strength*waterSpecular(n,view,l/ld,spread));
    }
    c+=min(glint,vec3(3.0))*shore;
    // Wave-field crests catch light and troughs darken: fronts read as lines, sloshing stays a tilt.
    // The detail field's ripples are much more curved than the swell: their crests count at 0.6, so each reads
    // as a thin line of light a few centimetres wide rather than every ripple turning white.
    float bend=-(640.0*kWaterM/290.0)*(wave.w+0.6*detail.x),crest=sign(bend)*smoothstep(2.0,20.0,abs(bend))*shore;
    c=mix(c,crest>0.0?reflected:c*0.5,0.45*abs(crest));
    // Shallow pools seen from above show almost no refraction or mirror change across a ring: what reads is the lamp
    // in the ring's flanks. Flanks tipped toward the half-way direction of light and eye brighten, the others dim.
    vec3 half_way=normalize(direction+view);
    float flank=dot(wave.xy+detail.yz,half_way.xy)/max(half_way.z,0.25);
    float flank_fade=field_fade*shore;
    c=c*mix(1.0,clamp(1.0+6.0*flank,0.4,2.5),flank_fade)+light_colour*(directed*0.5*max(flank,0.0)*flank_fade);
    // The fields' whitewater as foam: churned water is white whatever the light's hue, lit by how bright the place
    // is. The main field says how much foam there is and how long it lasts; the detail field adds the fresh churn
    // at the impact. The pattern (waterFoamPattern) lies in the water's own coordinates, never round the impact.
    float churn=max(waterFieldFoam(p.xy,body.shape.y)*field_fade,detail.w);
    if(churn>0.002) {
        vec3 foam=waterFoamPattern(p.xy/kWaterM,clamp(churn,0.0,1.0),pixel_side/kWaterM);
        float lit_level=clamp(waterLuminance(light_colour)+waterLuminance(reflected),0.05,1.0);
        // The froth catches a little of the dominant light on the tilted surface; fresh froth is the brightest,
        // its lumps shade it and each bubble's lip shines by its own amount.
        float facing=directed*max(dot(normalize(up+vec3(-slope,0.0)*0.5),direction),0.0);
        vec3 white=vec3(lit_level*(0.75+0.25*facing)*foam.z*(0.88+0.15*churn)*(1.0+0.35*foam.y));
        c=mix(c,min(white,vec3(1.5)),clamp(foam.x,0.0,0.97));
    }
    // Soft waterline: the bed shows through the last centimetre.
    c=mix(waterLinear(textureLod(water_scene,uv,0.0).rgb),c,smoothstep(0.0,0.02*kWaterM,cdepth));

    int debug_view=int(water.clock.z+0.5);
    if(debug_view==1)c=n*0.5+0.5;
    else if(debug_view==2)c=mix(traced?vec3(0.0,1.0,0.3):vec3(1.0,0.0,1.0),vec3(0.0,0.2,1.0),clamp(path/(10.0*kWaterM),0.0,1.0));
    else if(debug_view==3)c=mix(vec3(1.0,0.15,0.0),vec3(0.1,1.0,0.2),confidence);
    else if(debug_view==4)c=min(glint,vec3(1.0));
    else if(debug_view==5)c=vec3(fresnel);
    else if(debug_view==6)c=clamp(vec3(0.5+wave.z/(0.3*kWaterM),0.5+2.0*(wave.xy+detail.yz)),0.0,1.0);
    else if(debug_view==7)c=vec3(clamp(depth/(1.0*kWaterM),0.0,1.0),directed,shore);

    vec4 result=vec4(pusu_encode(max(c,vec3(0.0))),1.0);
    if(base!=0xffffffffu||cube!=0xffffffffu)result=pusu_fog_pass(base!=0xffffffffu?base:cube,result,fog_depth);
    if(frame.flags.x!=0u)result.rgb=pusu_decode(result.rgb);
    return result;
}
#endif
