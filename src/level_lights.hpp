#pragma once

#include "assets.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>
#include <unordered_map>
#include <vector>

// Light information recovered from a retail level for the ray-traced path.
// The level ships no light entities: the light grid and the lightmaps are the
// only record. Everything here reads them the way the map compiler wrote them,
// not the way the original executable displays them (see grid_direction).
namespace pusu::level_lights {

struct Rgb { float r{}, g{}, b{}; };
inline float luminance(Rgb c) { return 0.2126f*c.r+0.7152f*c.g+0.0722f*c.b; }

// Compiler convention: byte 6 is the angle from +Z, byte 7 the azimuth, each
// 0..255 for 0..360 degrees. The original game (00408030) reads byte 6 as an
// elevation instead; only the Original renderer keeps that.
inline Vec3 grid_direction(const LightSample& s) {
    const float polar=float(s.elevation)*(2*std::numbers::pi_v<float>/255);
    const float azimuth=float(s.azimuth)*(2*std::numbers::pi_v<float>/255);
    return {std::sin(polar)*std::cos(azimuth),std::sin(polar)*std::sin(azimuth),std::cos(polar)};
}
// The compiler places cell (0,0,0) at ceil(minimum / spacing) * spacing. Lamp
// objects line up with the stored directions only under this origin.
inline Vec3 grid_origin(const LightGrid& g) {
    return {float(g.origin_cells[0])*float(g.spacing[0]),float(g.origin_cells[1])*float(g.spacing[1]),
            float(g.origin_cells[2])*float(g.spacing[2])};
}
inline bool grid_usable(const LightGrid& g) {
    return !g.samples.empty()&&g.dimensions[0]&&g.dimensions[1]&&g.dimensions[2]&&
        g.samples.size()==std::size_t(g.dimensions[0])*g.dimensions[1]*g.dimensions[2];
}
inline float byte_luminance(const std::array<std::uint8_t,3>& c) {
    return 0.2126f*c[0]+0.7152f*c[1]+0.0722f*c[2];
}
// Displayed lightmap units: stored byte times the renderer's gain of four.
constexpr float light_gain=4.0f/255.0f;
// Ambient-to-directed ratio the compiler writes for a single light (measured
// on pure sun cells: directed 51,51,34 with ambient 6,6,4).
constexpr float single_light_ratio=0.118f;

// Two words per cell: ambient RGB + directed R, then directed GB + an
// octahedral direction (8+8 bits). Cells inside solids stay zero.
inline std::vector<std::uint32_t> pack_grid(const LightGrid& g) {
    std::vector<std::uint32_t> words(g.samples.size()*2);
    for(std::size_t i=0;i<g.samples.size();++i) {
        const auto& s=g.samples[i];
        Vec3 n=grid_direction(s);
        const float sum=std::abs(n.x)+std::abs(n.y)+std::abs(n.z);
        float x=n.x/sum,y=n.y/sum;
        if(n.z<0) {
            const float ox=(1-std::abs(y))*(x>=0?1.f:-1.f),oy=(1-std::abs(x))*(y>=0?1.f:-1.f);
            x=ox;y=oy;
        }
        const auto code=[](float v){return std::uint32_t(std::lround(std::clamp(v*0.5f+0.5f,0.f,1.f)*255));};
        words[i*2]=s.ambient[0]|std::uint32_t(s.ambient[1])<<8|std::uint32_t(s.ambient[2])<<16|std::uint32_t(s.directed[0])<<24;
        words[i*2+1]=s.directed[1]|std::uint32_t(s.directed[2])<<8|code(x)<<16|code(y)<<24;
    }
    return words;
}

// The flat value the compiler left where no light arrives, in displayed
// lightmap units. A level with such a floor has one exact grey covering a
// large share of its lit texels; a level without one returns its first
// percentile, which is close to black.
struct Floor { float value{}; bool flat{}; };
inline Floor lightmap_floor(const Level& level) {
    std::array<std::uint64_t,256> grey{},lum{};
    std::uint64_t used=0;
    for(const auto& map:level.lightmaps)
        for(std::size_t p=0;p<map.size();p+=3) {
            const unsigned r=map[p],g=map[p+1],b=map[p+2];
            if(!(r|g|b))continue;
            ++used;
            if(r==g&&g==b)++grey[r];
            ++lum[std::min(255u,unsigned(0.2126f*r+0.7152f*g+0.0722f*b+0.5f))];
        }
    if(!used)return {};
    const auto mode=std::size_t(std::max_element(grey.begin(),grey.end())-grey.begin());
    if(grey[mode]*10>=used&&mode<64)return {std::min(1.f,float(mode)*light_gain),true};
    std::uint64_t seen=0;
    for(unsigned v=0;v<256;++v) {
        seen+=lum[v];
        if(seen*100>=used)return {std::min(1.f,float(v)*light_gain),false};
    }
    return {};
}

struct Sun { Vec3 direction; Rgb color; std::size_t cells{}; };
// A sun shows up as thousands of cells with one identical direction and the
// single-light ambient ratio. Interiors lit by lamps never produce that.
inline std::optional<Sun> recover_sun(const Level& level) {
    const auto& g=level.light_grid;
    if(!grid_usable(g))return {};
    std::unordered_map<std::uint32_t,std::uint32_t> bins;
    std::size_t directed=0;
    for(const auto& s:g.samples) {
        const float d=byte_luminance(s.directed);
        if(d<=0)continue;
        ++directed;
        if(byte_luminance(s.ambient)<=d*(single_light_ratio+0.02f)&&s.elevation<64)
            ++bins[std::uint32_t(s.elevation)<<8|s.azimuth];
    }
    std::uint32_t key=0,count=0;
    for(const auto& [k,c]:bins)if(c>count){key=k;count=c;}
    if(count<300||std::size_t(count)*100<directed)return {};
    Sun sun;sun.cells=count;
    double r=0,gsum=0,b=0;
    for(const auto& s:g.samples)
        if((std::uint32_t(s.elevation)<<8|s.azimuth)==key&&byte_luminance(s.directed)>0&&
           byte_luminance(s.ambient)<=byte_luminance(s.directed)*(single_light_ratio+0.02f)) {
            r+=s.directed[0];gsum+=s.directed[1];b+=s.directed[2];
        }
    LightSample probe;probe.elevation=std::uint8_t(key>>8);probe.azimuth=std::uint8_t(key);
    sun.direction=grid_direction(probe);
    const double peak=std::max({r,gsum,b,1.0});
    sun.color={float(r/peak),float(gsum/peak),float(b/peak)};
    return sun;
}

struct Fit { Rgb color; float intensity{}; unsigned cells{}; float aligned{}; };
// Is there a baked light at this position? Lit cells around a real lamp point
// at it. Intensity is in displayed lightmap units times squared distance, so
// intensity / d² is what the lamp added to a facing lightmap texel.
inline std::optional<Fit> fit_light(const Level& level,Vec3 position,float reach=128.f,float nearest=10.f) {
    const auto& g=level.light_grid;
    if(!grid_usable(g))return {};
    const Vec3 origin=grid_origin(g);
    const float p[3]{position.x,position.y,position.z},o[3]{origin.x,origin.y,origin.z};
    int low[3],high[3];
    for(int a=0;a<3;++a) {
        const float spacing=float(g.spacing[a]);
        low[a]=std::max(0,int(std::floor((p[a]-reach-o[a])/spacing)));
        high[a]=std::min(int(g.dimensions[a])-1,int(std::ceil((p[a]+reach-o[a])/spacing)));
        if(high[a]<low[a])return {};
    }
    std::vector<float> estimates;
    double total=0,matched=0,r=0,gsum=0,b=0;
    for(int z=low[2];z<=high[2];++z)for(int y=low[1];y<=high[1];++y)for(int x=low[0];x<=high[0];++x) {
        const auto& s=g.samples[std::size_t(x)+std::size_t(g.dimensions[0])*(std::size_t(y)+std::size_t(g.dimensions[1])*std::size_t(z))];
        const float d=byte_luminance(s.directed);
        if(d<=0)continue;
        const Vec3 delta{p[0]-(o[0]+float(x)*float(g.spacing[0])),p[1]-(o[1]+float(y)*float(g.spacing[1])),
                         p[2]-(o[2]+float(z)*float(g.spacing[2]))};
        const float distance=std::sqrt(delta.x*delta.x+delta.y*delta.y+delta.z*delta.z);
        if(distance<nearest||distance>reach)continue;
        total+=d;
        const Vec3 n=grid_direction(s);
        const float cosine=(n.x*delta.x+n.y*delta.y+n.z*delta.z)/distance;
        if(cosine<0.85f)continue;
        matched+=d;
        estimates.push_back(d*light_gain*distance*distance/cosine);
        r+=s.directed[0];gsum+=s.directed[1];b+=s.directed[2];
    }
    if(estimates.size()<4||matched<0.12*total)return {};
    const auto middle=estimates.begin()+std::ptrdiff_t(estimates.size()/2);
    std::nth_element(estimates.begin(),middle,estimates.end());
    Fit fit;fit.intensity=*middle;fit.cells=unsigned(estimates.size());fit.aligned=float(matched/total);
    const double y=0.2126*r+0.7152*gsum+0.0722*b;
    fit.color=y>0?Rgb{float(r/y),float(gsum/y),float(b/y)}:Rgb{1,1,1};
    return fit;
}

} // namespace pusu::level_lights
