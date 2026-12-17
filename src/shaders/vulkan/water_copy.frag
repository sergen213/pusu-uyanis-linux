#version 460
// Enhanced water: the scene behind the water, copied once the opaque world and the characters are drawn.
// Colour keeps the scene target's own encoding. Depth becomes view depth in world units (the scene projection is
// GL-style with an effectively infinite far plane, so depth = 1 - near / w), 1e30 where nothing was drawn.
layout(location=0) in vec2 uv;
layout(location=0) out vec4 scene_color;
layout(location=1) out float scene_depth;
layout(set=0,binding=0) uniform sampler2D color_image;
#ifdef PUSU_WATER_MSAA
layout(set=0,binding=1) uniform sampler2DMS depth_image;
#else
layout(set=0,binding=1) uniform sampler2D depth_image;
#endif
layout(push_constant) uniform WaterCopy { float near_plane; } pc;
void main() {
    ivec2 pixel=ivec2(gl_FragCoord.xy);
    scene_color=texelFetch(color_image,pixel,0);
    float d=texelFetch(depth_image,pixel,0).r;
    scene_depth=d<1.0?pc.near_plane/(1.0-d):1.0e30;
}
