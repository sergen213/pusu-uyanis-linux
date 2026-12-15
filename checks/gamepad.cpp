#include "gamepad.hpp"
#include "game.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <numeric>
#include <stdexcept>

namespace {
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(std::string(message)+" (SDL: "+SDL_GetError()+")");
}

struct VirtualPad {
    int index = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER,
                                         SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
    SDL_Joystick* device = index >= 0 ? SDL_JoystickOpen(index) : nullptr;
    VirtualPad() {
        check(device && SDL_IsGameController(index), "attach virtual gamepad");
    }
    void axis(SDL_GameControllerAxis a, Sint16 value) const {
        check(SDL_JoystickSetVirtualAxis(device, a, value) == 0, "set virtual axis");
    }
    void button(SDL_GameControllerButton b, bool down) const {
        check(SDL_JoystickSetVirtualButton(device, b, down) == 0, "set virtual button");
    }
    void detach() const {
        const auto id = SDL_JoystickInstanceID(device);
        SDL_JoystickClose(device);
        // Other detachments can renumber device indices.
        for (int i = 0; i < SDL_NumJoysticks(); ++i) {
            if (SDL_JoystickGetDeviceInstanceID(i) == id) {
                check(SDL_JoystickDetachVirtual(i) == 0, "detach virtual gamepad");
                return;
            }
        }
        check(false, "virtual gamepad not found");
    }
};

struct RetryEvent {
    SDL_JoystickID source{-1};
    bool accepted{};
};

int pump(pusu::Gamepad& pad, RetryEvent* retry = nullptr) {
    int buttons = 0;
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        pad.event(event);
        if (retry && pusu::Interface::retry_released(event)) {
            check(event.type == SDL_CONTROLLERBUTTONUP, "retry before controller release");
            retry->source = event.cbutton.which;
            retry->accepted |= pad.accepts(event);
        }
        if (event.type == SDL_CONTROLLERBUTTONDOWN && pad.accepts(event)) ++buttons;
    }
    return buttons;
}

void gameplay(const char* root) {
    auto path=(std::filesystem::temp_directory_path()/"pusu-pad-XXXXXX").string();
    check(::mkdtemp(path.data())!=nullptr,"create private gamepad profile");
    struct Cleanup {
        std::string path;
        ~Cleanup(){std::error_code ec;std::filesystem::remove_all(path,ec);}
    } cleanup{path};
    check(!SDL_setenv("XDG_DATA_HOME",path.c_str(),1) && !SDL_setenv("XDG_CONFIG_HOME",path.c_str(),1) &&
          !SDL_setenv("SDL_AUDIODRIVER","dummy",1),"isolate gamepad replay");
    check(!SDL_setenv("SDL_VIDEODRIVER","dummy",1) && !SDL_InitSubSystem(SDL_INIT_VIDEO),"headless video");
    pusu::Gamepad pad;
    check(!pad.connected(),"gameplay test requires isolated virtual devices");
    VirtualPad device;
    pusu::AssetStore assets(root);
    pusu::MaterialLibrary materials(assets);
    pusu::Settings settings;
    pusu::Interface ui(assets,settings,materials);
    pusu::Media media(assets,settings);
    pusu::Game game(assets,materials,settings,ui,media);
    ui.set_action_handler([&](const pusu::MenuAction& action){game.action(action);});
    ui.set_media(media);
    game.boot();
    game.start_chapter("2");
    game.update(0,{});
    constexpr float dt=1.f/30;
    auto step=[&]{
        pump(pad);
        pusu::GameInput input{};
        pad.poll(input);
        media.update(dt);
        game.update(dt,input);
    };
    for(int i=0;i<1200 && !game.controlled_player();++i)step();
    const auto* player=game.controlled_player();
    check(player && pad.connected(),"Harabe player handoff");
    const auto slot=static_cast<std::size_t>(player->weapon);
    auto magazine=[&]{return player->weapons.at(slot).magazine;};
    auto reserve=[&]{return std::accumulate(player->ammunition.begin(),player->ammunition.end(),0);};
    const int loaded=magazine(),spare=reserve();
    const float x=player->position.x;
    check(loaded>0 && spare>0,"Harabe starting inventory");
    // Same input windows as the independent Harabe replay at 30 updates per second.
    for(int i=0;i<275;++i) {
        device.axis(SDL_CONTROLLER_AXIS_LEFTY,i>=36 && i<49?-32768:0);
        device.button(SDL_CONTROLLER_BUTTON_LEFTSHOULDER,i>=33 && i<52);
        device.axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT,i>=118 && i<124?32767:-32768);
        device.button(SDL_CONTROLLER_BUTTON_Y,i>=152 && i<159);
        step();
        player=game.controlled_player();
        check(player!=nullptr,"lost Harabe control");
        if(i==45)check(player->movement_walk && player->position.x!=x,"walking did not move the player");
        if(i==117)check(!player->movement_walk && magazine()==loaded,"unexpected action before trigger");
        if(i==144)check(magazine()==loaded-1 && reserve()==spare,"trigger did not spend one round");
    }
    check(magazine()==loaded && reserve()==spare-1,"reload did not transfer one round");
    std::cout<<"Harabe walk "<<x<<" -> "<<player->position.x<<", magazine "<<loaded<<" -> "<<loaded-1
             <<" -> "<<magazine()<<", reserve "<<spare<<" -> "<<reserve()<<'\n';
    const auto snapshot=std::filesystem::path(path)/"stick.psv";
    game.save(snapshot);
    auto check_look=[&](Sint16 rx,Sint16 ry) {
        device.axis(SDL_CONTROLLER_AXIS_RIGHTX,rx);
        device.axis(SDL_CONTROLLER_AXIS_RIGHTY,ry);
        std::array<pusu::Matrix,3> reference{};
        bool matched=true;
        for(int hz:{30,60,120,144,240,15}) {
            game.load(snapshot);
            game.update(0,{});
            const auto before=game.view().view;
            // Exact binary fractions sum to one second. 15 Hz needs multiple polls per frame.
            for(int i=0;i<hz;++i) {
                const float elapsed=((i+1)*65536/hz-i*65536/hz)/65536.f;
                pump(pad);
                pusu::GameInput look{};
                pad.poll(look);
                media.update(elapsed);
                game.update(elapsed,look);
                if((i+1)%(hz/3)==0) {
                    auto& expected=reference[(i+1)/(hz/3)-1];
                    if(hz==30)expected=game.view().view;
                    matched &= expected==game.view().view;
                }
            }
            const auto view=game.view().view;
            check(view!=before && game.controlled_player(),"right stick did not move the Harabe camera");
            std::cout<<"Harabe stick "<<hz<<" Hz tick "<<game.frame().tick_milliseconds
                     <<" view "<<view[0]<<" "<<view[4]<<" "<<view[8]<<" z "<<view[14]<<std::endl;
        }
        check(matched,"right stick camera changed with presentation rate");
    };
    check_look(20480,-12288);
    check_look(32767,0);
    check_look(32767,-32768);
    ui.set_action_handler({});
    device.detach();
}
} // namespace

int main(int argc,char** argv) try {
    check(argc<=2,"usage: check_gamepad [ORIGINAL_ASSET_ROOT]");
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, "0x0000/0x0000");
    check(SDL_Init(SDL_INIT_EVENTS) == 0, "initialize events");
    {
        pusu::Gamepad pad;
        check(!pad.connected(), "test requires isolated virtual devices");
        VirtualPad first;
        pump(pad);
        check(pad.connected(), "hotplug");
        first.axis(SDL_CONTROLLER_AXIS_LEFTX, 12000);
        first.axis(SDL_CONTROLLER_AXIS_LEFTY, -12000);
        first.axis(SDL_CONTROLLER_AXIS_RIGHTX, -8192);
        first.axis(SDL_CONTROLLER_AXIS_RIGHTY, 8192);
        pump(pad);
        pusu::GameInput input{};
        const auto poll_for = [&](double seconds) {
            pad.poll(input);
            input.apply_stick(seconds);
        };
        input.mouse_x = 3;
        input.left_down = input.use = true;
        poll_for(.1);
        check(!input.right_down && !input.forward_down && input.mouse_x == 3 && input.mouse_y == 0,
              "deadzone drift");
        check(input.left_down && input.use, "keyboard state lost");

        first.axis(SDL_CONTROLLER_AXIS_LEFTX, 32767);
        first.axis(SDL_CONTROLLER_AXIS_LEFTY, -32768);
        first.axis(SDL_CONTROLLER_AXIS_RIGHTX, 32767);
        first.axis(SDL_CONTROLLER_AXIS_RIGHTY, -32768);
        first.button(SDL_CONTROLLER_BUTTON_A, true);
        first.button(SDL_CONTROLLER_BUTTON_B, true);
        first.button(SDL_CONTROLLER_BUTTON_X, true);
        check(pump(pad) == 3, "active controller button events");
        input = {};
        input.mouse_x = 2;
        poll_for(.05);
        poll_for(.05);
        check(input.forward_down && input.right_down && !input.left_down && !input.backward_down,
              "diagonal stick movement");
        check(input.jump && input.crouch && input.use && !input.pause && !input.fire, "action buttons");
        check(input.mouse_x == 62 && input.mouse_y == -60, "additive relative camera motion");
        input = {};
        poll_for(.1);
        check(input.mouse_x == 60 && input.mouse_y == -60, "camera time scaling");

        first.axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
        first.axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 32767);
        first.button(SDL_CONTROLLER_BUTTON_Y,true);
        first.button(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,true);
        first.button(SDL_CONTROLLER_BUTTON_LEFTSHOULDER,true);
        pump(pad);
        input = {};
        poll_for(.01);
        check(input.aim && input.fire && input.reload && input.change_weapon && input.walk,
              "mapped gameplay actions");
        first.axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, -32768);
        first.axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, -32768);
        first.button(SDL_CONTROLLER_BUTTON_Y,false);
        first.button(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,false);
        first.button(SDL_CONTROLLER_BUTTON_LEFTSHOULDER,false);
        pump(pad);
        input = {};
        poll_for(.01);
        check(!input.aim && !input.fire && !input.reload && !input.change_weapon && !input.walk,
              "gameplay action release");
        input.aim = input.fire = input.reload = input.change_weapon = input.walk = true;
        poll_for(.01);
        check(input.aim && input.fire && input.reload && input.change_weapon && input.walk,
              "keyboard and mouse actions lost");

        VirtualPad second;
        pump(pad);
        // SDL emits mapped button events only for open controllers.
        auto* other = SDL_GameControllerOpen(second.index);
        check(other != nullptr, "open secondary virtual controller");
        second.button(SDL_CONTROLLER_BUTTON_DPAD_DOWN, true);
        second.button(SDL_CONTROLLER_BUTTON_DPAD_LEFT, true);
        check(pump(pad) == 0, "secondary controller leaked button events");
        RetryEvent retry;
        second.button(SDL_CONTROLLER_BUTTON_BACK,true);
        pump(pad,&retry);
        second.button(SDL_CONTROLLER_BUTTON_BACK,false);
        pump(pad,&retry);
        check(retry.source==SDL_JoystickInstanceID(second.device),"secondary Back release never arrived");
        check(!retry.accepted,"secondary controller requested retry");
        retry = {};
        first.button(SDL_CONTROLLER_BUTTON_BACK,true);
        pump(pad,&retry);
        check(retry.source==-1 && !retry.accepted,"checkpoint retry on button down");
        first.button(SDL_CONTROLLER_BUTTON_BACK,false);
        pump(pad,&retry);
        check(retry.source==SDL_JoystickInstanceID(first.device) && retry.accepted,
              "missing checkpoint retry on Back release");
        SDL_GameControllerClose(other);
        first.detach();
        pump(pad);
        input = {};
        poll_for(.1);
        check(pad.connected() && input.backward_down && input.left_down, "D-pad after controller switch");
        check(!input.jump && !input.crouch && !input.use && input.mouse_x == 0 && input.mouse_y == 0,
              "stale state from previous controller");
        second.detach();
        pump(pad);
        input = {};
        poll_for(.1);
        check(!pad.connected() && !input.backward_down && !input.left_down, "device removal");
    }
    check(!SDL_WasInit(SDL_INIT_GAMECONTROLLER) && SDL_WasInit(SDL_INIT_EVENTS), "SDL subsystem ownership");
    check(SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0, "external controller initialization");
    VirtualPad startup;
    {
        pusu::Gamepad pad;
        check(pad.connected(), "controller present before construction");
        startup.button(SDL_CONTROLLER_BUTTON_X, true);
        startup.axis(SDL_CONTROLLER_AXIS_RIGHTX, -20480);
        pump(pad);
        pusu::GameInput input{};
        pad.poll(input);
        input.apply_stick(.1);
        check(input.use && !input.jump && !input.crouch && input.mouse_x == -30,
              "use button and half-scale stick motion");
        startup.button(SDL_CONTROLLER_BUTTON_X, false);
        pump(pad);
        input = {};
        pad.poll(input);
        input.apply_stick(0);
        check(!input.use && input.mouse_x == 0, "button release and zero elapsed time");
    }
    check(SDL_WasInit(SDL_INIT_GAMECONTROLLER), "external controller owner lost subsystem");
    startup.detach();
    SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
    if(argc==2)gameplay(argv[1]);
    SDL_Quit();
} catch(const std::exception& error) {
    std::cerr<<error.what()<<'\n';
    SDL_Quit();
    return EXIT_FAILURE;
}
