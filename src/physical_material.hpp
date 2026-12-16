#pragma once

#include "resources.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace pusu {
namespace optical {

// Perceptual roughness, metalness, dielectric IOR, linear emission scale.
using Surface=std::array<float,4>;

inline Surface classify(const Material& m) {
    constexpr Surface rust{.84f,.05f,1.52f,0},paint{.47f,0,1.5f,0},wood{.68f,0,1.48f,0};
    constexpr Surface plaster{.91f,0,1.48f,0},stone{.74f,0,1.54f,0},brick{.83f,0,1.51f,0};
    constexpr Surface asphalt{.94f,0,1.5f,0},concrete{.86f,0,1.5f,0},fabric{.96f,0,1.45f,0};
    const ShaderNameEqual equal;
    const std::string_view name=m.name;
    const auto tag=[&](std::string_view value) { return equal(m.physical_material_name,value); };
    const auto prefix=[](std::string_view text,std::string_view start) {
        return ShaderNameEqual{}(text.substr(0,start.size()),start);
    };
    const auto family=[&](std::string_view start) { return prefix(name,start); };

    // The sound/impact label describes contact, not necessarily the top coat.
    if(family("textures/3te_metal_rusty/"))return rust;
    if(family("textures/3te_floor_flat/shd_moss_floor_"))return {.72f,0,1.4f,0};
    if(equal(name,"textures/3te_floor_tiled/shd_tiled_floor_02_water"))return {.26f,0,1.33f,0};
    if(family("textures/3te_liquid/")||tag("mat_water_01"))return {.12f,0,1.333f,0};
    if(tag("mat_glass_01")||tag("mat_glass_01_no_decal")||family("textures/3te_glass/"))return {.16f,0,1.52f,0};
    if(tag("mat_thin_painted_metal_01")||tag("mat_thick_painted_metal_01")||tag("mat_painted_metal_01"))
        return paint;
    if(tag("mat_thin_clean_metal_01")||tag("mat_thick_clean_metal_01")||tag("mat_thin_clean_metal_01_no_decal"))
        return {.36f,.95f,1.5f,0};
    if(tag("mat_stone_01"))return stone;
    if(tag("mat_brick_wall_covered_01"))return plaster;
    if(tag("mat_brick_wall_clean_01"))return brick;
    if(tag("mat_faience_wall_01"))return {.32f,0,1.52f,0};
    if(tag("mat_asphalt_01")||tag("mat_asphalt_01_no_decal"))return asphalt;
    if(tag("mat_concrete_01")||prefix(m.physical_material_name,"mat_concrete_wall_"))return concrete;
    if(tag("mat_coated_wood_01")||tag("mat_coated_wood_01_no_decal"))return {.49f,0,1.5f,0};
    if(tag("mat_clean_wood_01"))return wood;
    if(tag("mat_carpet_01")||tag("mat_fabric_01"))return fabric;
    if(tag("mat_plastic_01"))return {.42f,0,1.49f,0};

    // Implicit shaders are texture names. Mixed texture packs can have asphalt,
    // cement and stone in the same directory, so use the filename there.
    const auto leaf=name.substr(name.find_last_of("/\\")+1);
    if(prefix(leaf,"asphalt_")||prefix(leaf,"cement_asphalt"))return asphalt;
    if(prefix(leaf,"stone_"))return stone;
    if(prefix(leaf,"brick_wall_"))return brick;
    if(prefix(leaf,"cement_stucco")||prefix(leaf,"paint_flakingstucco"))return plaster;
    if(prefix(leaf,"old_concrete_")||prefix(leaf,"cement_"))return concrete;
    if(prefix(leaf,"rust_")||prefix(leaf,"metal_zoorusty"))return rust;
    if(prefix(leaf,"paint_whitemetal"))return paint;
    if(prefix(leaf,"wood_")||family("textures/3te_wood/"))return wood;
    if(family("textures/3te_fabric/")||family("textures/3te_cloth/")||family("textures/3te_floor_carpet/"))
        return fabric;
    return {.76f,0,1.5f,0};
}

inline float emission(const Material& m) {
    if(m.passes.front().texture.kind!=MaterialTextureKind::image)return 0;
    if(m.surface_light>0 && std::isfinite(m.surface_light))return std::min(m.surface_light/50.f,16.f);
    const auto is=[&](std::string_view name) { return ShaderNameEqual{}(m.name,name); };
    // The off street fixture uses exactly the same image as the lit one.
    if(is("textures/3te_light/shd_light_street")||is("textures/3te_light/shd_flouresan_01")||
       is("textures/3te_light/shd_flouresan_02")||is("textures/3te_light/shd_red_light_01"))return 1;
    if(is("3te_objects/cmp_monitor_04_glass")||is("3te_objects/cmp_monitor_05_glass")||
       is("3te_objects/cmp_monitor_06_glass")||is("3te_objects/cmp_monitor_07_glass")||
       is("3te_objects/cmp_laptop_01_screen")||is("3te_objects/eqp_monitor_flat_screen"))return .5f;
    return 0;
}

inline std::string_view token(std::string_view& row) {
    constexpr auto space=" \t\r";
    const auto first=row.find_first_not_of(space);
    if(first==row.npos)return {};
    row.remove_prefix(first);
    const auto word=row.substr(0,row.find_first_of(space));
    row.remove_prefix(word.size());
    return word;
}

inline void apply_overrides(const char* file,std::string_view name,Surface& result) {
    std::error_code error;
    if(std::filesystem::file_size(file,error)>1024*1024 || error)return;
    std::ifstream input(file);
    std::string line;
    while(std::getline(input,line)) {
        auto row=std::string_view(line).substr(0,line.find('#'));
        if(!ShaderNameEqual{}(name,token(row)))continue;
        Surface candidate{};
        constexpr Surface low{.04f,0,1,0},high{1,1,2.5f,16};
        std::size_t i=0;
        for(;i<candidate.size();++i) {
            const auto word=token(row);
            if(word.empty())break;
            const auto end=word.data()+word.size();
            const auto [ptr,ec]=std::from_chars(word.data(),end,candidate[i]);
            if(ec!=std::errc{}||ptr!=end||!(candidate[i]>=low[i]&&candidate[i]<=high[i]))break;
        }
        if(i==candidate.size()&&token(row).empty())result=candidate;
    }
}

} // namespace optical

inline std::array<float,4> physical_material(const Material& m) {
    auto result=optical::classify(m);
    // Compiler-only lights and sky are not local radiating surfaces.
    if(m.passes.empty()||m.sky!=MaterialSky::none)return result;
    result[3]=optical::emission(m);
    if(const char* file=std::getenv("PUSU_MATERIALS");file&&*file)
        optical::apply_overrides(file,m.name,result);
    return result;
}

} // namespace pusu
