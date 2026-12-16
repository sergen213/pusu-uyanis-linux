#include "renderer_vulkan_private.hpp"
#include "physical_lights.hpp"

#include <cassert>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace {
float luminance(const pusu::vk_detail::GpuAreaLight& light) {
    const auto decode=[](float c){return c<=0.04045f?c/12.92f:std::pow((c+0.055f)/1.055f,2.4f);};
    const auto& c=light.color;
    return (0.2126f*decode(c[0])+0.7152f*decode(c[1])+0.0722f*decode(c[2]))*c[3];
}
}

int main() {
    using namespace pusu;
    namespace fs=std::filesystem;
    auto dir=(fs::temp_directory_path()/"pusu-lights-XXXXXX").string();
    if(!::mkdtemp(dir.data()))return 1;
    const auto path=fs::path(dir)/"lamps.txt";
    {
        std::ofstream out(path);
        out<<"# Synthetic control scene\n"
              "* point 1 2 3 6500 100 move 4 0 -1 1 pulse 1 0.5 # one second\n"
              "trigger:hall spot 1 2 3 2700 25 0 0 -2 30 60\n"
              "shader:window rect 1 2 3 9000 8 2 0 0 0 3 0\n"
              "trigger:yard point 10 20 30 6500 1\n"
              "* spot 0 0 0 6500 1 0 0 0 20 30\n"
              "* spot 0 0 0 6500 1 1 0 0 30 20\n"
              "* rect 0 0 0 6500 1 1 0 0 -1 0 0\n"
              "* point 0 0 0 6500 1 pulse 2 1.5\n"
              "* point 0 0 0 6500 1 trailing\n"
              "* point 0 0 0 6500 -1\n"
              "* point 0 0 0 0 1\n";
    }
    if(::setenv("PUSU_LIGHTS",path.c_str(),1))return 1;
    Level level;
    level.triggers.emplace_back().name="hall";
    level.shaders.emplace_back().name="window";
    RenderScene scene;
    scene.level=&level;
    vk_detail::AreaLights lights{};
    lights[0].center_area={-1,0,0,12}; // A pre-existing retail panel takes precedence.
    append_physical_lights(lights,scene);
    fs::remove(path);
    fs::remove(dir);
    assert(lights[0].center_area[0]==-1&&lights[0].center_area[3]==12);
    const auto& point=lights[1];
    assert(point.normal[3]==1&&point.center_area[3]==1&&point.center_area[0]==1);
    assert(std::abs(luminance(point)-100)<0.001f&&point.color[0]==point.color[2]);
    const auto& spot=lights[2];
    assert(spot.normal[3]==2&&spot.normal[2]==-1&&spot.color[0]>spot.color[2]);
    assert(std::abs(luminance(spot)-25)<0.001f);
    assert(std::abs(spot.axis_u[3]-0.8660254f)<0.00001f&&std::abs(spot.axis_v[3]-0.5f)<0.00001f);
    const auto& panel=lights[3];
    assert(panel.normal[3]==0&&panel.normal[2]==1&&panel.center_area[3]==24);
    assert(panel.axis_u[0]==2&&panel.axis_v[1]==3&&panel.color[2]>panel.color[0]);
    assert(std::abs(luminance(panel)-8)<0.001f&&lights[4].center_area[3]==0);

    // Reuse the same level object for a different generation after removing the file.
    level.triggers.front().name="yard";
    level.shaders.clear();
    ++scene.generation;
    scene.time_seconds=0.25;
    lights={};
    append_physical_lights(lights,scene);
    assert(lights[0].center_area[0]==5&&lights[0].center_area[2]==2);
    assert(std::abs(luminance(lights[0])-150)<0.001f);
    assert(lights[1].center_area[0]==10&&lights[2].center_area[3]==0);
    scene.time_seconds=0.75;
    for(auto& light:lights)light.center_area={-1,0,0,2};
    lights.back()={};
    append_physical_lights(lights,scene);
    assert(lights.front().center_area[0]==-1&&lights.back().center_area[0]==-3);
    assert(std::abs(luminance(lights.back())-50)<0.001f);
}
