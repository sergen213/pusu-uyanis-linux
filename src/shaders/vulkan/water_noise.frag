#version 460
// Enhanced water: the calm-surface noise tile, drawn once. Four octaves of value noise whose lattices repeat across
// the tile, so it wraps seamlessly: r the height in [0, 1], gb its gradient per base lattice cell. water.glsl reads
// it through its mip chain, so octaves finer than a pixel average away instead of shimmering.
layout(location=0) in vec2 uv;
layout(location=0) out vec4 noise;
layout(push_constant) uniform WaterNoise { float size; } pc;
const float kCells=8.0; // base lattice cells across the tile
float lattice(vec2 c,float period) {
    uvec2 q=uvec2(ivec2(mod(c,period)));
    uint n=(q.x*1597334677u)^(q.y*3812015801u)^(uint(period)*2654435761u);
    n=(n^(n>>15))*2246822519u;
    return float(n>>8)*(1.0/16777216.0);
}
vec3 value(vec2 p,float period) {
    vec2 i=floor(p),f=fract(p);
    vec2 u=f*f*(3.0-2.0*f),du=6.0*f*(1.0-f);
    float a=lattice(i,period),b=lattice(i+vec2(1,0),period),c=lattice(i+vec2(0,1),period),d=lattice(i+vec2(1,1),period);
    float k=a-b-c+d;
    return vec3(a+(b-a)*u.x+(c-a)*u.y+k*u.x*u.y,du*vec2(b-a+k*u.y,c-a+k*u.x));
}
void main() {
    vec2 x=gl_FragCoord.xy/pc.size*kCells;
    vec3 acc=vec3(0.0);
    float a=0.5,f=1.0,norm=0.0;
    for(int i=0;i<4;++i) {
        vec3 n=value(x*f,kCells*f);
        acc+=vec3(a*n.x,a*f*n.yz);
        norm+=a;
        a*=0.5;f*=2.0;
    }
    noise=vec4(acc/norm,1.0);
}
