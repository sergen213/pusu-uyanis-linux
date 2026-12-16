#version 450
layout(location=0) in vec2 uv;
layout(location=0) out vec4 output_color;
layout(set=0,binding=0) uniform sampler2D image;
layout(set=0,binding=1) uniform sampler2D bloom_image;
layout(set=0,binding=3) uniform sampler2D receiver;
layout(set=0,binding=4) uniform sampler2D previous_receiver;
layout(set=0,binding=5) uniform sampler2D previous_scene;
layout(set=0,binding=6) uniform sampler2D exposure_image;
layout(push_constant) uniform QualityPush {
    uint operation,hdr,layer,adapt;
    vec2 direction;float gamma_value,exposure_ev;
    float bloom_strength,alpha;uint temporal,packed_guide;
    mat4 previous_clip;
    uint physical,debug,auto_exposure;
    float adaptation;
} pc;
vec3 encode_srgb(vec3 c) {
    c=max(c,vec3(0));
    return mix(12.92*c,1.055*pow(c,vec3(1.0/2.4))-0.055,greaterThan(c,vec3(0.0031308)));
}
vec3 decode_srgb(vec3 c) {
    c=max(c,vec3(0));
    return mix(c/12.92,pow((c+0.055)/1.055,vec3(2.4)),greaterThan(c,vec3(0.04045)));
}
// Linear through middle gray. One scale for all channels preserves hue as the
// brightest channel enters a tangent-continuous shoulder and rolls toward white.
vec3 neutral_display(vec3 c) {
    const float knee=0.6;
    float peak=max(c.r,max(c.g,c.b));
    if(peak<=knee)return c;
    float mapped=1.0-(1.0-knee)*(1.0-knee)/(peak+1.0-2.0*knee);
    float excess=peak-mapped;
    return mix(c*(mapped/peak),vec3(mapped),excess/(4.0+excess));
}
float meter_tile() {
    float sum=0.0;
    for(int y=0;y<4;++y)for(int x=0;x<4;++x) {
        vec2 offset=((vec2(x,y)+0.5)*0.25-0.5)*pc.direction;
        vec3 rgb=textureLod(image,uv+offset,0.0).rgb;
        float luminance=dot(max(rgb,vec3(0)),vec3(0.2126,0.7152,0.0722));
        sum+=log2(clamp(luminance,1.0/256.0,16.0));
    }
    return sum/16.0;
}
vec2 adapt_exposure() {
    // Bilinear taps at texel corners average each 2x2 group of log luminances.
    vec2 step_uv=2.0/vec2(textureSize(image,0));
    float sum=0.0;
    for(int y=0;y<8;++y)for(int x=0;x<8;++x)
        sum+=textureLod(image,(vec2(x,y)+0.5)*step_uv,0.0).r;
    float ev=clamp((log2(0.18)-sum/64.0)*0.6,-2.0,2.0);
    if(pc.adaptation<1.0) {
        vec2 previous=texelFetch(bloom_image,ivec2(0),0).rg;
        ev=mix(previous.x+previous.y,ev,pc.adaptation);
    }
    // Keep sub-half-ULP adjustments at high frame rates and slow adaptation.
    float coarse=unpackHalf2x16(packHalf2x16(vec2(ev,0))).x;
    return vec2(coarse,ev-coarse);
}
float surface_id(vec4 guide) {
    return pc.packed_guide!=0u?mod(guide.w,65536.0):guide.w;
}
vec3 reconstruct(vec3 current) {
    ivec2 size=textureSize(receiver,0);
    vec2 pixel=uv*vec2(size)-0.5;
    ivec2 base=ivec2(floor(pixel));
    if(any(lessThan(base,ivec2(0)))||any(greaterThanEqual(base+1,size)))return current;
    vec4 center=texelFetch(receiver,base,0);
    float id=surface_id(center);
    if(id==0.0||center.y<=0.0)return current;
    vec2 f=fract(pixel);
    float inv_depth=0.0;
    vec3 lo=current,hi=current;
    // The entire bilinear footprint must belong to one static surface.
    for(int y=0;y<2;++y)for(int x=0;x<2;++x) {
        ivec2 q=base+ivec2(x,y);
        vec4 guide=texelFetch(receiver,q,0);
        if(surface_id(guide)!=id||abs(guide.y-center.y)>center.y*0.015)return current;
        inv_depth+=(x==0?1.0-f.x:f.x)*(y==0?1.0-f.y:f.y)/guide.y;
        vec3 sample_rgb=texelFetch(image,q,0).rgb;
        lo=min(lo,sample_rgb);hi=max(hi,sample_rgb);
    }
    vec2 ndc=uv*vec2(2,-2)+vec2(-1,1);
    vec4 clip=pc.previous_clip*vec4(vec3(ndc,-1.0)/inv_depth,1.0);
    if(!(clip.w>0.0)||any(isnan(clip))||any(isinf(clip))||any(greaterThan(abs(clip.xyz),vec3(clip.w))))return current;
    vec2 old_uv=clip.xy/clip.w*vec2(0.5,-0.5)+0.5;
    if(length(old_uv-uv)>0.12)return current;
    vec2 old_pixel=old_uv*vec2(size);
    ivec2 old=ivec2(floor(old_pixel));
    if(any(lessThan(old,ivec2(0)))||any(greaterThanEqual(old,size)))return current;
    vec4 guide=texelFetch(previous_receiver,old,0);
    if(surface_id(guide)!=id||abs(guide.y-clip.w)>clamp(clip.w*0.003,0.03,1.0))return current;
    // Motion supplies a second sampling phase. Prefer it only if it samples
    // closer to this output pixel than the nearest current texel.
    float gain=length(min(f,1.0-f))-length(fract(old_pixel)-0.5);
    if(gain<=0.0)return current;
    vec3 prior=texelFetch(previous_scene,old,0).rgb;
    vec3 bounded=clamp(prior,lo,hi);
    float trust=1.0-smoothstep(0.005,0.04,length(prior-bounded));
    return mix(current,bounded,trust*smoothstep(0.0,0.55,gain));
}
void main() {
    if(pc.operation==7u) {
        output_color=vec4(meter_tile(),0,0,1);
        return;
    }
    if(pc.operation==8u) {
        output_color=vec4(adapt_exposure(),0,1);
        return;
    }
    if(pc.operation==6u) {
        output_color=texelFetch(image,ivec2(gl_FragCoord.xy),0);
        return;
    }
    vec4 source=texture(image,uv);
    vec3 c=pc.temporal!=0u?reconstruct(source.rgb):source.rgb;
    if(pc.operation==5u) {
        output_color=vec4(c,source.a);
        return;
    }
    if(pc.operation==1u) {
        float peak=max(c.r,max(c.g,c.b));
        c*=max(peak-0.8,0.0)/max(peak,0.0001);
    } else if(pc.operation==2u) {
        c*=0.227027;
        c+=texture(image,uv+pc.direction*1.384615).rgb*0.316216;
        c+=texture(image,uv-pc.direction*1.384615).rgb*0.316216;
        c+=texture(image,uv+pc.direction*3.230769).rgb*0.070270;
        c+=texture(image,uv-pc.direction*3.230769).rgb*0.070270;
    } else if(pc.operation==0u) {
        if(pc.debug!=0u) {
            if(pc.debug==20u)c=log2(1.0+max(c,vec3(0))*16.0)/8.0;
            if(pc.debug==21u) {
                vec2 stops=pc.auto_exposure!=0u?texelFetch(exposure_image,ivec2(0),0).rg:vec2(0);
                float ev=pc.exposure_ev+stops.x+stops.y;
                float y=dot(c,vec3(0.2126,0.7152,0.0722))*exp2(ev);
                // Middle gray is green; red/blue mark positive/negative stops.
                float delta=log2(max(y,1e-6)/0.18);
                c=clamp(vec3(delta/4.0,1.0-abs(delta)/4.0,-delta/4.0),0.0,1.0);
            }
            output_color=vec4(c,1);
            return;
        }
        c+=texture(bloom_image,uv).rgb*pc.bloom_strength;
        if(pc.hdr!=0u) {
            if(pc.physical!=0u) {
                float ev=pc.exposure_ev;
                if(pc.auto_exposure!=0u) {
                    vec2 stops=texelFetch(exposure_image,ivec2(0),0).rg;
                    ev+=stops.x+stops.y;
                }
                c=encode_srgb(neutral_display(clamp(c,0.0,65504.0)*exp2(ev)));
            } else {
                c=max(c*exp2(pc.exposure_ev),vec3(0));
                c=encode_srgb(c/(1.0+c));
            }
        }
        // Parity mode intentionally preserves the original byte-domain algebra.
        c=pow(max(c,vec3(0)),vec3(1.0/pc.gamma_value));
    } else if(pc.operation==3u && pc.hdr!=0u) {
        // Original history stores clipped display RGB8, never a tone-mapped frame.
        c=encode_srgb(c);
    } else if(pc.operation==4u && pc.adapt!=0u) {
        // SRGB attachment hardware encodes once; our SDR source is already encoded.
        c=decode_srgb(c);
    }
    output_color=vec4(c,1);
}
