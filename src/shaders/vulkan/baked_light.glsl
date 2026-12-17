// Shadows and light from what the level's bake recorded: the light grid, the
// lamps recovered from it, and short-lived effect lights. Lightmap quantities
// are in displayed units (stored byte x 4 / 255), the same units as a
// lightmap texel on screen. Nothing here re-adds light the bake already holds.
layout(set=0,binding=11,std430) readonly buffer LightGridWords { uint gridWords[]; };
layout(set=0,binding=12,std430) readonly buffer LevelLightTable { vec4 lightData[]; };
// Characters and props without the level: asking whether an object stands in
// the light costs almost nothing where none is near.
layout(set=0,binding=13) uniform accelerationStructureEXT pusu_objects;
// Header rows of lightData:
// 0 grid origin, lightmap floor      1 grid spacing, bounce strength
// 2 grid dimensions, flat floor flag 3 sun direction, sun present
// 4 lamp count, effect light count, switches (1 object shadows, 2 lamps, 4 effect lights), rays per light
// 5 temporal phase, 0, 0, 0
// A light is three rows: position + radius, colour + intensity, range + kind + clearance
// (rays toward a lamp stop that far short of it, outside its own fixture).
const int lightHeader=6;
const vec3 lightLuma=vec3(0.2126,0.7152,0.0722);
const uint levelMask=1u,objectMask=6u;

struct BakedGrid { vec3 ambient; vec3 directed; vec3 direction; float weight; };
BakedGrid bakedGrid(vec3 p) {
    BakedGrid g=BakedGrid(vec3(0),vec3(0),vec3(0),0.0);
    ivec3 dims=ivec3(lightData[2].xyz);
    if(dims.x<=0||!pusu_finite(p))return g;
    vec3 q=(p-lightData[0].xyz)/lightData[1].xyz;
    vec3 base=floor(q),f=q-base;
    ivec3 corner=ivec3(base);
    for(int k=0;k<8;++k) {
        ivec3 o=ivec3(k&1,(k>>1)&1,k>>2);
        ivec3 c=clamp(corner+o,ivec3(0),dims-1);
        vec3 w3=mix(1.0-f,f,vec3(o));
        float w=w3.x*w3.y*w3.z;
        uint id=uint(c.x+dims.x*(c.y+dims.y*c.z))*2u;
        uint a=gridWords[id],b=gridWords[id+1u];
        // A cell inside a solid holds nothing; it must not darken its neighbours.
        if((a|(b&0xffffu))==0u||w<=0.0)continue;
        vec3 directed=vec3(a>>24,b&255u,(b>>8)&255u);
        vec2 e=vec2((b>>16)&255u,b>>24)*(2.0/255.0)-1.0;
        vec3 n=vec3(e,1.0-abs(e.x)-abs(e.y));
        if(n.z<0.0)n.xy=(1.0-abs(n.yx))*mix(vec2(-1),vec2(1),greaterThanEqual(n.xy,vec2(0)));
        g.ambient+=w*vec3(a&255u,(a>>8)&255u,(a>>16)&255u);
        g.directed+=w*directed;
        g.direction+=(w*dot(directed,lightLuma))*normalize(n);
        g.weight+=w;
    }
    if(g.weight<=0.0)return g;
    float scale=(4.0/255.0)/g.weight;
    g.ambient*=scale;g.directed*=scale;
    g.direction=pusu_ray_unit(g.direction);
    return g;
}
// Stable per-pixel sequence. The phase only advances while a temporal
// resolve is running, so a paused or unfiltered image never crawls.
float bakedNoise(float k) {
    vec2 p=floor(gl_FragCoord.xy);
    return fract(52.9829189*fract(dot(p,vec2(0.06711056,0.00583715)))+k*0.61803399+lightData[5].x);
}
vec3 bakedShadowDebug=vec3(0);
// A level whose lightmaps have no flat ambient floor was baked with soft
// (bounced) light, so its own corners and joins are already darkened in it.
bool bakedSoftLight() { return lightData[2].x>0.0&&lightData[2].w==0.0; }
// Fixed shadow probes: four points of the unit disk, 90 degrees apart.
const int bakedProbes=4;
const vec2 bakedRing[4]=vec2[4](vec2(0.70710678,0.70710678),vec2(-0.70710678,0.70710678),
                                vec2(-0.70710678,-0.70710678),vec2(0.70710678,-0.70710678));
// Distance to the first hit among `mask` instances, negative for none.
float bakedTrace(vec3 origin,vec3 direction,float extent,uint mask,bool nearest) {
    float bias=pusu_ray_epsilon(origin);
    if(!(extent>bias)||!pusu_finite(origin)||!pusu_finite(direction))return -1.0;
    rayQueryEXT query;
    ++traceCount;
    uint flags=nearest?gl_RayFlagsCullBackFacingTrianglesEXT:
        gl_RayFlagsCullBackFacingTrianglesEXT|gl_RayFlagsTerminateOnFirstHitEXT;
    if(mask==objectMask)rayQueryInitializeEXT(query,pusu_objects,flags,0xffu,origin,bias*0.25,direction,extent);
    else rayQueryInitializeEXT(query,pusu_tlas,flags,mask,origin,bias*0.25,direction,extent);
    while(rayQueryProceedEXT(query))
        if(pusu_ray_candidate(query,origin,direction,pusu_ray_receiver_footprint))rayQueryConfirmIntersectionEXT(query);
    if(rayQueryGetIntersectionTypeEXT(query,true)==gl_RayQueryCommittedIntersectionNoneEXT)return -1.0;
    return rayQueryGetIntersectionTEXT(query,true);
}
// Shadow-ray origin for a pixel shaded with a smooth normal on a low-poly
// curve. Off the real face, then toward the smooth normal by as much as the
// normals disagree (bounded at 1.5 units): a lit side's rays then clear the
// neighbouring facets instead of cutting a jagged terminator into the mesh.
vec3 bakedOrigin(vec3 pos,vec3 n,vec3 facet) {
    float lean=max(1.0-dot(n,facet),0.0);
    return pos+facet*pusu_ray_epsilon(pos)+n*min(1.5,3.0*lean);
}
mat3 bakedBasis(vec3 axis) {
    vec3 u=normalize(cross(abs(axis.z)<0.9?vec3(0,0,1):vec3(1,0,0),axis));
    return mat3(u,cross(axis,u),axis);
}
// Point on a disk of the given radius facing the receiver: a lamp's size as
// seen from the pixel, which is what softens the shadow with distance.
vec3 bakedDisk(vec3 toward,float radius,float k) {
    float r=radius*sqrt(bakedNoise(k)),phi=6.28318530718*bakedNoise(k+7.0);
    return bakedBasis(normalize(toward))*vec3(r*cos(phi),r*sin(phi),0.0);
}
int bakedLampRays() {
    return frame.transport.x<=1u?2:frame.transport.x==2u?3:4;
}
float bakedLampIrradiance(vec4 a,vec4 b,vec4 c,vec3 pos,vec3 n,out vec3 toward,out float plain) {
    toward=a.xyz-pos;plain=0.0;
    float d2=dot(toward,toward);
    if(d2>=c.x*c.x)return 0.0;
    float distance=sqrt(d2);
    float window=1.0-smoothstep(0.6*c.x,c.x,distance);
    // Inside its own fixture a lamp is no brighter than at its surface.
    plain=b.w*window/max(d2,a.w*a.w);
    return plain*max(dot(n,toward)/max(distance,1e-4),0.0);
}
// How much of the lightmap above the floor survives objects standing in the
// light. `above` is the pixel's displayed lightmap luminance minus the floor.
float bakedObjectShadow(vec3 pos,vec3 n,vec3 facet,float above,out vec3 glint,vec3 view,vec4 pbr) {
    glint=vec3(0);
    int switches=int(lightData[4].z);
    if((switches&1)==0||!(above>0.004))return 1.0;
    int samples=max(1,int(lightData[4].w));
    float bias=pusu_ray_epsilon(pos);
    vec3 origin=pos+facet*bias;
    float explained=0.0,removed=0.0;
    int lamps=(switches&2)!=0?int(lightData[4].x):0;
    float best[4]=float[4](0.0,0.0,0.0,0.0);
    int slot[4]=int[4](-1,-1,-1,-1);
    for(int i=0;i<lamps;++i) {
        int row=lightHeader+3*i;
        vec3 toward;float plain;
        float e=bakedLampIrradiance(lightData[row],lightData[row+1],lightData[row+2],pos,n,toward,plain);
        if(e<=0.0||dot(facet,toward)<=0.0)continue;
        explained+=e;
        int id=i;
        for(int k=0;k<4;++k)if(e>best[k]){float t=best[k];best[k]=e;e=t;int u=slot[k];slot[k]=id;id=u;}
    }
    int traced=bakedLampRays();
    float blocked[4]=float[4](0.0,0.0,0.0,0.0);
    bool hit=false;
    for(int k=0;k<traced;++k) {
        if(slot[k]<0||best[k]<0.02*above)break;
        vec4 a=lightData[lightHeader+3*slot[k]];
        float clearance=lightData[lightHeader+3*slot[k]+2].z;
        // Four fixed probes on a ring find any edge covering more than a fifth
        // of the lamp, the same way in neighbouring pixels. A single random
        // probe left lit dots wherever it missed a partly covered lamp. The
        // rest of the rays are spent only where a probe is blocked.
        // The strongest lamp gets all four probes; weaker lamps, whose shadows
        // are fainter, two opposite ones.
        int probes=k==0?bakedProbes:2,total=probes;
        float hits=0.0;
        mat3 facing=bakedBasis(normalize(a.xyz-pos));
        // Refinement: a rotated golden-angle spiral covers the disk evenly,
        // which leaves far less grain in the penumbra than random points.
        float turn=6.28318530718*bakedNoise(float(k*17)),spiral=float(2*samples);
        for(int s=0;s<total;++s) {
            float j=float(max(s-probes,0)),r=a.w*sqrt((j+0.5)/spiral),phi=turn+2.39996323*j;
            vec3 offset=facing*vec3(s<probes?0.7*a.w*bakedRing[(s*(4/probes))&3]:r*vec2(cos(phi),sin(phi)),0.0);
            vec3 target=a.xyz+offset-origin;
            float reach=length(target);
            if(bakedTrace(origin,target/reach,reach-clearance,objectMask,false)>=0.0)hits+=1.0;
            if(s+1==probes&&hits>0.0)total=probes+2*samples;
        }
        blocked[k]=hits/float(total);
        hit=hit||hits>0.0;
    }
    if(hit) {
        // A lamp behind a wall put no light here, so an object cannot take it away.
        float visible=0.0,listed=0.0;
        for(int k=0;k<4;++k) {
            if(slot[k]<0)break;
            listed+=best[k];
            vec4 a=lightData[lightHeader+3*slot[k]];
            vec3 target=a.xyz-origin;
            float reach=length(target);
            if(bakedTrace(origin,target/reach,reach-lightData[lightHeader+3*slot[k]+2].z,levelMask,false)>=0.0)continue;
            visible+=best[k];
            if(k<traced)removed+=best[k]*blocked[k];
        }
        explained=visible+0.5*max(explained-listed,0.0);
    }
    // Lamps on the lit side of a glossy floor leave a highlight the bake never had.
    // A lamp in the next room, behind a wall, leaves no highlight here: without
    // this test its glint drew a bright streak along the foot of the wall.
    vec3 lampAim=slot[0]>=0?lightData[lightHeader+3*slot[0]].xyz-origin:vec3(0);
    if(pbr.x<0.6&&slot[0]>=0&&bakedTrace(origin,normalize(lampAim),length(lampAim)-lightData[lightHeader+3*slot[0]+2].z,levelMask,false)<0.0) {
        vec4 a=lightData[lightHeader+3*slot[0]],b=lightData[lightHeader+3*slot[0]+1];
        vec3 l=normalize(a.xyz-pos),h=normalize(l+view);
        float alpha=max(pbr.x*pbr.x,0.0025),a2=alpha*alpha;
        float nh=clamp(dot(n,h),0.0,1.0),d=(1.0-nh*nh)+nh*nh*a2;
        vec3 f=physicalFresnel(vec3(0.5),pbr,dot(h,view));
        glint=b.rgb*f*(min(best[0],1.0)*(1.0-blocked[0])*min(a2/(4.0*d*d),4.0));
    }
    float gridRemoved=0.0;
    float rest=max(above-explained,0.0);
    if(rest>0.03*above+0.004) {
        // What the lamps do not explain came from the grid's own direction:
        // the sun, the sky, or a lamp that was never placed as an object.
        BakedGrid g=bakedGrid(pos+n*8.0);
        float directed=dot(g.directed,lightLuma),ambient=dot(g.ambient,lightLuma);
        float cosine=dot(n,g.direction);
        if(directed>0.0&&cosine>0.0) {
            float share=directed*cosine/(max(ambient-lightData[0].w,0.0)+directed*cosine);
            // 0 for one light, 1 when light arrives from half the sky.
            float spread=clamp((ambient/directed-0.118)*4.0,0.0,1.0);
            vec3 axis=g.direction;
            float tangent=mix(0.07,0.85,spread),range=mix(448.0,224.0,spread);
            if(lightData[3].w>0.0&&spread<0.2&&dot(axis,lightData[3].xyz)>0.985) {
                axis=lightData[3].xyz;tangent=0.03;range=900.0;
            }
            mat3 basis=bakedBasis(axis);
            float occlusion=0.0,hits=0.0;
            int full=max(1+2*samples,bakedProbes),probes=bakedProbes,total=probes;
            float turn=6.28318530718*bakedNoise(37.0);
            for(int s=0;s<total;++s) {
                // The outermost points of the spiral probe the whole light; the
                // refinement then fills in the inner points.
                float index=s<probes?float(full-1-s):float(s-probes);
                float r=tangent*sqrt((index+0.5)/float(full)),phi=turn+2.39996323*index;
                vec3 ray=normalize(basis*vec3(r*cos(phi),r*sin(phi),1.0));
                if(dot(ray,facet)>0.0) {
                    float t=bakedTrace(origin,ray,range,objectMask,false);
                    // Under a broad light a distant object covers little of it.
                    if(t>=0.0){occlusion+=1.0-spread*smoothstep(0.25,1.0,t/range);hits+=1.0;}
                }
                if(s+1==probes&&hits>0.0)total=full;
            }
            gridRemoved=rest*share*occlusion/float(max(total,1));
        }
    }
    float scale=above/max(explained,above);
    // rt_debug 22: red = share taken by lamp shadows, green = by the grid direction, blue = strongest lamp blocked.
    bakedShadowDebug=vec3(removed*scale/above,gridRemoved/above,slot[0]>=0?blocked[0]:0.0);
    return clamp(1.0-(removed*scale+gridRemoved)/above,0.0,1.0);
}
// Light arriving on a character or prop, in displayed lightmap units. The
// grid supplies the energy; recovered lamps and the grid's direction say where
// it comes from and what stands in its way. Negative x: no grid here.
vec3 bakedObjectAmbient=vec3(0);
vec3 bakedObjectLight(vec3 pos,vec3 n,vec3 facet) {
    BakedGrid g=bakedGrid(pos);
    if(g.weight<=0.0)return vec3(-1);
    bakedObjectAmbient=g.ambient;
    int switches=int(lightData[4].z);
    vec3 origin=bakedOrigin(pos,n,facet);
    float directed=dot(g.directed,lightLuma);
    vec3 lamps=vec3(0);
    float nominal=0.0;
    if((switches&2)!=0) {
        int count=int(lightData[4].x);
        float best[2]=float[2](0.0,0.0);
        int slot[2]=int[2](-1,-1);
        vec3 tail=vec3(0);
        for(int i=0;i<count;++i) {
            int row=lightHeader+3*i;
            vec3 toward;float plain;
            float e=bakedLampIrradiance(lightData[row],lightData[row+1],lightData[row+2],pos,n,toward,plain);
            nominal+=plain;
            if(e<=0.0)continue;
            int id=i;
            for(int k=0;k<2;++k)if(e>best[k]){float t=best[k];best[k]=e;e=t;int u=slot[k];slot[k]=id;id=u;}
            if(id>=0&&e>0.0)tail+=lightData[lightHeader+3*id+1].rgb*e;
        }
        float seen=0.0,weight=0.0;
        for(int k=0;k<2;++k) {
            if(slot[k]<0)break;
            vec4 a=lightData[lightHeader+3*slot[k]];
            // The fraction of fixed ring probes that see the lamp, the same way
            // in neighbouring pixels: one random disk point per pixel drew a
            // dotted band wherever an object's soft shadow crossed a prop.
            float open=1.0;
            if((switches&1)!=0) {
                mat3 facing=bakedBasis(normalize(a.xyz-pos));
                float clear=0.0;
                for(int s=0;s<bakedProbes;++s) {
                    vec3 target=a.xyz+facing*vec3(0.7*a.w*bakedRing[s],0.0)-origin;
                    float reach=length(target);
                    if(bakedTrace(origin,target/reach,reach-lightData[lightHeader+3*slot[k]+2].z,0xffu,false)<0.0)clear+=1.0;
                }
                open=clear/float(bakedProbes);
            }
            lamps+=lightData[lightHeader+3*slot[k]+1].rgb*(best[k]*open);
            seen+=best[k]*open;weight+=best[k];
        }
        // The untraced lamps share the fate of the traced ones.
        if(weight>0.0)lamps+=tail*(seen/weight);
        // Lamps never add more than the grid recorded at this point.
        float total=dot(lamps,lightLuma);
        if(total>0.0)lamps*=min(1.0,(1.25*directed+0.02)/total);
    }
    float known=directed>0.0?clamp(nominal/directed,0.0,1.0):1.0;
    vec3 light=g.ambient+lamps;
    float cosine=dot(n,g.direction);
    if(known<1.0&&cosine>0.0) {
        float open=1.0;
        if((switches&1)!=0) {
            float spread=clamp((dot(g.ambient,lightLuma)/max(directed,1e-4)-0.118)*4.0,0.0,1.0);
            vec3 axis=g.direction;
            float tangent=mix(0.07,0.6,spread),range=mix(448.0,224.0,spread);
            if(lightData[3].w>0.0&&spread<0.2&&dot(axis,lightData[3].xyz)>0.985){axis=lightData[3].xyz;tangent=0.03;range=900.0;}
            // Fixed ring probes over the light's cone, as for lamps above.
            mat3 basis=bakedBasis(axis);
            float blocked=0.0;
            for(int s=0;s<bakedProbes;++s) {
                vec3 ray=normalize(basis*vec3(0.7*tangent*bakedRing[s],1.0));
                if(dot(ray,facet)>0.0&&bakedTrace(origin,ray,range,objectMask,false)>=0.0)blocked+=1.0;
            }
            open=1.0-blocked/float(bakedProbes);
        }
        light+=g.directed*((1.0-known)*cosine*open);
    }
    return light;
}
// Muzzle flashes, explosions and fire: light the bake never contained, so it
// is simply added, in scene-linear units, shadowed by everything.
vec3 bakedEffectLights(vec3 pos,vec3 n,vec3 facet,vec3 view,vec3 albedo,vec4 pbr) {
    int switches=int(lightData[4].z);
    int count=(switches&4)!=0?int(lightData[4].y):0;
    if(count<=0)return vec3(0);
    int first=lightHeader+3*int(lightData[4].x);
    vec3 origin=bakedOrigin(pos,n,facet),sum=vec3(0);
    float nv=clamp(dot(n,view),0.0,1.0);
    float alpha=max(pbr.x*pbr.x,0.0025),a2=alpha*alpha;
    for(int i=0;i<count;++i) {
        vec4 a=lightData[first+3*i],b=lightData[first+3*i+1],c=lightData[first+3*i+2];
        vec3 toward;float plain;
        float e=bakedLampIrradiance(a,b,c,pos,n,toward,plain);
        if(e<=0.002||dot(facet,toward)<=0.0)continue;
        vec3 target=a.xyz+bakedDisk(toward,a.w,float(i*13))-origin;
        float reach=length(target);
        vec3 l=target/reach;
        if(bakedTrace(origin,l,reach-c.z,0xffu,false)>=0.0)continue;
        vec3 h=normalize(view+l);
        float nh=clamp(dot(n,h),0.0,1.0),nl=clamp(dot(n,l),0.0,1.0);
        float d=(1.0-nh*nh)+nh*nh*a2;
        float smithV=sqrt(nv*nv*(1.0-a2)+a2),smithL=sqrt(nl*nl*(1.0-a2)+a2);
        vec3 f=physicalFresnel(albedo,pbr,dot(h,view));
        vec3 diffuse=(1.0-f)*albedo*(1.0-pbr.y);
        float specular=min(a2/(d*d)*0.5/max(nl*smithV+nv*smithL,1e-5),8.0);
        sum+=b.rgb*e*(diffuse+f*specular);
    }
    return sum;
}
