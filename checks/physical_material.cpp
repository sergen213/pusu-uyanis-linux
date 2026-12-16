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
