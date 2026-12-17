vec3 reflectedLight(vec3 position,vec3 n,vec3 facet,vec3 view,vec3 paint,vec4 material) {
    uint seed=referenceMode()?uint(gl_FragCoord.x)*941u+uint(gl_FragCoord.y)*379u+frame.transport.w*1237u:83u;
    int count=referenceMode()?1:frame.transport.x>=4u?12:frame.transport.x>=3u?3:1;
    // A common phase produces several displaced copies of each reflected edge.
    float shift=fract(dot(floor(gl_FragCoord.xy),vec2(0.75487767,0.56984029)));
    vec3 result=vec3(0);
    // One mirror ray per pixel cannot show a blurred reflection by scattering;
    // widen its footprint with roughness instead, so hits are read from a
    // blurrier mip. Polished tile stays crisp, worn metal and wood go soft.
    if(count==1&&!referenceMode())pusuSpecularSpread=0.004+0.5*material.x*material.x;
    for(int i=0;i<count;++i) {
        float u=referenceMode()?pathRandom(seed):(float(i)+0.5)/float(count);
        float phi=referenceMode()?tau*pathRandom(seed):tau*shift+2.39996323*float(i);
        vec3 ray=count==1&&!referenceMode()?reflect(-view,n):glossyDirection(n,view,material.x,u,phi);
        if(dot(ray,facet)<=0.0)continue;
        float unused;
        // Real-time: Fresnel limited by roughness, so a rough coat never turns
        // into a mirror at grazing angles.
        vec3 f0=physicalFresnel(paint,material,1.0);
        float edge=pow(1.0-clamp(dot(n,view),0.0,1.0),5.0);
        vec3 weight=referenceMode()?glossyWeight(n,view,ray,paint,material):
            f0+(max(vec3(1.0-material.x),f0)-f0)*edge;
        result+=weight*tracePath(position,facet,ray,referenceMode()?8:1,true,seed,unused);
    }
    return result/float(count);
}
vec3 physicalFog(vec3 lit,vec3 pos,float depth) {
    int mode=int(frame.fog_parameters.w);
    float optical=frame.fog_parameters.z*depth;
    float t=mode==2048?exp(-optical):mode==2049?exp(-optical*optical):
        clamp((frame.fog_parameters.y-depth)/max(frame.fog_parameters.y-frame.fog_parameters.x,1e-5),0.0,1.0);
    vec3 scatter=pusu_decode(frame.fog_color.rgb);
    vec3 result=mix(scatter,lit,t);
    if(frame.optics.w>0.0&&frame.flags.w!=0u&&t<0.999) {
        const float g=0.35;
        vec3 sun=frame.light_direction.xyz;
        float mu=dot(pusu_ray_unit(pos-frame.camera_time.xyz),sun);
        float phase=(1.0-g*g)/pow(1.0+g*g-2.0*g*mu,1.5);
        int steps=frame.transport.x>=4u?8:4;
        float integral=0.0;
        for(int k=0;k<steps;++k) {
            float a=float(k)/float(steps),b=float(k+1)/float(steps);
            vec3 point=mix(frame.camera_time.xyz,pos,0.5*(a+b));
            float visibility=pusu_ray_visibility(point,sun,sun,frame.light_direction.w);
            integral+=visibility*(pow(max(t,1e-6),a)-pow(max(t,1e-6),b));
        }
        result+=frame.light_color.rgb*(frame.light_color.w*phase*integral*0.25);
    }
    return result;
}
vec4 physicalSurface(PusuSurface s,GpuPass p,vec4 raw,vec3 face,float depth) {
    vec4 c=pusu_modulate_pass(draw.instance,draw.pass,s,raw);
    vec3 baked=pusu_decode(c.rgb),paint=pusu_decode(raw.rgb);
    uint paired=instances[draw.instance].ranges.z;
    uint traits=instances[draw.instance].metadata.w;
    // The bake as two factors: what the surface looks like unlit, and the
    // light on it in displayed lightmap units. Without both it stays whole.
    vec3 lightmap=vec3(0),surface=vec3(0);
    bool split=false,object=false;
    if(paired!=0u) {
        vec4 texel=pusu_sample_texture(draw.instance,paired,s,frame.camera_time.xyz,vec3(0),-1.0);
        vec4 second=pusu_modulate_pass(draw.instance,paired,s,texel);
        baked*=pusu_decode(second.rgb);
        if(p.binding.w==1u)paint=pusu_decode(texel.rgb);
        lightmap=p.binding.w==1u?c.rgb:second.rgb;
        surface=p.binding.w==1u?second.rgb:c.rgb;
        split=true;
    } else if(p.binding.w==1u)paint=vec3(0.5);
    else if(p.modes.x==1u&&(traits&36u)!=0u) {
        // Vertex-lit level surfaces and grid-lit objects carry their light in the vertex colour.
        lightmap=clamp(s.color.rgb,0.0,1.0);
        surface=c.rgb/max(lightmap,vec3(1.0/255.0));
        object=(traits&32u)!=0u;
        split=true;
    }
    // The paired texture above uses implicit derivatives. Ray hits below
    // use explicit mips, so no covered pixel needs a helper's lighting.
    if(gl_HelperInvocation)return vec4(0);
    if(!pusu_pass_accepts_alpha(draw.pass,c.a))discard;
    vec3 view=pusu_ray_unit(frame.camera_time.xyz-s.position);
    vec3 facet=pusu_ray_unit(face);
    if(dot(facet,view)<0.0)facet=-facet;
    vec3 n=pusu_ray_unit(s.normal);
    if(dot(n,facet)<0.0)n=-n;
    if(dot(n,view)<=0.0||dot(n,facet)<0.25)n=facet;
    pusuShadingNormal=n;
    paint=clamp(paint,0.0,0.95);
    vec4 mat=p.pbr;
    vec3 f=physicalFresnel(paint,mat,max(dot(n,view),0.0));
    float visible;
    int samples=frame.transport.x==1u?1:frame.transport.x==2u?4:frame.transport.x==3u?8:referenceMode()?1:16;
    vec3 direct=physicalDirect(s.position,n,facet,view,paint,mat,samples,visible);
    direct+=bakedEffectLights(s.position,n,facet,view,paint,mat);
    float floorLight=lightData[0].w,objectShadow=1.0;
    vec3 glint=vec3(0);
    if(split) {
        if(object) {
            vec3 relit=bakedObjectLight(s.position,n,facet);
            if(relit.x>=0.0)lightmap=relit/max(1.0,max(relit.r,max(relit.g,relit.b)));
        } else {
            float above=dot(lightmap,lightLuma)-floorLight;
            objectShadow=bakedObjectShadow(s.position,n,facet,above,glint,view,mat);
            lightmap=min(lightmap,vec3(floorLight))+max(lightmap-floorLight,vec3(0))*objectShadow;
        }
    }
    vec3 incoming=vec3(0);
    float ao=1.0;
    if((frame.flags.y&6u)!=0u) {
        float filtered=-1.0;
        if((frame.flags.y&32u)!=0u&&(instances[draw.instance].metadata.w&8u)!=0u)
            filtered=pusu_ao_spatial(s.position,facet,incoming);
        if(filtered<0.0||((frame.flags.y&4u)!=0u&&frame.ao.w==0u)) {
            // While the accumulated, per-pixel stratified gather runs, pixels
            // outside it (characters, props and ship hulls keep no history;
            // disoccluded pixels) would shoot the same few directions as every
            // other pixel and project sharp pinhole images of nearby lit
            // geometry. They keep the bake's own stand-in for bounce (flat floor,
            // or the light grid for objects) and only take occlusion. With the
            // filters switched off (calibration captures) and in the offline
            // reference every pixel gathers.
            pusuGatherBounce=referenceMode()||(frame.flags.y&32u)==0u;
            ao=pusu_ray_ambient_visibility(s.position,facet,incoming);
            pusuGatherBounce=true;
        }
        if(filtered>=0.0)ao=filtered;
    }
    // The upward contact patch predates object shadows, which replace it.
    if((frame.flags.y&8u)!=0u&&(traits&4u)!=0u&&(int(lightData[4].z)&1)==0)
        ao=min(ao,pusu_contact_visibility(s.position,facet));
    vec3 spec=vec3(0);
    // One reflection ray per pixel (Performance, Balanced) has no blur of its
    // own: only smooth finishes may show it. Several rays spread a rougher lobe.
    float gloss=referenceMode()?1.0:frame.transport.x<3u?1.0-smoothstep(0.2,0.45,mat.x):1.0-smoothstep(0.35,0.82,mat.x);
    if(frame.flags.z!=0u&&gloss>0.0&&dot(facet,facet)>0.0)
        spec=gloss*reflectedLight(s.position,n,facet,view,paint,mat);
    vec3 indirect=paint*(1.0-f)*(1.0-mat.y)*incoming;
    vec3 emission=paint*mat.w;
    // Rays report at most 0.22 of occlusion; here it is the full ambient term.
    float occluded=clamp((1.0-ao)/0.22,0.0,1.0);
    vec3 lit;
    if(split) {
        // The bake has direct light and a flat floor where real light would
        // have bounced. Bounce replaces that floor, it is never added to it,
        // and occlusion acts on this ambient share alone.
        vec3 body=pusu_decode(surface);
        vec3 whole=pusu_decode(lightmap);
        vec3 floorPart,ambient;
        if(lightData[2].w>0.0||object) {
            // An object's ambient is what the grid holds beside its directed light.
            floorPart=pusu_decode(min(lightmap,object?bakedObjectAmbient:vec3(floorLight)));
            // Occlusion belongs to the flat stand-in, which assumed an open
            // hemisphere. Traced bounce already returns what each blocked ray
            // hit; darkening it again drew dark bands in recesses and joins.
            ambient=max(floorPart*(1.0-0.72*occluded),incoming*lightData[1].w);
        } else {
            // No flat floor in this level: its lightmaps vary everywhere, so
            // the bake already carries soft light. Occlusion then takes a
            // fixed modest share, and bounce shows only where it exceeds
            // everything the bake put there.
            floorPart=0.3*whole;
            ambient=max(floorPart*(1.0-0.72*occluded),incoming*lightData[1].w-(whole-floorPart));
        }
        vec3 directPart=max(whole-floorPart,vec3(0));
        indirect=body*ambient;
        lit=body*(1.0-f*gloss)*(directPart+ambient)+spec+direct+glint+emission;
    } else {
        // No separate light factor (unlit, overlays): only occlusion applies.
        lit=baked*(1.0-f*gloss)*ao+spec+direct+emission;
    }
    if((p.modes.z&4u)!=0u)lit=physicalFog(lit,s.position,depth);
    uint debug=frame.transport.y;
    if(debug==1u)lit=pusu_encode(paint);
    if(debug==2u)lit=n*0.5+0.5;
    if(debug==3u)lit=vec3(mat.x);
    if(debug==4u)lit=vec3(mat.y);
    if(debug==5u)lit=vec3(depth/(depth+128.0));
    if(debug==6u) {
        vec4 old=frame.ao_previous_projection*vec4(s.position,1),now=frame.view_projection*vec4(s.position,1);
        lit=old.w>0.0&&now.w>0.0?vec3(0.5+vec2(4,-4)*(old.xy/old.w-now.xy/now.w),0):vec3(0);
    }
    if(debug==7u)lit=pusu_encode(direct);
    if(debug==8u)lit=pusu_encode(indirect);
    if(debug==9u)lit=pusu_encode(spec);
    if(debug==10u)lit=vec3(visible*objectShadow);
    if(debug==11u)lit=vec3(ao);
    if(debug==12u)lit=pusu_encode(emission);
    if(debug==13u)lit=pusu_encode(tracedSky);
    if(debug==14u)lit=vec3(float(traceCount)/24.0);
    if(debug==15u)lit=vec3(float(candidateCount)/32.0);
    if(debug==16u)lit=vec3(historyConfidence);
    if(debug==17u)lit=vec3(sqrt(localVariance)*10.0);
    if(debug==18u)lit=vec3(historyConfidence==0.0?1:0);
    if(debug==19u)lit=vec3(dot(lit,vec3(0.2126,0.7152,0.0722)));
    if(debug==22u)lit=bakedShadowDebug;
    return vec4(frame.flags.x!=0u?lit:pusu_encode(lit),c.a);
}
