#pragma once

#include "renderer_vulkan_private.hpp"
#include "scene_math.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <locale>
#include <numbers>
#include <sstream>
#include <string_view>

namespace pusu::physical_lights {

// Planckian locus xy fit (1667..25000 K), then XYZ to linear sRGB. Only
// chromaticity matters here, so the common 1/y factor cancels below.
constexpr std::array<double,3> black_body(double kelvin) {
    const double t=1000/kelvin;
    const double x=kelvin<=4000 ? ((-0.2661239*t-0.2343580)*t+0.8776956)*t+0.179910
                               : ((-3.0258469*t+2.1070379)*t+0.2226347)*t+0.240390;
    const double y=kelvin<=2222 ? ((-1.1063814*x-1.34811020)*x+2.18555832)*x-0.20219683
                  :kelvin<=4000 ? ((-0.9549476*x-1.37418593)*x+2.09137015)*x-0.16748867
                                : ((3.0817580*x-5.87338670)*x+3.75112997)*x-0.37001483;
    const double z=1-x-y;
    return {3.2404542*x-1.5371385*y-0.4985314*z,-0.9692660*x+1.8760108*y+0.0415560*z,
            0.0556434*x-0.2040259*y+1.0572252*z};
}

inline std::array<float,4> emission(float kelvin,float intensity) {
    constexpr auto white=black_body(6500);
    auto rgb=black_body(kelvin);
    for(unsigned i=0;i<3;++i)rgb[i]=std::max(0.0,rgb[i]/white[i]);
    const double peak=std::max({rgb[0],rgb[1],rgb[2]});
    const double y=0.2126*rgb[0]+0.7152*rgb[1]+0.0722*rgb[2];
    const auto encode=[peak](double channel){
        const double c=channel/peak;
        return float(c<=0.0031308?12.92*c:1.055*std::pow(c,1/2.4)-0.055);
    };
    // The shader decodes RGB and multiplies by alpha. Keep the requested
    // luminance even when warm or cold chromaticity reduces the other channels.
    return {encode(rgb[0]),encode(rgb[1]),encode(rgb[2]),float(intensity*peak/y)};
}

struct Lamp {
    std::string selector;
    vk_detail::GpuAreaLight gpu;
    Vec3 movement;
    float move_hz{},pulse_hz{},depth{};

    bool matches(const Level& level) const {
        if(selector=="*")return true;
        const std::string_view key=selector;
        if(key.starts_with("shader:"))
            return std::any_of(level.shaders.begin(),level.shaders.end(),[&](const Shader& s){return s.name==key.substr(7);});
        return std::any_of(level.triggers.begin(),level.triggers.end(),[&](const Trigger& t){return t.name==key.substr(8);});
    }
};

inline bool parse(std::istream& row,Lamp& lamp) {
    const auto vector=[&](Vec3& v){return (row>>v.x>>v.y>>v.z)&&std::isfinite(dot(v,v));};
    std::string kind;
    Vec3 center;
    float kelvin,intensity;
    if(!(row>>kind)||!vector(center)||!(row>>kelvin>>intensity)||
       !(kelvin>=1667&&kelvin<=25000&&intensity>0))return false;
    if(lamp.selector!="*"&&!(lamp.selector.starts_with("shader:")&&lamp.selector.size()>7)&&
                          !(lamp.selector.starts_with("trigger:")&&lamp.selector.size()>8))return false;
    auto& gpu=lamp.gpu;
    gpu.center_area={center.x,center.y,center.z,1};
    if(kind=="point")gpu.normal[3]=1;
    else if(kind=="spot") {
        Vec3 direction;
        float inner,outer;
        if(!vector(direction)||!(length(direction)>0)||!(row>>inner>>outer)||
           !(inner>=0&&inner<=outer&&outer>0&&outer<=90))return false;
        const auto n=normalized(direction);
        gpu.normal={n.x,n.y,n.z,2};
        constexpr float radians=std::numbers::pi_v<float>/180;
        gpu.axis_u[3]=std::cos(inner*radians);
        gpu.axis_v[3]=std::cos(outer*radians);
    } else if(kind=="rect") {
        Vec3 u,v;
        if(!vector(u)||!vector(v))return false;
        const auto normal=cross(u,v);
        const float area=4*length(normal);
        if(!std::isfinite(area)||area<=0)return false;
        const auto n=normalized(normal);
        gpu.center_area[3]=area;
        gpu.normal={n.x,n.y,n.z,0};
        gpu.axis_u={u.x,u.y,u.z,0};
        gpu.axis_v={v.x,v.y,v.z,0};
    } else return false;
    std::string option;
    while(row>>option) {
        if(option=="pulse"&&!lamp.pulse_hz) {
            if(!(row>>lamp.pulse_hz>>lamp.depth)||!(lamp.pulse_hz>0&&lamp.depth>=0&&lamp.depth<=1))return false;
        } else if(option=="move"&&!lamp.move_hz) {
            if(!vector(lamp.movement)||!(row>>lamp.move_hz)||!(lamp.move_hz>0))return false;
        } else return false;
    }
    gpu.color=emission(kelvin,intensity);
    return std::isfinite(gpu.color[3]*(1+lamp.depth));
}

inline std::vector<Lamp> load() {
    std::vector<Lamp> lamps;
    const char* path=std::getenv("PUSU_LIGHTS");
    if(!path||!*path)return lamps;
    std::ifstream file(path);
    if(!file) {
        std::fprintf(stderr,"PUSU_LIGHTS: cannot open %s\n",path);
        return lamps;
    }
    std::string line;
    unsigned number=0;
    while(std::getline(file,line)) {
        ++number;
        if(const auto comment=line.find('#');comment!=std::string::npos)line.resize(comment);
        std::istringstream row(line);
        row.imbue(std::locale::classic());
        Lamp lamp;
        if(!(row>>lamp.selector))continue;
        if(parse(row,lamp))lamps.push_back(std::move(lamp));
        else std::fprintf(stderr,"PUSU_LIGHTS: %s:%u: ignoring invalid lamp\n",path,number);
    }
    return lamps;
}

} // namespace pusu::physical_lights

namespace pusu {
inline void append_physical_lights(vk_detail::AreaLights& lights,const RenderScene& scene) {
    static const auto lamps=physical_lights::load();
    if(lamps.empty()||!scene.level)return;
    // Authored selectors are resolved only on a level change. Pointer alone
    // is insufficient because a level can be reconstructed at the same address.
    struct Selection {
        const Level* level{};
        std::uint64_t generation{};
        std::array<const physical_lights::Lamp*,std::tuple_size_v<vk_detail::AreaLights>> active{};
        std::size_t count{};
    };
    static thread_local Selection selected;
    if(selected.level!=scene.level||selected.generation!=scene.generation) {
        selected.level=scene.level;
        selected.generation=scene.generation;
        selected.count=0;
        for(const auto& lamp:lamps) {
            if(!lamp.matches(*scene.level))continue;
            selected.active[selected.count++]=&lamp;
            if(selected.count==selected.active.size())break;
        }
    }
    auto slot=std::find_if(lights.begin(),lights.end(),[](const auto& l){return l.center_area[3]==0;});
    const auto wave=[&](float hz){return float(std::sin(2*std::numbers::pi*hz*scene.time_seconds));};
    for(std::size_t i=0;i<selected.count&&slot!=lights.end();++i,++slot) {
        const auto& lamp=*selected.active[i];
        *slot=lamp.gpu;
        if(lamp.move_hz) {
            const auto delta=lamp.movement*wave(lamp.move_hz);
            slot->center_area[0]+=delta.x;
            slot->center_area[1]+=delta.y;
            slot->center_area[2]+=delta.z;
        }
        if(lamp.pulse_hz)slot->color[3]*=1+lamp.depth*wave(lamp.pulse_hz);
    }
}
} // namespace pusu
