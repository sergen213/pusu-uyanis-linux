#undef NDEBUG
#include "physical_material.hpp"

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>

int main() {
    using pusu::physical_material;
    assert(unsetenv("PUSU_MATERIALS")==0);
    pusu::Material m;
    auto& paint=m.passes.emplace_back();
    paint.texture.kind=pusu::MaterialTextureKind::image;
    paint.source_mode=pusu::MaterialSourceMode::image;
    m.physical_material_name="mat_thin_clean_metal_01";
    m.name="textures/3te_metal/shd_thin_clean_metal_02";
    const auto bare=physical_material(m);
    m.name="textures/3te_metal_rusty/shd_rusty_metal_01";
    const auto rust=physical_material(m);
    assert(bare[1]>.8f && rust[1]<.2f && rust[0]>bare[0]);
    m.name="textures/3te_metal/shd_thin_painted_metal_01";
    m.physical_material_name="MAT_THIN_PAINTED_METAL_01";
    const auto coated=physical_material(m);
    assert(coated[1]==0 && coated[0]>bare[0] && coated[0]<rust[0]);
    m.reflection=1;
    assert(physical_material(m)==coated);

    m.physical_material_name="mat_water_01";
    m.name="textures/3te_floor_flat/shd_moss_floor_01";
    const auto moss=physical_material(m);
    m.name="textures/3te_liquid/shd_dirty_water_01";
    m.physical_material_name.clear();
    const auto water=physical_material(m);
    assert(water[2]>1.32f && water[2]<1.34f && moss[0]>water[0]);
    m.name="textures/3te_glass/shd_glass_02";
    m.physical_material_name="mat_glass_01";
    paint.texture.image="textures/3te_metal_rusty/rusty_metal_02.tga";
    const auto glass=physical_material(m);
    assert(glass[2]>water[2] && glass[0]<rust[0] && glass[1]==0);

    // Real retail shader names with the labels their scripts carry.
    const auto surface=[&](const char* name,const char* label) {
        m.name=name;
        m.physical_material_name=label;
        return physical_material(m);
    };
    const auto within=[](float value,float low,float high) { return value>=low && value<=high; };
    const float matte=.74f;
    const auto pane=surface("textures/3te_window/shd_window_28","mat_glass_01_no_decal");
    assert(within(pane[0],.08f,.16f) && pane[1]==0 && pane[2]==1.52f && pane[3]==0);
    assert(surface("textures/3te_window/shd_jalousie_02","mat_plastic_01")[0]>pane[0]);
    const auto windscreen=surface("3te_objects/fargo_cam","mat_thin_painted_metal_01");
    assert(within(windscreen[0],.08f,.16f) && windscreen[2]==1.52f);
    assert(surface("3te_objects/obj_security_cam_01","mat_electronic_01")[0]>=matte);

    const auto tiles=surface("textures/3te_floor_tiled/shd_tiled_floor_01","mat_faience_wall_01");
    assert(within(tiles[0],.18f,.35f) && tiles[1]==0);
    assert(within(surface("textures/3te_wall_faience/shd_faience_wall_02","mat_faience_wall_01")[0],.18f,.35f));
    assert(surface("textures/3te_floor_tiled/shd_pavement_03","mat_asphalt_01")[0]>=matte);
    assert(surface("textures/3te_floor_tiled/shd_tiled_carpet_01","mat_carpet_01")[0]>=matte);

    const auto wet=surface("textures/3te_ground/shd_wet_ground_02","mat_wet_ground_01");
    assert(within(wet[0],.1f,.25f) && wet[1]==0 && wet[2]>1.32f && wet[2]<1.34f);
    assert(within(surface("textures/3te_detail/shd_wet_01","mat_concrete_wall_01")[0],.1f,.25f));
    assert(surface("textures/3te_ground/shd_grass_01","mat_wet_ground_01")[0]>=matte);
    assert(surface("textures/3te_ground/shd_ground_01","mat_dry_ground_01")[0]>=matte);
    assert(surface("textures/3te_ground/shd_cave_wall_01","mat_stone_01")[0]<.6f);
    assert(surface("textures/3te_ground/shd_cave_stone_02","mat_stone_01")[0]>=matte);

    const auto is_bare=[&](const std::array<float,4>& s) { return within(s[0],.25f,.4f) && s[1]>=.9f; };
    assert(is_bare(bare));
    assert(is_bare(surface("textures/3te_metal_pipe/shd_metal_pipe_07","mat_thin_clean_metal_01")));
    assert(is_bare(surface("textures/3te_metal_riveted/shd_riveted_metal_14","mat_thin_clean_metal_01")));
    assert(is_bare(surface("textures/3te_metal_fence/shd_fence_01","mat_fence_01")));
    assert(is_bare(surface("textures/3te_metal_grippy/metal_grippy_04","")));
    assert(is_bare(surface("3te_objects/gun_rifle_m4_dropped","")));
    assert(surface("3te_objects/gun_rifle_m4_fire_01","")[1]==0);

    const auto is_painted=[&](const std::array<float,4>& s) { return within(s[0],.35f,.5f) && s[1]==0; };
    assert(is_painted(coated));
    assert(is_painted(surface("textures/3te_metal/shd_thick_painted_metal_01","mat_thick_clean_metal_01")));
    assert(is_painted(surface("textures/3te_metal/shd_thin_painted_deformed_metal_01","mat_asphalt_01")));
    assert(is_painted(surface("textures/3te_metal_folding/shd_container_side_01","mat_thin_clean_metal_01")));
    assert(is_painted(surface("textures/3te_door/shd_metal_door_04_n","mat_thin_painted_metal_01")));

    assert(rust[0]>=matte);
    assert(surface("textures/3te_metal_rusty/shd_rusty_metal_05","mat_thin_clean_metal_01")==rust);
    assert(surface("textures/3te_metal_rusty/rusty_metal_02_r","")==rust);
    assert(surface("textures/3te_metal_grippy/rusty_grippy_metal_01","mat_thin_clean_metal_01")==rust);

    assert(surface("textures/3te_wall_flat/shd_wall_01","mat_concrete_wall_01")[0]>=matte);
    assert(surface("textures/3te_floor_flat/shd_concrete_floor_01","mat_concrete_01")[0]>=matte);
    assert(surface("textures/3te_floor_flat/shd_asphalt_01","mat_asphalt_01")[0]>=matte);
    assert(surface("textures/3te_wall_brick/shd_brick_wall_01","mat_brick_wall_clean_01")[0]>=matte);
    assert(surface("textures/3te_wall_flat/shd_wall_11","mat_brick_wall_covered_01")[0]>=matte);
    assert(surface("textures/3te_fabric/shd_fabric_01","mat_fabric_01")[0]>=matte);
    assert(surface("textures/3te_plant/shd_plant_10","")[0]>=matte);
    const auto unknown=surface("textures/3te_objects/demir","");
    assert(unknown[0]>=matte && unknown[1]==0);

    m={};
    m.name="textures/3te_light/shd_area_light_01";
    m.surface_light=500;
    assert(physical_material(m)[3]==0);
    m.passes.emplace_back().texture.kind=pusu::MaterialTextureKind::image;
    m.surface_light=0;
    m.name="textures/3te_light/shd_light_street_off";
    assert(physical_material(m)[3]==0);
    m.name="textures/3te_light/shd_light_street";
    assert(physical_material(m)[3]>0);
    m.name="textures/3te_light/shd_light_window_01";
    m.surface_light=50;
    const auto window=physical_material(m);
    assert(window[3]>0);
    m.sky=pusu::MaterialSky::normal;
    assert(physical_material(m)[3]==0);
    m.sky=pusu::MaterialSky::none;

    // Self-lit faces that the level compiler never lit.
    pusu::Material lamp;
    lamp.physical_material_name="mat_electronic_01";
    auto& face=lamp.passes.emplace_back();
    face.texture.kind=pusu::MaterialTextureKind::white;
    lamp.name="textures/3te_light/shd_red_light_02";
    const float lit=physical_material(lamp)[3];
    assert(lit>0 && lit<=window[3]);
    face.texture.kind=pusu::MaterialTextureKind::image;
    lamp.name="3te_objects/obj_covered_light_light_green";
    assert(physical_material(lamp)[3]==lit);
    lamp.name="3te_objects/obj_covered_light_light_green_no_light";
    assert(physical_material(lamp)[3]==0);
    lamp.name="3te_objects/ctrl_panel_screen_5_blink";
    const float screen=physical_material(lamp)[3];
    assert(screen>0 && screen<lit);
    lamp.name="3te_objects/obj_tv_56_screen_off";
    assert(physical_material(lamp)[3]==0);
    face.texture={};
    lamp.name="textures/3te_white_room/shd_plasma_2";
    assert(physical_material(lamp)[3]==0);
    face.animation.emplace();
    assert(physical_material(lamp)[3]==screen);
    face.animation.reset();
    face.texture.kind=pusu::MaterialTextureKind::cube_capture;
    lamp.name="3te_objects/ctrl_panel_screen_1";
    assert(physical_material(lamp)[3]==0);

    namespace fs=std::filesystem;
    const auto tmp=fs::temp_directory_path()/("pusu-material-"+
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(fs::create_directory(tmp));
    const auto file=tmp/"surfaces.txt";
    assert(setenv("PUSU_MATERIALS",file.c_str(),1)==0);
    assert(physical_material(m)==window);
    std::ofstream(file)<<m.name<<" 0.7 0.8 1.3 4\n"
        "TEXTURES/3TE_LIGHT/SHD_LIGHT_WINDOW_01 0.2 0 1.52 0 # dimmed\r\n"
        "textures\\3te_light\\shd_light_window_01 0.8 1 2 8\n"
        <<m.name<<" 0.1 2 1.2 1\n"<<m.name<<" 0.4 nan 1.3 7\n"
        <<m.name<<" 0.3 0.2 1.3 3junk\n"<<m.name<<" 0.6 0 1.5\n";
    assert((physical_material(m)==std::array<float,4>{.2f,0,1.52f,0}));
    std::ofstream(file)<<m.name<<" 0.1 0.1 1.2 -1\n";
    assert(physical_material(m)==window);
    assert(unsetenv("PUSU_MATERIALS")==0);
    fs::remove_all(tmp);
}
