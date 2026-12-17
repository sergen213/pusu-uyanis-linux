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

struct Family {
    std::string_view start;
    Surface surface;
};

inline Surface classify(const Material& m) {
    static constexpr Surface rust{.84f,.05f,1.52f,0},paint{.47f,0,1.5f,0},wood{.68f,0,1.48f,0};
    static constexpr Surface plaster{.91f,0,1.48f,0},stone{.74f,0,1.54f,0},brick{.83f,0,1.51f,0};
    static constexpr Surface asphalt{.94f,0,1.5f,0},concrete{.86f,0,1.5f,0},fabric{.96f,0,1.45f,0};
    static constexpr Surface water{.12f,0,1.333f,0},pane{.08f,0,1.52f,0},window{.14f,0,1.52f,0};
    static constexpr Surface tile{.28f,0,1.52f,0},steel{.32f,.95f,1.5f,0};
    // The sound/impact label describes contact, not necessarily the top coat,
    // so these shader names are read before it. The first match wins.
    static constexpr Family named[]{
        {"textures/3te_metal_rusty/",rust},
        {"textures/3te_floor_flat/shd_moss_floor_",{.72f,0,1.4f,0}},
        {"textures/3te_floor_tiled/shd_tiled_floor_02_water",{.2f,0,1.333f,0}},
        {"textures/3te_liquid/",water},
        {"textures/3te_effect/shd_mirror",{.02f,1,1.5f,0}},
        {"textures/3te_ground/shd_wet_ground_",{.24f,0,1.333f,0}},
        {"textures/3te_detail/shd_wet_",{.22f,0,1.333f,0}},
        {"textures/3te_ground/shd_cave_wall_",{.4f,0,1.333f,0}},
        {"textures/3te_glass/",pane},
        {"textures/3te_window/shd_window_",window},
        {"textures/3te_window/window_",window},
        {"textures/3te_floor_tiled/shd_tiled_floor_",tile},
        {"textures/3te_floor_tiled/tiled_floor_",tile},
        {"textures/3te_wall_faience/shd_dirty_faience_wall_",{.34f,0,1.52f,0}},
        {"textures/3te_wall_faience/",{.2f,0,1.52f,0}},
        {"textures/3te_wood/shd_polished_wood_",{.3f,0,1.5f,0}},
    };
    // Exposed metal that is smoother or coarser than plain sheet.
    static constexpr Family finish[]{
        {"textures/3te_metal/shd_thin_shiny_metal_",{.25f,1,1.5f,0}},
        {"textures/3te_metal_pipe/",{.26f,.95f,1.5f,0}},
        {"textures/3te_metal_grid/",{.3f,.95f,1.5f,0}},
        {"textures/3te_metal_fence/",{.3f,.9f,1.5f,0}},
        {"textures/3te_metal_riveted/",{.34f,.95f,1.5f,0}},
        {"textures/3te_metal_cover/",{.34f,.95f,1.5f,0}},
        {"textures/3te_metal_grippy/",{.38f,.95f,1.5f,0}},
    };
    const ShaderNameEqual equal;
    const std::string_view name=m.name;
    const auto tag=[&](std::string_view value) { return equal(m.physical_material_name,value); };
    const auto prefix=[](std::string_view text,std::string_view start) {
        return ShaderNameEqual{}(text.substr(0,start.size()),start);
    };
    const auto has=[&](std::string_view text,std::string_view word) {
        for(std::size_t i=0;i+word.size()<=text.size();++i)
            if(equal(text.substr(i,word.size()),word))return true;
        return false;
    };
    const auto family=[&](std::string_view start) { return prefix(name,start); };
    const auto leaf=name.substr(name.find_last_of("/\\")+1);

    for(const auto& known:named)if(family(known.start))return known.surface;
    if(tag("mat_water_01"))return water;
    // Vehicle and lamp glazing carries the label of the body around it.
    // "cam" is Turkish for glass.
    if(family("3te_objects/")&&(has(leaf,"glass")||(leaf.size()>4&&equal(leaf.substr(leaf.size()-4),"_cam"))))
        return pane;
    if(tag("mat_glass_01")||tag("mat_glass_01_no_decal"))return {.16f,0,1.52f,0};
    const bool bare=tag("mat_thin_clean_metal_01")||tag("mat_thick_clean_metal_01")||
        tag("mat_thin_clean_metal_01_no_decal")||tag("mat_metal_no_decal_01")||tag("mat_fence_01");
    if(family("textures/3te_metal")) {
        // Several painted sheets and the shipping containers are labelled clean metal.
        if(has(leaf,"rust"))return rust;
        if(has(leaf,"painted")||prefix(leaf,"shd_container_"))return paint;
        if(bare||m.physical_material_name.empty()) {
            for(const auto& known:finish)if(family(known.start))return known.surface;
            return steel;
        }
    }
    if(tag("mat_thin_painted_metal_01")||tag("mat_thick_painted_metal_01")||tag("mat_painted_metal_01"))
        return paint;
    if(bare)return steel;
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
    // Weapon models carry no label. Their muzzle flashes are not metal.
    if(family("3te_objects/gun_")&&!has(leaf,"_fire"))return {.38f,.9f,1.5f,0};

    // Implicit shaders are texture names. Mixed texture packs can have asphalt,
    // cement and stone in the same directory, so use the filename there.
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
    // Exact names: an unlit variant often differs only by a suffix. The off
    // street fixture even uses exactly the same image as the lit one.
    static constexpr std::string_view lamps[]{
        "textures/3te_light/shd_light_street",
        "textures/3te_light/shd_flouresan_01",
        "textures/3te_light/shd_flouresan_02",
        "textures/3te_light/shd_red_light_01",
        "textures/3te_light/shd_red_light_02",
        "textures/3te_white_room/shd_zemin_floresan",
        "textures/3te_white_room/shd_zemin_floresan_green",
        "3te_objects/obj_capped_light_01_lamp",
        "3te_objects/obj_capped_light_02_lamp",
        "3te_objects/obj_covered_light_glass",
        "3te_objects/obj_covered_light_glass_inn",
        "3te_objects/obj_covered_light_01_glass",
        "3te_objects/obj_covered_light_02_glass",
        "3te_objects/obj_covered_light_light",
        "3te_objects/obj_covered_light_light_blue",
        "3te_objects/obj_covered_light_light_green",
        "3te_objects/obj_covered_light_light_red",
        "3te_objects/obj_alarm_light_01_glass",
        "3te_objects/obj_florescent_glass",
        "3te_objects/obj_light_13_bulb",
        "3te_objects/obj_operation_light_glass_01",
        "3te_objects/obj_street_light_05_cam",
    };
    static constexpr std::string_view displays[]{
        "3te_objects/cmp_monitor_04_glass",
        "3te_objects/cmp_monitor_05_glass",
        "3te_objects/cmp_monitor_06_glass",
        "3te_objects/cmp_monitor_07_glass",
        "3te_objects/cmp_laptop_01_screen",
        "3te_objects/eqp_monitor_flat_screen",
        "3te_objects/obj_tv_56_screen",
        "3te_objects/obj_tv_56_screen_si",
        "3te_objects/obj_tv_56_screen_si_37",
        "3te_objects/obj_security_tv_01_static_interference_1",
        "3te_objects/obj_security_tv_01_static_interference_2",
        "textures/3te_white_room/shd_plasma_2",
    };
    // Every numbered, blinking and animated member of these two is a lit screen.
    static constexpr std::string_view display_families[]{
        "3te_objects/ctrl_panel_screen_",
        "3te_objects/dm_machine_v2_tv_glass_",
    };
    const auto& first=m.passes.front();
    const bool image=first.texture.kind==MaterialTextureKind::image;
    if(image && m.surface_light>0 && std::isfinite(m.surface_light))return std::min(m.surface_light/50.f,16.f);
    // A lamp face can also be a flat colour or a flip-book of images.
    if(!image && first.texture.kind!=MaterialTextureKind::white && !first.animation)return 0;
    const ShaderNameEqual equal;
    const std::string_view name=m.name;
    for(const auto lamp:lamps)if(equal(name,lamp))return 1;
    for(const auto display:displays)if(equal(name,display))return .5f;
    for(const auto start:display_families)if(equal(name.substr(0,start.size()),start))return .5f;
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
