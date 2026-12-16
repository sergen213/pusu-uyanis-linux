// Linear reflectance. The fourth material component is emission, not F0.
vec3 physicalFresnel(vec3 albedo,vec4 pbr,float cosine) {
    float f=(pbr.z-1.0)/(pbr.z+1.0);
    vec3 f0=mix(vec3(f*f),albedo,pbr.y);
    float x=1.0-clamp(cosine,0.0,1.0);
    return mix(f0,vec3(1),x*x*x*x*x);
}

// For nearby rectangles sample solid angle rather than area: the latter
// produces rare A/d² spikes as a receiver approaches a bright panel.
// In light-plane coordinates the marginal CDF in x is the swept solid angle;
// the conditional CDF in y is proportional to y / sqrt(x² + y² + z²).
vec2 physicalPanelSample(vec2 xi,vec2 angles,vec2 k,float z,vec2 yBounds) {
    float angle=mix(angles.x,angles.y,xi.x);
    float s=sin(angle),c=cos(angle);
    // Invert angle = asin(k.y*p) - asin(k.x*p), p=x/sqrt(x²+z²).
    float p=s/max(length(vec2(k.y-k.x*c,k.x*s)),1e-8);
    float x=z*p*inversesqrt(max(1.0-p*p,1e-8));
    float d2=x*x+z*z;
    vec2 h=yBounds*inversesqrt(d2+yBounds*yBounds);
    float q=mix(h.x,h.y,xi.y);
    return vec2(x,q*sqrt(d2/max(1.0-q*q,1e-8)));
}

layout(constant_id=0) const bool indirectOnly=false;
bool hasDirectSources() {
    return !indirectOnly&&(frame.flags.w!=0u||frame.area_lights[0].center_area.w>0.0||frame.area_lights[0].normal.w!=0.0);
}

vec3 physicalDirect(vec3 pos,vec3 n,vec3 facet,vec3 view,vec3 albedo,vec4 pbr,int samples,out float visibility) {
    const float pi=3.14159265;
    visibility=1.0;
    if(!hasDirectSources())return vec3(0);
    float nv=clamp(dot(n,view),0.0,1.0);
    if(nv<=0.0)return vec3(0);
    float alpha=max(pbr.x*pbr.x,0.0025),a2=alpha*alpha;
    float smithV=sqrt(nv*nv*(1.0-a2)+a2);
    float epsilon=pusu_ray_epsilon(pos);
    vec3 radiance=vec3(0);
    float incident=0.0,unblocked=0.0;
    // A static per-pixel shift avoids frame-to-frame shadow shimmer. Only
    // progressive reference captures advance the sequence with phase.
    vec2 pixel=floor(gl_FragCoord.xy);
    vec2 shift=fract(vec2(dot(pixel,vec2(0.75487767,0.56984029)),dot(pixel,vec2(0.43857902,0.81917251))));
    if(frame.transport.x==5u)shift=fract(shift+float(frame.transport.w)*vec2(0.75487767,0.56984029));
    // Slot -1 is the sun. All source types share the same alpha-aware query.
    for(int i=frame.flags.w!=0u?-1:0;i<frame.area_lights.length();++i) {
        bool sun=i<0;
        vec3 axisU,axisV,center,power,normal;
        float area=0.0,kind=0.0,inner=0.0,outer=0.0;
        float sinRadius=0.0,z=0.0,solidAngle=0.0;
        vec2 angles,k,yBounds,halfSize,offset;
        int count=samples;
        if(sun) {
            if(frame.light_color.w<=0.0)continue;
            center=frame.light_direction.xyz;
            power=frame.light_color.rgb*(pi*frame.light_color.w);
            sinRadius=sin(0.5*frame.optics.y);
            if(dot(n,center)<=-sinRadius)continue;
            if(sinRadius==0.0)count=1;
            axisU=normalize(cross(abs(center.z)<0.9?vec3(0,0,1):vec3(1,0,0),center));
            axisV=cross(center,axisU);
        } else {
            GpuAreaLight light=frame.area_lights[i];
            kind=light.normal.w;
            area=light.center_area.w;
            if(kind==0.0&&area<=0.0)break;
            if(light.color.a<=0.0)continue;
            center=light.center_area.xyz-pos;
            normal=light.normal.xyz;
            power=pusu_decode(light.color.rgb)*light.color.a;
            if(kind!=0.0) {
                count=1;
                inner=light.axis_u.w;outer=light.axis_v.w;
            } else {
                axisU=light.axis_u.xyz;axisV=light.axis_v.xyz;
                z=-dot(center,normal);
                if(z<=epsilon||dot(n,center)+abs(dot(n,axisU))+abs(dot(n,axisV))<=0.0)continue;
                // Far or skewed emitters use the uniform-area estimator.
                if(dot(center,center)<4.0*area&&abs(dot(axisU,axisV))<0.000025*area) {
                    halfSize=vec2(length(axisU),length(axisV));
                    offset=vec2(dot(center,axisU),dot(center,axisV))/halfSize;
                    vec2 xBounds=offset.x+vec2(-halfSize.x,halfSize.x);
                    yBounds=offset.y+vec2(-halfSize.y,halfSize.y);
                    k=yBounds*inversesqrt(z*z+yBounds*yBounds);
                    vec2 p=xBounds*inversesqrt(z*z+xBounds*xBounds);
                    angles=asin(clamp(p*k.y,-1.0,1.0))-asin(clamp(p*k.x,-1.0,1.0));
                    solidAngle=angles.y-angles.x;
                }
            }
        }
        vec2 jitter=fract(shift+float(i+1)*vec2(0.41421356,0.73205081));
        float invCount=1.0/float(count);
        for(int j=0;j<count;++j) {
            vec2 xi=vec2((float(j)+jitter.x)*invCount,fract(float(j)*0.61803399+jitter.y));
            vec3 l,ray;
            float extent,weight;
            if(sun) {
                // Uniform projected disk, normalized to preserve axial irradiance.
                float r=sinRadius*sqrt(xi.x),phi=2.0*pi*xi.y;
                float axial=sqrt(1.0-r*r);
                l=center*axial+r*(axisU*cos(phi)+axisV*sin(phi));
                weight=1.0/axial;
                ray=l;extent=frame.light_direction.w;
            } else {
                vec3 delta=center;
                if(kind==0.0) {
                    vec2 uv=2.0*xi-1.0;
                    if(solidAngle>0.0)
                        uv=clamp((physicalPanelSample(xi,angles,k,z,yBounds)-offset)/halfSize,-1.0,1.0);
                    delta+=axisU*uv.x+axisV*uv.y;
                }
                float d2=dot(delta,delta);
                if(d2<=16.0*epsilon*epsilon||dot(n,delta)<=epsilon)continue;
                l=delta*inversesqrt(d2);
                weight=1.0/d2;
                if(kind==0.0)weight=solidAngle>0.0?solidAngle:area*max(-dot(normal,l),0.0)/d2;
                if(kind==2.0) {
                    float cone=-dot(normal,l);
                    weight*=inner>outer?smoothstep(outer,inner,cone):step(outer,cone);
                }
                // Aim from the offset origin, not parallel to the original
                // segment: at grazing angles that could hit the lamp itself.
                ray=delta-facet*epsilon;
                extent=length(ray)-2.0*epsilon;
            }
            float nl=dot(n,l);
            if(nl<=0.0||dot(facet,l)<=0.0||weight<=0.0)continue;
            vec3 irradiance=power*(weight*nl*invCount);
            float energy=dot(irradiance,vec3(0.2126,0.7152,0.0722));
            if(energy<=0.0)continue;
            incident+=energy;
            if((frame.flags.y&1u)!=0u&&pusu_ray_visibility(pos,facet,ray,extent)==0.0)continue;
            unblocked+=energy;
            // GGX distribution and height-correlated Smith masking-shadowing.
            vec3 h=normalize(view+l);
            float nh=clamp(dot(n,h),0.0,1.0);
            float d=(1.0-nh*nh)+nh*nh*a2;
            float distribution=a2/(pi*d*d);
            float smithL=sqrt(nl*nl*(1.0-a2)+a2);
            float masking=0.5/max(nl*smithV+nv*smithL,1e-7);
            vec3 f=physicalFresnel(albedo,pbr,dot(h,view));
            vec3 diffuse=(1.0-f)*albedo*((1.0-pbr.y)/pi);
            radiance+=irradiance*(diffuse+f*(distribution*masking));
        }
    }
    if(incident>0.0)visibility=unblocked/incident;
    return radiance;
}
