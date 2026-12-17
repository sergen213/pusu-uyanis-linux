#version 460
// Enhanced water's bed caustics (water_caustics.vert): each landed triangle's gain, summed by additive blending.
layout(location=0) flat in float vGain;
layout(location=0) out vec4 gain;
void main() { gain=vec4(vGain,0.0,0.0,0.0); }
