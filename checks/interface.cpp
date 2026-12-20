#undef NDEBUG
#include "interface.hpp"
#include "resources.hpp"
#include "renderer_shared.hpp"
#include "media.hpp"
#include "game.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <sstream>
#include <set>
#include <string>
#include <vector>
#include <tuple>

namespace pusu {
void game_layer_check(Game& game,const std::filesystem::path& transition) {
    GameInput input{};
    input.fire=true;
    const auto step=[&](float dt,GameInput value={}) {
        game.media_.update(dt);
        game.update(dt,value);
    };
    bool matched=true;
    game.start_chapter("2");
    for(int i=0;i<118;++i)step(1.f/30);
    const auto check_flash=[&](int phase) {
        assert(game.controlled_player() && game.controlled_player()->weapon_phase==phase);
        const auto draws=game.frame().objects;
        int layers=0;
        for(const auto& child:game.entity(game.player_).model.linked) {
            if(!child.visible || !child.renderable)continue;
            for(const auto& part:child.parts) {
                const auto draw=std::ranges::find(draws,part.lighting_id,&RenderObject::lighting_id);
                assert(draw!=draws.end() && draw->mesh);
                const int layer=part.mesh_name.ends_with("_fire_01")?1:part.mesh_name.ends_with("_fire_02")?2:0;
                assert(draw->visible==(!layer || layer==phase));
                if(layer)++layers;
            }
        }
        assert(layers==2);
    };
    check_flash(0);
    step(1.f/30,input);
    check_flash(2);
    step(1.f/30);
    check_flash(1);
    for(int i=0;i<2;++i)step(1.f/30);
    check_flash(0);
    game.runtime_.invoke("ekrani_salla");
    assert(game.controlled_player() && game.controlled_player()->shoot_flag);
    game.save(transition);
    std::string clip;
    std::uint32_t start{},tick{};
    for(int hz:{30,60,120,144,240,15}) {
        game.load(transition);
        for(int i=0;i<hz*16/30;++i)step(1.f/hz);
        if(hz*16%30)step((hz*16%30)/(30.f*hz));
        const auto layer=game.controlled_animation(5);
        std::cout<<"Harabe layer "<<hz<<" Hz "<<layer.clip<<" start "<<layer.start_tick<<" tick "<<game.game_tick_<<std::endl;
        if(hz==30) {clip=layer.clip;start=layer.start_tick;tick=game.game_tick_;}
        matched &= game.game_tick_==tick && !clip.empty() &&
                   layer.clip==clip && layer.start_tick==start;
        for(int i=0;i<hz;++i)step(1.f/hz);
        assert(game.controlled_player() && !game.controlled_player()->shoot_flag);
    }
    assert(matched && "dependent animation changed with draw schedule");

    // Older idle checkpoints serialized both flash meshes as visible.
    for(auto& child:game.entity(game.player_).model.linked)
        for(auto& part:child.parts)if(part.mesh_name.find("_fire_0")!=std::string::npos)part.visible=true;
    const auto legacy=transition.parent_path()/"legacy_idle.psv";
    game.save(legacy);
    game.load(legacy);
    check_flash(0);
}

void game_projection_check(Game& game,const std::filesystem::path& snapshot) {
    game.load(snapshot);
    const auto step=[&](float dt,GameInput input={}) {
        game.media_.update(dt);
        game.update(dt,input);
    };
    const auto reversals=snapshot.parent_path()/"reversals.psv";
    for(int i=0;i<30;++i)step(1.f/30);
    assert(game.controlled_player());
    game.save(reversals);

    // Interrupt crouch and locomotion fades before they reach full weight.
    for(bool strafe:{false,true}) {
        std::vector<std::vector<Matrix>> poses;
        std::vector<Matrix> views;
        bool obstructed=false;
        for(int hz:{30,60,120,144,240,15}) {
            game.load(reversals);
            step(0);
            for(int i=30;i<180;i+=2) {
                GameInput move{};
                if(strafe) {
                    move.forward_down=i%10<6;
                    move.backward_down=!move.forward_down;
                    move.left_down=i%14<4;
                    move.right_down=i%14>=10;
                    move.walk=i%8<4;
                    move.crouch=i%20<6;
                } else {
                    move.forward_down=i%8<4;
                    move.walk=i%12<6;
                    move.crouch=i%16<8;
                }
                const int frames=(i+2)*hz/30-i*hz/30;
                const int span=(i+2)*65536/30-i*65536/30;
                for(int j=0;j<frames;++j)step(((j+1)*span/frames-j*span/frames)/65536.f,move);
                const auto pose=game.controlled_pose();
                assert(!pose.empty());
                const auto& camera=game.controlled_player()->player_camera;
                if(hz==30) {
                    poses.emplace_back(pose.begin(),pose.end());
                    views.push_back(game.view().view);
                    obstructed |= camera.distance<camera.desired_distance;
                }
                assert(game.view().view==views.at((i-30)/2));
                assert(std::ranges::equal(pose,poses.at((i-30)/2)));
            }
            std::cout<<(strafe?"Harabe strafe ":"Harabe reversals ")<<hz<<" Hz matched "<<poses.size()<<" poses and views"<<std::endl;
        }
        assert(poses.front()!=poses.back());
        if(strafe)assert(obstructed);
    }
    game.load(snapshot);
    step(0);
    for(int i=0;i<118;++i)step(1.f/30);
    GameInput input{};
    input.fire=true;
    step(1.f/30,input);
    const auto flash=snapshot.parent_path()/"projection.psv";
    const auto geometry=[&] {
        assert(game.controlled_player() && game.controlled_player()->weapon_phase);
        const auto& projection=game.entity(game.player_).projection_geometry;
        std::vector<float> coords;
        for(std::size_t i=0;i<projection.active_batches;++i) {
            const auto& mesh=projection.batches[i].mesh;
            for(auto p:mesh.positions)coords.insert(coords.end(),{p.x,p.y,p.z});
            for(auto uv:mesh.texcoords)coords.insert(coords.end(),{uv.x,uv.y});
        }
        assert(!coords.empty());
        return coords;
    };
    const auto projected=geometry();
    const auto seed=game.actors_.random_state();
    game.save(flash);
    step(0);
    bool matched=game.actors_.random_state()==seed && projected==geometry();
    std::cout<<"Harabe projection seed "<<seed<<" after idle "<<game.actors_.random_state()
             <<" same geometry "<<(projected==geometry())<<std::endl;
    step(1.f/30);
    assert(projected!=geometry()); // Real movement polls still animate the projection.
    std::uint32_t baseline{};
    Matrix camera{};
    for(int hz:{30,60,120,144,240,15}) {
        game.load(flash);
        matched &= game.actors_.random_state()==seed && projected==geometry();
        for(int i=0;i<hz;++i) {
            if(i==hz/3)game.runtime_.invoke("ekrani_salla");
            step(((i+1)*65536/hz-i*65536/hz)/65536.f);
        }
        assert(game.controlled_player() && !game.controlled_player()->weapon_phase);
        const auto current=game.actors_.random_state();
        std::cout<<"Harabe projection "<<hz<<" Hz random "<<current<<std::endl;
        if(hz==30) {baseline=current;camera=game.view().view;}
        matched &= current==baseline && camera==game.view().view;
    }
    assert(matched && "actor projection changed with draw schedule or reload");
}

void game_death_check(Game& game,const std::filesystem::path& snapshot) {
    std::array<Matrix,3> reference{};
    bool matched=true;
    for(int hz:{30,60,120,144,240,15,3}) {
        game.load(snapshot);
        game.update(0,{});
        const auto start=game.game_tick_;
        game.actors_.hurt(game.player_,100000);
        const auto& state=game.actors_.player()->player_camera;
        assert(state.death_captured && start>=34);
        auto expected=state.death_orientation;
        unsigned rolls=0;
        for(int i=0;i<hz;++i) {
            const float dt=((i+1)*65536/hz-i*65536/hz)/65536.f;
            game.media_.update(dt);
            game.update(dt,{});
            const auto elapsed=game.game_tick_-start;
            // The original strict > 1000/30 gate opens after 34 integer ms.
            while(rolls<=elapsed/34) {
                rotate_world(expected,{0,.3f,0});
                ++rolls;
            }
            for(int column:{0,4,8})for(int row=0;row<3;++row)
                matched &= expected[column+row]==state.death_orientation[column+row];
            matched &= state.death_roll_time==start+34*(rolls-1);
            if((i+1)%(hz/3)!=0)continue;
            auto& view=reference[(i+1)/(hz/3)-1];
            if(hz==30)view=game.view().view;
            matched &= view==game.view().view;
        }
        std::cout<<"Harabe death "<<hz<<" Hz last "<<state.death_roll_time-start
                 <<" basis "<<state.death_orientation[0]<<" expected "<<expected[0]
                 <<" view "<<game.view().view[14]<<std::endl;
    }
    assert(matched && "death camera depends on presentation rate");
}

void game_shake_check(Game& game,const std::filesystem::path& snapshot) {
    struct Sample {
        Matrix body,view;
        std::uint32_t random;
        std::uint64_t explosion_serial;
        bool active;
        bool operator==(const Sample&) const = default;
    };
    std::array<Sample,3> baseline{};
    bool matched=true;
    for(int hz:{30,60,120,144,240,15}) {
        game.load(snapshot);
        game.update(0,{});
        game.runtime_.invoke("ekrani_salla");
        const auto sample=[&] {
            const auto* player=game.controlled_player();
            assert(player);
            const auto timer=std::ranges::find(game.events_,"explosion",&Game::TimedEvent::name);
            assert(timer!=game.events_.end());
            return Sample{player->orientation,game.view().view,game.actors_.random_state(),
                          timer->serial,player->shake_active};
        };
        const auto start=sample();
        assert(start.active && game.controlled_player()->shake_duration==.5f);
        game.update(0,{});
        const bool idle=sample()==start;
        matched &= idle;
        auto serial=start.explosion_serial;
        for(int i=0;i<hz;++i) {
            const float dt=((i+1)*65536/hz-i*65536/hz)/65536.f;
            game.media_.update(dt);
            game.update(dt,{});
            if((i+1)%(hz/3)!=0)continue;
            const int index=(i+1)/(hz/3)-1;
            const auto current=sample();
            assert(current.active==(index==0) && current.body!=start.body);
            assert(current.explosion_serial>serial);
            serial=current.explosion_serial;
            if(hz==30)baseline[index]=current;
            matched &= current==baseline[index];
        }
        std::cout<<"Harabe shake "<<hz<<" Hz idle stable "<<idle<<" random "<<sample().random
                 <<" basis "<<sample().body[0]<<std::endl;
    }
    assert(matched && "camera shake depends on presentation rate");
}

void game_ragdoll_check(Game& game,const std::filesystem::path& temporary) {
    // Imported level, imported enemy models and their own dying clips.
    using State=Game::Entity::Ragdoll::State;
    const auto bytes=[](const std::filesystem::path& path) {
        std::ifstream stream(path,std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream),{});
    };
    const auto advance=[&] {
        game.media_.update(1.f/60);
        game.update(1.f/60,{});
    };
    const bool configured=game.settings_.ragdolls;
    struct Restore {Settings& settings;bool value;~Restore(){settings.ragdolls=value;}} restore{game.settings_,configured};
    unsigned checked=0;
    for(const char* chapter:{"2","4","9"}) {
        game.settings_.ragdolls=true;
        game.start_chapter(chapter);
        game.update(0,{});
        for(int i=0;i<180*60 && !game.controlled_player();++i)advance();
        if(!game.controlled_player())continue;
        std::vector<std::uint32_t> bots;
        for(const auto& e:game.entities_) {
            const auto* actor=e.alive && e.kind==1 ? game.actors_.find(e.handle) : nullptr;
            if(actor && actor->alive && actor->combat_state==0 && bots.size()<3)bots.push_back(e.handle);
        }
        if(bots.empty())continue;
        const auto snapshot=temporary/"ragdoll-before.psv";
        game.save(snapshot);
        // The same deaths with and without ragdolls: game state must not differ by one byte.
        // Everything game logic owns: clock, random stream, every entity, model, animated bone and actor.
        // (Whole save files also carry live audio positions, which differ between any two runs.)
        const auto state=[&] {
            std::string out;
            const auto put=[&](const auto& value){out.append(reinterpret_cast<const char*>(&value),sizeof value);};
            put(game.game_tick_);put(game.actors_.random_state());put(game.events_.size());put(game.camera_.view);
            for(const auto& e:game.entities_) {
                put(e.alive);put(e.visible);put(e.position);put(e.orientation);
                const auto model=[&](auto&& self,const Game::Entity::Model& m)->void {
                    put(m.world);put(m.visible);put(m.frustum_cull);put(m.bounds);
                    for(const auto& part:m.parts) {
                        put(part.visible);put(part.trace_mask);
                        for(const auto& bone:part.pose)put(bone);
                    }
                    for(const auto& child:m.linked)self(self,child);
                };
                model(model,e.model);
                if(const auto* actor=game.actors_.find(e.handle)) {
                    put(actor->position);put(actor->orientation);put(actor->combat_state);put(actor->health);
                }
            }
            return out;
        };
        std::string final_state;
        const auto play=[&](bool ragdolls,const std::filesystem::path& result,unsigned limit) {
            game.settings_.ragdolls=ragdolls;
            game.load(snapshot);
            game.update(0,{});
            assert(static_cast<bool>(game.ragdolls_)==ragdolls);
            for(const auto bot:bots)game.actors_.hurt(bot,100000,game.player_);
            unsigned frames=0;
            const auto settled=[&] {
                for(const auto bot:bots)if(game.actors_.find(bot)->combat_state!=5)return false;
                return !ragdolls || game.ragdolls_->stats().awake==0;
            };
            for(;frames<limit && (limit!=25*60 || !settled());++frames)advance();
            assert(settled() && "enemy corpses come to rest");
            for(int i=0;i<30;++i)advance();
            game.save(result);
            final_state=state();
            return frames;
        };
        const auto off=temporary/"ragdoll-off.psv",on=temporary/"ragdoll-on.psv",again=temporary/"ragdoll-again.psv";
        const auto differing=[&](const std::filesystem::path& a,const std::filesystem::path& b) {
            const auto x=bytes(a),y=bytes(b);
            std::size_t count=x.size()==y.size()?0:1,first=0;
            for(std::size_t i=0;i<std::min(x.size(),y.size());++i)if(x[i]!=y[i] && !count++)first=i;
            if(count)std::cout<<"  saves differ in "<<count<<" bytes from offset "<<first<<" of "<<x.size()<<"/"<<y.size()<<std::endl;
            return count;
        };
        const auto frames=play(true,again,25*60);
        play(false,off,frames);
        const auto without=final_state;
        for(const auto bot:bots)assert(game.entity(bot).ragdoll.state==State::none);
        play(true,on,frames);
        assert(final_state==without && "ragdolls changed game state");
        std::cout<<"Ragdoll "<<game.level_name_<<" bots "<<bots.size()<<" at rest after "<<frames
                 <<" frames; game state identical with ragdolls off ("<<without.size()<<" bytes compared)"<<std::endl;
        differing(on,again); // Informational: audio positions differ between any two runs.
        differing(on,off);
        const auto stats=game.ragdolls_->stats();
        assert(stats.corpses==bots.size() && stats.awake==0 && stats.level_hulls>100);
        const auto scene=game.frame();
        std::vector<std::vector<Matrix>> rest;
        for(const auto bot:bots) {
            const auto& e=game.entity(bot);
            const auto& ragdoll=e.ragdoll;
            assert(ragdoll.state==State::active && "enemy corpse became a ragdoll");
            const auto& part=e.model.parts.at(ragdoll.part);
            const auto* actor=game.actors_.find(bot);
            // Game logic keeps the animated pose and the actor where the original leaves them.
            assert(part.pose.size()==ragdoll.pose.size() && part.pose.data()!=ragdoll.pose.data());
            const auto draw=std::ranges::find_if(scene.objects,[&](const RenderObject& object){
                return object.bones.data()==ragdoll.pose.data();
            });
            assert(draw!=scene.objects.end() && draw->transform==ragdoll.world && "renderers receive the ragdoll bones");
            assert(std::ranges::none_of(scene.objects,[&](const RenderObject& object){return object.bones.data()==part.pose.data();}));
            const auto pelvis=std::ranges::find(part.mesh->bones,"Bip01 Pelvis",&Bone::name)-part.mesh->bones.begin();
            // Height of every joint above the solid surface straight below it, for the
            // ragdoll and for the original frozen pose. Negative is inside the floor.
            Vec3 hip{};
            float sunk=1e9f,frozen_sunk=1e9f;
            std::string_view deepest;
            const auto clearance=[&](const Matrix& world) {
                const Vec3 joint{world[12],world[13],world[14]};
                const auto below=game.collision_->trace_ray(joint+Vec3{0,0,14},{0,0,-1},600,{},0x200);
                return below.hit ? below.distance-14 : 600.f;
            };
            const auto actor_world=game.actors_.frame(bot,1);
            for(std::size_t j=0;j<ragdoll.pose.size();++j) {
                const auto world=multiply(ragdoll.world,ragdoll.pose[j]);
                for(const float value:world)assert(std::isfinite(value));
                if(static_cast<std::ptrdiff_t>(j)==pelvis)hip={world[12],world[13],world[14]};
                if(part.mesh->bones[j].vertices.empty())continue; // Helper bones carry no skin.
                const float height=clearance(world);
                if(height<sunk){sunk=height;deepest=part.mesh->bones[j].name;}
                frozen_sunk=std::min(frozen_sunk,clearance(multiply(actor_world,part.pose[j])));
            }
            const auto ground=game.collision_->trace_ray(hip+Vec3{0,0,14},{0,0,-1},600,{},0x200);
            const auto animated=multiply(actor_world,part.pose[static_cast<std::size_t>(pelvis)]);
            const Vec3 frozen{animated[12],animated[13],animated[14]};
            std::cout<<"  "<<e.name<<" "<<part.mesh_name<<" clip "<<actor->animation<<" pelvis moved "<<length(hip-frozen)
                     <<" (dz "<<hip.z-frozen.z<<"), pelvis "<<(ground.hit?ground.distance-14:-1)<<" above ground, lowest joint "
                     <<sunk<<" ("<<deepest<<"), frozen original lowest "<<frozen_sunk<<std::endl;
            assert(ground.hit && ground.distance-14<30 && "ragdoll rests near the ground");
            assert(sunk>-6 && "no joint sinks into the floor");
            rest.push_back(ragdoll.pose);
            ++checked;
        }
        std::cout<<"  level hulls "<<stats.level_hulls<<" built in "<<stats.level_build_ms<<" ms, props "<<stats.props
                 <<", steps "<<stats.steps<<", worst step "<<stats.worst_step_ms<<" ms"<<std::endl;
        // Loading the save settles every corpse again, the same way each time.
        std::vector<std::vector<Matrix>> first;
        for(int pass=0;pass<2;++pass) {
            game.load(on);
            assert(game.ragdolls_ && game.ragdolls_->stats().awake==0 && game.ragdolls_->stats().corpses==bots.size());
            for(std::size_t i=0;i<bots.size();++i) {
                const auto& ragdoll=game.entity(bots[i]).ragdoll;
                assert(ragdoll.state==State::active);
                if(pass==0)first.push_back(ragdoll.pose);
                else assert(first[i]==ragdoll.pose && "a loaded save shows the same bodies every time");
            }
            const auto loaded=game.frame();
            assert(std::ranges::any_of(loaded.objects,[&](const RenderObject& object){
                return object.bones.data()==game.entity(bots[0]).ragdoll.pose.data();}));
        }
        // Off after a load: the original frozen pose, drawn from the animated bones.
        game.settings_.ragdolls=false;
        game.load(on);
        assert(!game.ragdolls_);
        const auto original=game.frame();
        for(const auto bot:bots) {
            const auto& e=game.entity(bot);
            assert(e.ragdoll.state==State::none);
            assert(std::ranges::any_of(original.objects,[&](const RenderObject& object){
                return object.bones.data()==e.model.parts.front().pose.data();}));
        }
    }
    assert(checked && "no imported chapter offered an enemy to check");
}

void game_pickup_check(Game& game,const std::filesystem::path& temporary) {
    // Exercise both shipped _on_taken handlers through the level's collision geometry.
    const auto advance=[&] {
        game.media_.update(1.f/60);
        game.update(1.f/60,{});
    };
    const auto heard=[&](std::string_view name) {
        return std::ranges::any_of(game.sounds_,[&](const auto& source){
            return source.name==name && !source.channels.empty() && source.channels.back()!=0;
        });
    };
    const auto check_channel=[&](std::string_view name) {
        const auto source=std::ranges::find(game.sounds_,name,&Game::SoundSource::name);
        assert(source!=game.sounds_.end() && !source->channels.empty());
        const auto live=game.media_.snapshot();
        const auto channel=std::ranges::find(live.sounds,source->channels.back(),&SoundState::id);
        assert(channel!=live.sounds.end() && channel->path==source->path);
        assert(!channel->spatial && !channel->loop && channel->category==3);
    };
    const auto enter=[&](const char* chapter) {
        game.start_chapter(chapter);
        game.update(0,{});
        const auto ready=[&]{return game.controlled_player() &&
            (game.level_name_!="askeri_us_1" || game.retry_checkpoint_=="askeri_us_1_0");};
        for(int i=0;i<180*60 && !ready();++i)advance();
        if(!ready())throw std::runtime_error("No control before pickup in "+game.level_name_);
    };
    const auto collect=[&](const char* item,const char* sound) {
        const auto it=std::ranges::find(game.entities_,item,&Game::Entity::name);
        if(it==game.entities_.end() || !it->alive || !it->model.has_bounds)
            throw std::runtime_error(std::string("Missing pickup geometry for ")+item);
        const auto handle=it->handle;
        const auto& bounds=it->model.bounds;
        const auto center=(bounds.minimum+bounds.maximum)*.5f;
        // The card is planar. Use the same box query as ActorRuntime::motion_hooks.
        const auto hull=game.controlled_player()->hull;
        const auto half=(hull.maximum-hull.minimum)*.5f;
        const auto from=transform_point(it->orientation,{bounds.minimum.x-std::hypot(half.x,half.y)-1,center.y,center.z});
        const auto to=transform_point(it->orientation,center);
        assert(!game.host_inventory_contains(item) && !heard(sound));
        const auto segment=to-from;
        game.trace_motion(from,original_normalized(segment),original_length(segment),hull,0,0x200,7,true,game.player_,true);
        if(std::string_view(item)=="anahtar"){
            const auto cue=std::ranges::find(game.actor_events_,"card_taken",&ActorEvent::name);
            assert(cue!=game.actor_events_.end() && cue->kind==ActorEvent::Kind::sound);
            assert(cue->category=="effect" && !cue->entity && !cue->environment_sound);
        }
        game.dispatch_actor_events();
        if(game.entities_[handle-1].alive || !game.host_inventory_contains(item) || !heard(sound))
            throw std::runtime_error(std::string("Incomplete scripted pickup for ")+item+" alive "+
                std::to_string(game.entities_[handle-1].alive)+" inventory "+std::to_string(game.host_inventory_contains(item))+
                " audio "+std::to_string(heard(sound)));
        check_channel(sound);
    };
    enter("6");
    collect("obj_c4_bomb","c4_alindi");
    enter("9");
    const auto switch_center=[&] {
        const auto& triggers=game.level_->triggers;
        const auto door=std::ranges::find(triggers,"tunnel_door_01_open_1",&Trigger::name);
        assert(door!=triggers.end());
        return (door->bounds.minimum+door->bounds.maximum)*.5f;
    }();
    const auto use_door=[&] {
        GameInput key{};key.use=true;
        game.update(.05f,key);
        game.update(.05f,{});
        if(!game.cinematic_ || game.input_processing_)throw std::runtime_error("Tunnel door did not process Use");
    };
    const auto wait_for=[&](const char* name) {
        for(int i=0;i<65 && !heard(name);++i)advance();
        if(!heard(name))throw std::runtime_error(std::string("Missing scripted sound ")+name);
    };
    const auto wait_control=[&](int seconds) {
        for(int i=0;i<seconds*60+3 && !game.controlled_player();++i)advance();
        if(!game.controlled_player())throw std::runtime_error("Tunnel sequence failed to return control");
    };
    const auto take_card=[&](int delay) {
        collect("anahtar","kart_alma");
        assert(game.cinematic_ && !game.input_processing_ && !heard("bir_kart_buldum"));
        const auto acquired=game.game_tick_;
        wait_for("bir_kart_buldum");
        check_channel("bir_kart_buldum");
        assert(game.game_tick_-acquired>=1000 && game.game_tick_-acquired<=1017);
        const auto spoken=game.game_tick_;
        wait_control(delay);
        assert(game.game_tick_-spoken>=delay*1000 && game.game_tick_-spoken<=delay*1000+17);
    };
    const auto open_door=[&](bool denied_first) {
        const auto door=std::ranges::find(game.entities_,"obj_tunnel_door_01_in",&Game::Entity::name);
        assert(door!=game.entities_.end() && door->model.has_bounds);
        const auto& bounds=door->model.bounds;
        const auto center=transform_point(door->orientation,(bounds.minimum+bounds.maximum)*.5f);
        game.host_set_position(game.player_,{center.x,switch_center.y,switch_center.z});
        for(int i=0;i<50;++i)advance(); // Settle on the tunnel floor.
        assert(game.controlled_player());
        const auto start=game.controlled_player()->position;
        const auto hull=game.controlled_player()->hull;
        const auto passage=[&] {
            return game.trace_motion(start,{0,-1,0},145,hull,game.player_,0x200,7,false,game.player_,true);
        };
        const auto walk=[&] {
            // The authored starting heading is diagonal to the tunnel.
            GameInput input{};
            input.backward_down=input.right_down=true;
            for(int i=0;i<60;++i){
                game.media_.update(1.f/60);
                game.update(1.f/60,input);
            }
            for(int i=0;i<15;++i)advance();
            assert(game.controlled_player());
            return game.controlled_player()->position;
        };
        const auto closed=passage();
        assert(closed.hit && closed.mesh=="obj_tunnel_door_01_ring");
        const auto stopped=walk();
        assert(stopped.y<start.y && stopped.y>center.y && std::abs(stopped.y-closed.position.y)<.1f);
        use_door();
        wait_for("giris_onaylandi");
        assert(game.host_svar_value("tunel_kapisi_acidi")==1 && !game.host_svar_value("durum_tunnel"));
        wait_for("tunel_kapi_acilma");
        assert(game.host_svar_value("durum_tunnel")==1);
        const auto lock=std::ranges::find(game.entities_,"tunel_kapi_elektronik_kilit",&Game::Entity::name);
        assert(lock!=game.entities_.end());
        assert(std::ranges::any_of(lock->model.parts,[](const auto& part){
            return part.shader=="3te_objects/obj_electronic_lock_01_green";
        }));
        const auto anim=std::ranges::find(game.keyframe_playbacks_,"anm_tunnel_door_01_1",&Game::KeyframePlayback::name);
        assert(anim!=game.keyframe_playbacks_.end() && anim->active && anim->targets.size()==4);
        wait_control(8);
        assert(!passage().hit);
        const auto crossed=walk();
        assert(crossed.y+hull.maximum.y<center.y && std::abs(crossed.x-start.x)<.1f);
        assert(heard("demek_kart_burayi_aciyormus")==!denied_first);
        assert(heard("iste_kapi_acildi")==denied_first);
    };
    const auto before_card=temporary/"before-card.psv";
    game.save(before_card);
    game.host_set_position(game.player_,switch_center);
    game.save_checkpoint("_switch");
    assert(!game.settings_.buffer_use);
    game.load_checkpoint(Game::checkpoint_path("_switch"));
    GameInput tap{};
    tap.use=true;
    game.update(.05f,tap);
    game.update(.05f,{});
    assert(game.controlled_player() && !game.host_svar_value("kapiyi_denedi"));
    game.settings_.buffer_use=true;
    for(float dt:{.05f,1.f/240}) {
        game.load_checkpoint(Game::checkpoint_path("_switch"));
        GameInput press{};
        press.use=true;
        game.update(dt,press);
        assert(game.controlled_player() && !game.host_svar_value("kapiyi_denedi"));
        game.update(dt,{});
        std::cout<<"Checkpoint Use "<<dt<<" cinematic "<<game.cinematic_<<std::endl;
        if(!game.cinematic_ || game.input_processing_)
            throw std::runtime_error("First Use release after checkpoint was lost");
        wait_for("giris_reddedildi");
    }
    game.load_checkpoint(Game::checkpoint_path("_switch"));
    game.update(1.f/240,tap);
    game.load_checkpoint(Game::checkpoint_path("_switch"));
    game.update(1.f/240,{});
    game.update(.05f,{});
    assert(game.controlled_player() && !game.host_svar_value("kapiyi_denedi"));
    game.settings_.buffer_use=false;
    game.load(before_card);
    game.host_set_position(game.player_,switch_center);
    use_door();
    wait_for("giris_reddedildi");
    assert(game.host_svar_value("kapiyi_denedi")==1 && !game.host_svar_value("tunel_kapisi_acidi"));
    wait_for("kapi_kart_olmadan_acilmaz");
    wait_control(3);
    take_card(1);
    open_door(true);
    game.load(before_card);
    take_card(4);
    game.save_checkpoint("_card");
    game.host_inventory_remove("anahtar");
    assert(!game.host_inventory_contains("anahtar"));
    game.load_checkpoint(Game::checkpoint_path("_card"));
    game.update(0,{}); // Fresh checkpoint dispatch resets the movement deadline.
    assert(game.host_inventory_contains("anahtar"));
    open_door(false);
}
} // namespace pusu

namespace {
// Compare skipped-frame playback to an uninterrupted RGBA decode on stdin.
int compare_video(const pusu::AssetStore& assets,const char* path,std::string_view frames) {
    unsigned count{};
    const auto end=frames.data()+frames.size();
    const auto [ptr,error]=std::from_chars(frames.data(),end,count);
    if(error!=std::errc{} || ptr!=end || !count || count>1160){
        std::cerr<<"Expected a material video frame count between 1 and 1160\n";
        return 2;
    }
    pusu::VideoTexture even(assets,path,0),odd(assets,path,0);
    const auto info=even.frame();
    std::vector<std::uint8_t> pixels(std::size_t(info.width)*info.height*4),first;
    // All nine material clips use 66 ms sample steps. Enter frame zero by looping.
    const unsigned loop=count*66+1;
    even.update_clock(loop);
    double previous=0;
    for(unsigned i=0;i<count;++i){
        auto& texture=i%2?odd:even;
        texture.update_clock((i%2?0:loop)+i*66+2);
        const auto frame=texture.frame();
        if(i==0 ? frame.seconds!=0 : !(frame.seconds>previous)){
            std::cerr<<path<<" unexpected video timestamp at frame "<<i<<'\n';
            return 1;
        }
        previous=frame.seconds;
        if(!std::cin.read(reinterpret_cast<char*>(pixels.data()),pixels.size()) ||
           !std::ranges::equal(pixels,frame.rgba)){
            std::cerr<<path<<" RGBA mismatch or short reference at frame "<<i<<" selected seconds "<<frame.seconds<<'\n';
            return 1;
        }
        if(!i)first=pixels;
    }
    odd.update_clock(loop+2);
    if(odd.frame().seconds!=0 || !std::ranges::equal(first,odd.frame().rgba) || std::cin.peek()!=EOF || std::cin.bad()){
        std::cerr<<path<<" loop mismatch or excess reference data\n";
        return 1;
    }
    std::cout<<path<<" matched "<<count<<" frames and loop\n";
    return 0;
}

using ResourceSet=std::set<std::tuple<std::string,bool,bool>>;
struct ResourceSnapshot {
    std::uint64_t revision;
    ResourceSet resources;
    explicit ResourceSnapshot(const pusu::Interface& ui):revision(ui.resource_revision()){
        // Own strings: draw_data is borrowed and the next rebuild may replace its keys.
        for(const auto& quad:ui.draw_data())if(!quad.shader.empty())
            resources.emplace(quad.shader,quad.font_atlas,quad.shader.find("textures")!=std::string_view::npos);
    }
};
struct ResourceSetCheck {
    ResourceSnapshot previous;
    explicit ResourceSetCheck(const pusu::Interface& ui):previous(ui){}
    bool observe(const pusu::Interface& ui){
        ResourceSnapshot current(ui);const bool changed=current.resources!=previous.resources;
        // Main compares revisions for inequality; extra invalidations and counter wrap are legal.
        assert(!changed||current.revision!=previous.revision);
        previous=std::move(current);return changed;
    }
};
}

int main(int argc,char** argv) {
    if(argc==5 && std::string_view(argv[2])=="--compare-video")
        return compare_video(pusu::AssetStore(argv[1]),argv[3],argv[4]);
    const bool measured=argc==5 && std::string_view(argv[4])=="--frame-ms";
    const bool cadence=(argc==3 || argc==4 || measured) && std::string_view(argv[2])=="--cadence";
    // --saves: only the save/load check (ctest save_files), including the slowed background writes.
    const bool saves_only=argc==3 && std::string_view(argv[2])=="--saves";
    if(argc!=2 && !cadence && !saves_only){std::cerr<<"usage: interface-check ORIGINAL_ASSET_ROOT [--saves | --cadence [BABA_EVI_CHECKPOINT [--frame-ms]] | --compare-video PATH FRAMES]\n";return 2;}
    std::vector<float> intervals;
    if(measured) {
        // Round cumulative timestamps to exact binary fractions. Clip only the final frame.
        double ms=0;
        int previous=0;
        constexpr int units=1<<22;
        while(std::cin>>std::ws && !std::cin.eof()) {
            double dt{};
            if(!(std::cin>>dt) || !std::isfinite(dt) || dt<=0 || ms>=3000) {
                std::cerr<<"Expected positive frame intervals ending at the first frame reaching 3000 ms\n";
                return 2;
            }
            ms+=dt;
            const int end=std::lround(std::min(ms,3000.)*units/1000.);
            if(end<=previous){std::cerr<<"Frame interval below clock precision\n";return 2;}
            intervals.push_back(float(end-previous)/units);
            previous=end;
        }
        if(std::cin.bad() || ms<2999.99){std::cerr<<"Incomplete movement trace\n";return 2;}
        intervals.back()+=float(3*units-previous)/units;
    }
    const auto temporary=std::filesystem::temp_directory_path()/("pusu-interface-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temporary);
    struct Cleanup {std::filesystem::path path;~Cleanup(){std::error_code ec;std::filesystem::remove_all(path,ec);}} cleanup{temporary};
    SDL_setenv("XDG_DATA_HOME",temporary.c_str(),1);SDL_setenv("XDG_CONFIG_HOME",temporary.c_str(),1);SDL_setenv("SDL_VIDEODRIVER","dummy",1);
    if(SDL_Init(SDL_INIT_VIDEO)!=0)throw std::runtime_error(SDL_GetError());
    struct Quit {~Quit(){SDL_Quit();}} quit;
    pusu::AssetStore assets(argv[1]);pusu::MaterialLibrary materials(assets);pusu::Settings settings;pusu::Interface ui(assets,settings,materials);ui.set_settings_file(temporary/"settings.cfg");
    {
        const auto check_image=[&](std::string_view name,int width,int height,pusu::MaterialStorage storage) {
            pusu::DecodedLayout layout;
            auto image=pusu::image_surface(assets,name,4,&layout);
            assert(image->w==width && image->h==height && image->format->format==SDL_PIXELFORMAT_RGBA32);
            assert(layout.storage(true)==storage && layout.storage(false)==pusu::MaterialStorage::rgba8);
        };
        check_image("textures/3te_metal_rusty/rusty_metal_02",64,64,pusu::MaterialStorage::bc1);
        check_image("textures/3te_wall_brick/brick_wall_39",1024,1024,pusu::MaterialStorage::bc1);
        check_image("textures/3te_metal_cover/cover_13",256,128,pusu::MaterialStorage::bc2);
    }
    {
        std::string heading_atlas,version_atlas;
        std::istringstream list(assets.text("font/fonts.lst"));std::string line,name,image;
        while(std::getline(list,line)){std::istringstream record(line);record>>std::quoted(name,'"', '\0')>>std::quoted(image,'"', '\0');if(name=="menu_ana_baslik_font")heading_atlas=image;if(name=="menu_secenekler")version_atlas=image;}
        assert(heading_atlas==R"(textures\3te_text\menu_ana_baslik.tga)"&&version_atlas==R"(textures\3te_text\menu_secenekler.tga)");
        const auto quads=ui.draw_data();
        const auto check_heading=[&](float x,float width,pusu::RenderRect uv){
            const auto found=std::find_if(quads.begin(),quads.end(),[&](const auto& quad){return quad.shader==heading_atlas&&quad.rect.x==x&&quad.rect.y==329;});
            assert(found!=quads.end());const auto& quad=*found;
            assert(quad.font_atlas&&quad.rect.width==width&&quad.rect.height==52);
            assert(quad.uv.x==uv.x&&quad.uv.y==uv.y&&quad.uv.width==uv.width&&quad.uv.height==uv.height);
            assert((quad.color==std::array<float,4>{.42f,.42f,.42f,.5f}));
            assert(!quad.drawable_pixel_coordinates&&!quad.full_viewport);
        };
        // Protected ana_sayfa: O/Y/E retain the authored 256x128 atlas coordinates.
        check_heading(75,17,{.765625f,0,.06640625f,.4140625f});
        check_heading(92,15,{.46875f,.421875f,.05859375f,.4140625f});
        check_heading(183,13,{.2109375f,0,.05078125f,.4140625f});
        bool version_found=false,cursor_found=false,image_found=false;
        for(const auto& quad:quads){
            if(quad.shader==heading_atlas||quad.shader==version_atlas){assert(quad.font_atlas);if(quad.shader==version_atlas){version_found=true;assert(quad.color[3]==.4f&&quad.rect.height==23);}}
            if(quad.shader=="mouse_icon"){cursor_found=true;assert(!quad.font_atlas);}
            if(quad.shader=="menu_background"){image_found=true;assert(!quad.font_atlas&&quad.rect.width==1024&&quad.rect.height==768);}
        }
        assert(version_found&&cursor_found&&image_found);
    }
    {
        pusu::Settings cursor_settings;pusu::Interface cursor(assets,cursor_settings,materials);pusu::HudState frame{};
        ResourceSetCheck resources(cursor);
        SDL_Event motion{};motion.type=SDL_MOUSEMOTION;
        const auto has_cursor=[](const pusu::Interface& value){const auto quads=value.draw_data();return std::any_of(quads.begin(),quads.end(),[](const auto& quad){return quad.shader=="mouse_icon"&&!quad.font_atlas;});};
        assert(has_cursor(cursor));assert(!resources.observe(cursor));
        cursor.input(motion,{0,0},true);cursor.update(0,frame);
        assert(!has_cursor(cursor)&&resources.observe(cursor));
        cursor.input(motion,{0,0},false);cursor.update(0,frame);
        // Main reads this revision before borrowing draw_data for Renderer.prepare.
        assert(has_cursor(cursor)&&resources.observe(cursor));
        cursor.input(motion,{1,1},false);cursor.update(0,frame);
        assert(has_cursor(cursor)&&!resources.observe(cursor));
        cursor.input(motion,{0,0},true);cursor.update(0,frame);
        assert(!has_cursor(cursor)&&resources.observe(cursor));
        cursor.input(motion,{0,0},false);cursor.update(0,frame);
        assert(has_cursor(cursor)&&resources.observe(cursor)); // A known resource returning still invalidates preparation.
    }
    {
        pusu::Settings escape_settings;pusu::Interface escape(assets,escape_settings,materials);
        escape.set_game_active(true);escape.hide_menu();
        int resumes=0;
        escape.set_action_handler([&](const pusu::MenuAction& value){
            if(value.name=="oyuna_devam"){
                assert(!escape.captures_input()&&escape.wants_relative_mouse());
                ++resumes;
            }
        });
        SDL_Event key{};key.key.keysym.scancode=SDL_SCANCODE_ESCAPE;
        for(const auto type:{SDL_KEYDOWN,SDL_KEYUP}){
            key.type=type;assert(!escape.input(key,{0,0},false));
            assert(!escape.captures_input()&&escape.wants_relative_mouse()&&resumes==0);
        }
        escape.show_menu("ana_sayfa"); // Gameplay owns opening; Interface owns visible-page Escape.
        key.type=SDL_KEYDOWN;assert(escape.input(key,{0,0},false));
        assert(escape.captures_input()&&!escape.wants_relative_mouse()&&resumes==0);
        key.type=SDL_KEYUP;assert(escape.input(key,{0,0},false));
        assert(!escape.captures_input()&&escape.wants_relative_mouse()&&resumes==1);
        assert(!escape.input(key,{0,0},false)&&resumes==1);
        escape.show_menu("ayarlar_ses"); // Authored ordinary back returns to ana_sayfa, not gameplay.
        key.type=SDL_KEYDOWN;assert(escape.input(key,{0,0},false));
        assert(escape.captures_input()&&!escape.wants_relative_mouse()&&resumes==1);
        key.type=SDL_KEYUP;assert(escape.input(key,{0,0},false));
        assert(escape.captures_input()&&!escape.wants_relative_mouse()&&resumes==1);
        key.type=SDL_KEYDOWN;assert(escape.input(key,{0,0},false));
        key.type=SDL_KEYUP;assert(escape.input(key,{0,0},false));
        assert(!escape.captures_input()&&escape.wants_relative_mouse()&&resumes==2);
        escape.set_game_active(false);escape.show_menu("ana_sayfa");
        assert(escape.input(key,{0,0},false));
        assert(escape.captures_input()&&!escape.wants_relative_mouse()&&resumes==2);
    }
    {
        // Real runtime consumer fixture; dummy audio is not audible-output proof.
        SDL_setenv("SDL_AUDIODRIVER","dummy",1);
        pusu::MaterialLibrary materials(assets);pusu::Settings runtime_settings;pusu::Interface runtime_ui(assets,runtime_settings,materials);
        pusu::Media media(assets,runtime_settings);
        if(cadence && argc==3) {
            // First chapter update needs a fresh clock, independent of the movement fixture.
            pusu::Interface ui(assets,runtime_settings,materials);
            pusu::Game replay(assets,materials,runtime_settings,ui,media);
            ui.set_media(media);
            replay.boot();
            pusu::game_layer_check(replay,temporary/"transition.psv");
        }
        pusu::Game game(assets,materials,runtime_settings,runtime_ui,media);
        runtime_ui.set_action_handler([&](const pusu::MenuAction& value){game.action(value);});
        struct UnbindGameActions {pusu::Interface& ui;~UnbindGameActions(){ui.set_action_handler({});}} unbind{runtime_ui};
        runtime_ui.set_media(media);
        if(cadence) {
            const bool saved=argc>=4;
            if(saved) {
                const auto dir=temporary/"pusu/save";
                std::filesystem::create_directories(dir);
                std::filesystem::copy_file(argv[3],dir/"surlar_1_0.psv");
            }
            game.boot();
            // Both queue their load; the next update runs it.
            if(saved)game.action({"oyuna_devam",{},-1});
            else game.start_chapter("2");
            game.update(0,{});
            assert(game.level_name()==pusu::Game::chapter_level(saved?"1":"2"));
            for(int i=0;i<3600 && !game.controlled_player();++i) {
                media.update(1.f/60);
                game.update(1.f/60,{});
            }
            assert(game.controlled_player());
            const auto snapshot=temporary/"cadence.psv";
            game.save(snapshot);
            std::array<pusu::Vec3,3> reference{},reference_camera{};
            std::array<pusu::Matrix,3> player_basis{},camera_view{};
            std::array<std::uint32_t,3> ticks{};
            pusu::Game::MovementTrace baseline;
            std::cout<<std::setprecision(9);
            const auto run=[&](int hz,bool seed) {
                game.load(snapshot);
                // Check both natural restore and equal first clock samples.
                if(seed)game.update(0,{});
                assert(game.controlled_player());
                const auto start=game.controlled_player()->position;
                pusu::GameInput move{};
                move.forward_down=true;
                game.begin_movement_trace();
                const auto advance=[&](float dt) {
                    media.update(dt);
                    game.update(dt,move);
                    assert(game.controlled_player());
                };
                const auto label=hz?std::to_string(hz):"measured";
                const auto compare=[&](int second) {
                    const auto p=game.controlled_player()->position,c=game.view().position;
                    std::cout<<label<<" second "<<second+1<<" tick "<<game.frame().tick_milliseconds
                             <<" start "<<start.x<<" "<<start.y<<" "<<start.z
                             <<" player "<<p.x<<" "<<p.y<<" "<<p.z<<" camera "<<c.x<<" "<<c.y<<" "<<c.z<<std::endl;
                    assert(std::hypot(p.x-start.x,p.y-start.y,p.z-start.z)>0);
                    if(hz==30){
                        reference[second]=p;reference_camera[second]=c;
                        player_basis[second]=game.controlled_player()->orientation;
                        camera_view[second]=game.view().view;
                        ticks[second]=game.frame().tick_milliseconds;
                    }
                    const auto expected=reference[second],camera=reference_camera[second];
                    assert(p.x==expected.x && p.y==expected.y && p.z==expected.z);
                    assert(c.x==camera.x && c.y==camera.y && c.z==camera.z);
                    assert(game.controlled_player()->orientation==player_basis[second]);
                    assert(game.view().view==camera_view[second]);
                    assert(game.frame().tick_milliseconds==ticks[second]);
                };
                if(!hz) {
                    // Preserve long frames across second boundaries in recorded runs.
                    for(float dt:intervals)advance(dt);
                    compare(2);
                } else for(int second=0;second<(saved?3:1);++second) {
                    // Binary fractions give every schedule exactly one second of input.
                    for(int i=0;i<hz;++i)advance(((i+1)*65536/hz-i*65536/hz)/65536.f);
                    compare(second);
                }
                const auto motion=game.end_movement_trace();
                if(saved) {
                    std::cout<<label<<(seed?" seeded":" fresh")<<" door04_ms "<<game.paused_keyframe_ms("int_door_04").value_or(0)
                             <<" obstacle "<<motion.obstacle<<" step "<<motion.first_contact<<" of "<<motion.steps
                             <<" travelled "<<motion.travelled<<" requested "<<motion.requested<<std::endl;
                    assert(motion.obstacle=="int_door_04" && motion.first_contact>0 && motion.first_contact<motion.steps);
                    assert(motion.travelled>=0 && motion.travelled<motion.requested);
                    if(hz==30)baseline=motion;
                    assert(motion.first_contact==baseline.first_contact && motion.travelled==baseline.travelled);
                    assert(motion.requested==baseline.requested);
                    if(seed)assert(motion.steps==baseline.steps && motion.contact_tick==baseline.contact_tick);
                }
            };
            for(int hz:{30,60,120,144,240})run(hz,false);
            if(!saved) {
                pusu::game_shake_check(game,snapshot);
                pusu::game_death_check(game,snapshot);
                pusu::game_projection_check(game,snapshot);
            }
            if(saved)for(int hz:{30,60,120,144,240})run(hz,true);
            if(measured) {
                std::cout<<"Measured frames "<<intervals.size()<<'\n';
                run(0,true);
            }
            return 0;
        }
        pusu::game_save_check(game); // The guarded helper owns boot/new_game/first update.
        if(saves_only){std::cout<<"Save files: checkpoints and player stats round-trip, background writes never hold a frame\n";return 0;}
        pusu::game_pickup_check(game,temporary);
        pusu::game_ragdoll_check(game,temporary);
        // Follow the helicopter script through its fullscreen movie and scene handoff.
        game.start_chapter("14");
        constexpr auto movie="textures/3te_white_room/shd_dm_islemi_3";
        std::uint32_t start=0,finish=0;
        for(int i=0;i<180*60;++i){
            media.update(1.f/60);
            game.update(1.f/60,{});
            if(game.level_name()=="beyaz_odaya_gecis_2013")break;
            const auto tick=game.frame().tick_milliseconds;
            const bool visible=std::ranges::any_of(runtime_ui.draw_data(),[](const auto& q){
                return q.full_viewport && q.shader==movie;
            });
            if(visible && !start){
                start=tick;
                const auto* material=materials.find(movie);
                assert(material && std::ranges::any_of(material->passes,[](const auto& pass){
                    return pass.texture.kind==pusu::MaterialTextureKind::avi &&
                           pass.texture.image=="textures/3te_missions/tv_surlar_1.avi";
                }));
            }
            if(!visible && start && !finish)finish=tick;
            assert(!finish || !visible);
        }
        assert(game.level_name()=="beyaz_odaya_gecis_2013");
        assert(start && finish && finish-start==4000); // PCS delay at 0xf46.
    }
    pusu::VideoTexture subtitle(assets,"textures/3te_subtitle/Giris_demosu_bolum_1.avi",1000);assert(subtitle.frame().width>0&&subtitle.frame().height>0&&subtitle.frame().rgba.empty());
    subtitle.update_clock(1066);assert(subtitle.frame().rgba.empty());subtitle.update_clock(1067);assert(!subtitle.frame().rgba.empty());const auto first=subtitle.frame().seconds;assert(first>0);
    subtitle.update_clock(1133);assert(subtitle.frame().seconds==first);subtitle.update_clock(1134);assert(subtitle.frame().seconds>first);subtitle.update_clock(6676);assert(subtitle.frame().seconds==0);
    {const auto load=static_cast<std::uint32_t>(-51);pusu::VideoTexture tv(assets,"textures/3te_missions/tv_haydarpasa_1.avi",load);assert(tv.frame().rgba.empty());tv.update_clock(load+1);assert(!tv.frame().rgba.empty()&&tv.frame().seconds==0);tv.update_clock(16);assert(tv.frame().seconds>0);}
    {
        pusu::VideoTexture tv(assets,"textures/3te_missions/tv_surlar_1.avi",0);
        // The first two boundaries catch integer division, the last catches extended precision.
        for(auto [tick,index]:{std::pair{2046u,30}, {4092u,61}, {26155u,396}, {32604u,494}}){
            tv.update_clock(tick);
            const auto frame=tv.frame();
            assert(!frame.rgba.empty() && std::llround(frame.seconds*500000/33333)==index);
        }
    }
    std::array<Uint8,SDL_NUM_SCANCODES> keyboard{};
    keyboard[SDL_SCANCODE_W]=1;assert(ui.action_down("forward",keyboard,0));keyboard[SDL_SCANCODE_W]=0;
    keyboard[SDL_SCANCODE_SPACE]=1;assert(ui.action_down("jump",keyboard,0));keyboard[SDL_SCANCODE_SPACE]=0;
    keyboard[SDL_SCANCODE_P]=1;assert(ui.action_down("next_weapon",keyboard,0));keyboard[SDL_SCANCODE_P]=0;
    keyboard[SDL_SCANCODE_Q]=1;assert(!ui.action_down("next_weapon",keyboard,0));keyboard[SDL_SCANCODE_Q]=0;
    assert(ui.action_down("fire",keyboard,SDL_BUTTON_LMASK));assert(ui.action_down("aim",keyboard,SDL_BUTTON_RMASK));
    keyboard[SDL_SCANCODE_F11]=1;assert(ui.action_down("screenshot",keyboard,0));keyboard[SDL_SCANCODE_F11]=0;
    SDL_Event shortcut{};
    shortcut.type=SDL_KEYDOWN;
    shortcut.key.keysym.scancode=SDL_SCANCODE_F11;
    assert(ui.action_pressed("screenshot",shortcut));
    shortcut.key.repeat=1;
    assert(!ui.action_pressed("screenshot",shortcut));
    shortcut.type=SDL_KEYUP;
    assert(!ui.action_pressed("screenshot",shortcut));
    shortcut.type=SDL_MOUSEBUTTONDOWN;
    shortcut.button.button=SDL_BUTTON_LEFT;
    assert(ui.action_pressed("fire",shortcut) && !ui.action_pressed("screenshot",shortcut));
    std::string action;ui.set_action_handler([&](const pusu::MenuAction& value){action=value.name;});
    const auto press=[&](SDL_Scancode key) {
        SDL_Event e{};
        e.key.keysym.scancode=key;
        e.type=SDL_KEYDOWN;assert(ui.input(e,{},true));
        e.type=SDL_KEYUP;assert(ui.input(e,{},true));
        ui.update(0,{});
    };
    ui.show_menu("ana_sayfa");
    ui.set_control_enabled("oyuna_devam",false);
    action.clear();press(SDL_SCANCODE_C);assert(action.empty());
    press(SDL_SCANCODE_RETURN);assert(action=="yeni_oyun");
    press(SDL_SCANCODE_DOWN);press(SDL_SCANCODE_KP_ENTER);
    assert(action=="oyun_yukle_on_activate");
    const std::array<std::string,2> slots{"Kayit_1","Kayit_2"};
    ui.set_save_slots(slots);
    ui.set_control_enabled("list_oyun_yukle_checkpoint",true);
    ui.set_control_enabled("oyun_yukle_yukle",true);
    ui.set_selected_item("oyun_yukle","list_oyun_yukle_checkpoint",1);
    press(SDL_SCANCODE_LEFT);
    assert(ui.selected_item("oyun_yukle","list_oyun_yukle_checkpoint")==0);
    press(SDL_SCANCODE_RETURN);assert(action=="oyun_yukle_yukle");
    press(SDL_SCANCODE_ESCAPE);
    ui.set_control_enabled("oyuna_devam",true);
    press(SDL_SCANCODE_C);assert(action=="oyuna_devam");
    press(SDL_SCANCODE_L);assert(action=="oyun_yukle_on_activate");
    press(SDL_SCANCODE_ESCAPE);press(SDL_SCANCODE_N);assert(action=="yeni_oyun");
    const auto pad=[&](Uint8 button,bool down,int id=7) {
        SDL_Event e{};e.type=down?SDL_CONTROLLERBUTTONDOWN:SDL_CONTROLLERBUTTONUP;
        e.cbutton.which=id;e.cbutton.button=button;
        assert(ui.input(e,{},true));ui.update(0,{});
    };
    const auto tap=[&](Uint8 button){pad(button,true);pad(button,false);};
    ui.show_menu("ana_sayfa");ui.set_control_enabled("oyuna_devam",false);action.clear();
    tap(SDL_CONTROLLER_BUTTON_BACK);assert(action.empty());
    pad(SDL_CONTROLLER_BUTTON_A,false);assert(action.empty());
    SDL_Event lost{};lost.type=SDL_WINDOWEVENT;lost.window.event=SDL_WINDOWEVENT_FOCUS_LOST;
    pad(SDL_CONTROLLER_BUTTON_A,true);ui.input(lost,{},true);
    pad(SDL_CONTROLLER_BUTTON_A,false);assert(action.empty());
    SDL_Event removed{};removed.type=SDL_CONTROLLERDEVICEREMOVED;removed.cdevice.which=7;
    pad(SDL_CONTROLLER_BUTTON_A,true);ui.input(removed,{},true);
    pad(SDL_CONTROLLER_BUTTON_A,false);assert(action.empty());
    pad(SDL_CONTROLLER_BUTTON_A,true);assert(action.empty());
    pad(SDL_CONTROLLER_BUTTON_A,false,8);assert(action.empty());
    pad(SDL_CONTROLLER_BUTTON_A,false);assert(action=="yeni_oyun");
    tap(SDL_CONTROLLER_BUTTON_DPAD_DOWN);tap(SDL_CONTROLLER_BUTTON_A);
    assert(action=="oyun_yukle_on_activate");
    ui.set_selected_item("oyun_yukle","list_oyun_yukle_checkpoint",1);
    tap(SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    assert(ui.selected_item("oyun_yukle","list_oyun_yukle_checkpoint")==0);
    tap(SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    assert(ui.selected_item("oyun_yukle","list_oyun_yukle_checkpoint")==1);
    tap(SDL_CONTROLLER_BUTTON_A);assert(action=="oyun_yukle_yukle");
    tap(SDL_CONTROLLER_BUTTON_B);assert(action=="ana_sayfa_on_activate");
    ui.set_control_enabled("oyuna_devam",true);
    action.clear();
    SDL_Event event{};event.type=SDL_MOUSEBUTTONDOWN;event.button.button=SDL_BUTTON_LEFT;
    ui.input(event,{90,400},false);assert(action.empty());
    event.type=SDL_MOUSEBUTTONUP;ui.input(event,{90,400},true);assert(action.empty());
    // A single drawable row separates the New Game control from the next item.
    auto menu_click=[&](int y) {
        const auto mouse=pusu::interface_mouse(1281,721,1281,721,244,y);
        action.clear();
        ui.input(event,mouse.point,mouse.outside);
    };
    menu_click(399);assert(action=="yeni_oyun");
    menu_click(400);assert(action!="yeni_oyun");
    ui.show_menu("ana_sayfa");action.clear();
    ui.input(event,{90,400},false);assert(action=="yeni_oyun");
    ui.set_game_active(true);action.clear();ui.input(event,{90,400},false);assert(action=="yeni_oyun_onay_on_activate");
    ui.show_menu("ayarlar_kontroller");ui.input(event,{500,330},false);ui.update(0,{});
    tap(SDL_CONTROLLER_BUTTON_B);assert(ui.binding("forward")==SDL_SCANCODE_W);
    ui.input(event,{500,330},false);ui.update(0,{});
    event.type=SDL_MOUSEBUTTONDOWN;event.button.button=SDL_BUTTON_MIDDLE;ui.input(event,{500,330},false);ui.update(0,{});
    assert(ui.action_down("forward",keyboard,SDL_BUTTON_MMASK));assert(!ui.action_down("forward",keyboard,SDL_BUTTON_LMASK));
    event.type=SDL_MOUSEBUTTONUP;ui.input(event,{500,330},false);
    ui.set_selected_item("ayarlar_kontroller","list_kontroller_klavye_ileri",6);assert(ui.binding("forward")==SDL_SCANCODE_PERIOD);
    ui.set_selected_item("ayarlar_kontroller","list_kontroller_klavye_sola",24);
    event.type=SDL_KEYDOWN;event.key.keysym.scancode=SDL_SCANCODE_S;ui.input(event,{500,330},false);
    event.type=SDL_MOUSEBUTTONUP;event.button.button=SDL_BUTTON_LEFT;ui.input(event,{500,330},false);ui.update(0,{});ui.update(0,{});
    assert(ui.binding("forward")==SDL_SCANCODE_S&&ui.binding("left")==SDL_SCANCODE_PERIOD);
    event.type=SDL_KEYUP;event.key.keysym.scancode=SDL_SCANCODE_S;ui.input(event,{500,330},false);
    event.type=SDL_KEYDOWN;event.key.keysym.scancode=SDL_SCANCODE_ESCAPE;ui.input(event,{500,330},false);event.key.keysym.scancode=SDL_SCANCODE_A;ui.input(event,{500,330},false);
    event.type=SDL_MOUSEBUTTONUP;event.button.button=SDL_BUTTON_LEFT;ui.input(event,{500,330},false);ui.update(0,{});ui.update(0,{});assert(ui.binding("forward")==SDL_SCANCODE_S);
    event.type=SDL_KEYUP;event.key.keysym.scancode=SDL_SCANCODE_ESCAPE;ui.input(event,{500,330},false);ui.update(0,{});assert(ui.binding("forward")==SDL_SCANCODE_A);event.key.keysym.scancode=SDL_SCANCODE_A;ui.input(event,{500,330},false);
    settings.mouse_sensitivity=17;{pusu::Interface nearest(assets,settings,materials);nearest.set_settings_file(temporary/"settings.cfg");nearest.show_menu("ayarlar_kontroller");event.type=SDL_MOUSEBUTTONUP;event.button.button=SDL_BUTTON_LEFT;nearest.input(event,{900,250},false);assert(settings.mouse_sensitivity==30);}
    ui.hide_menu();ui.set_subtitle_text(0,"AB");ui.set_subtitle_quad("",true);ui.update(0,{});
    assert(ui.snapshot().subtitle_character==0);ui.update(.051f,{});assert(ui.snapshot().subtitle_character==1);
    ui.set_subtitle_quad("progress_bar_transparent",true);ui.update(0,{});for(const auto& quad:ui.draw_data())assert(quad.shader!="progress_bar_transparent");
    ui.set_fullscreen_quad("progress_bar_transparent",true);ui.update(0,{});bool fullscreen_found=false;for(const auto& quad:ui.draw_data())if(quad.shader=="progress_bar_transparent"){fullscreen_found=true;assert(quad.full_viewport&&quad.rect.width==1024&&quad.rect.height==768&&quad.uv.width==1&&quad.uv.height==1);}assert(fullscreen_found);ui.set_fullscreen_quad("",false);ui.update(0,{});
    ui.set_fade(true,2);ui.update(1,{});const auto saved=ui.snapshot();assert(saved.fade_alpha==.5f);ui.validate_state(saved);ui.restore_state(saved);
    int history_visible=0;for(const auto& quad:ui.draw_data())if(quad.history_capture_visible){++history_visible;assert(quad.shader.empty()&&quad.full_viewport&&quad.color[0]==0&&quad.color[3]==.5f);}assert(history_visible==1);
    auto invalid=saved;invalid.subtitle_row=5;bool rejected=false;try{ui.validate_state(invalid);}catch(const std::runtime_error&){rejected=true;}assert(rejected);
    {
        pusu::Settings fade_settings;pusu::Interface fade(assets,fade_settings,materials);
        fade.hide_menu();fade.show_hud(false);
        const auto check_fade=[&](float alpha){
            int count=0;
            for(const auto& quad:fade.draw_data())if(quad.history_capture_visible){
                ++count;assert(alpha>=0&&quad.shader.empty()&&quad.full_viewport&&!quad.font_atlas&&!quad.drawable_pixel_coordinates);
                assert((quad.color==std::array<float,4>{0,0,0,alpha}));
                assert(quad.rect.x==0&&quad.rect.y==0&&quad.rect.width==1024&&quad.rect.height==768);
                assert(quad.uv.x==0&&quad.uv.y==0&&quad.uv.width==1&&quad.uv.height==1);
            }
            assert(count==(alpha>=0?1:0));
        };
        fade.update(0,{});check_fade(-1);
        fade.set_fade(true,2);fade.update(.5f,{});check_fade(.25f);
        fade.set_fade_time(1);fade.update(0,{});check_fade(.5f);
        auto state=fade.snapshot();assert(state.fade_elapsed==.5f&&state.fade_in&&state.fade_duration==1);
        fade.update(1,{});check_fade(1); // fade_in clamps opaque without expiring or stopping its clock.
        fade.set_fade_time(2);fade.update(0,{});check_fade(.75f);
        state=fade.snapshot();assert(state.fade_elapsed==1.5f&&state.fade_in&&state.fade_duration==2);
        fade.set_fullscreen_quad("progress_bar",true);fade.update(0,{});check_fade(.75f);
        bool fullscreen=false;for(const auto& quad:fade.draw_data())if(quad.shader=="progress_bar"){fullscreen=true;assert(quad.full_viewport&&!quad.history_capture_visible);}assert(fullscreen);
        fade.set_fullscreen_quad("",false);fade.update(0,{});check_fade(.75f);
        fade.show_menu();fade.update(.5f,{});check_fade(-1);
        fade.hide_menu();fade.update(0,{});check_fade(1); // Only the menu gates the standalone black quad.

        fade.set_fade(false,1);fade.update(.25f,{});check_fade(.75f);
        fade.set_fade_time(.5f);fade.update(0,{});check_fade(.5f);
        state=fade.snapshot();assert(state.fade_elapsed==.25f&&!state.fade_in&&state.fade_duration==.5f);
        fade.update(.5f,{});check_fade(-1);
        fade.update(.75f,{});check_fade(-1); // Expired fade_out still ages while it emits no quad.
        fade.set_fade_time(1);fade.update(0,{});check_fade(-1); // Longer duration still below actual age cannot revive an expired fade.
        fade.set_fade_time(2);fade.update(0,{});check_fade(.25f);
        state=fade.snapshot();assert(state.fade_elapsed==1.5f&&!state.fade_in&&state.fade_duration==2);
        fade.update(.5f,{});check_fade(0);fade.update(.25f,{});check_fade(-1);

        fade.set_fade(true,1);fade.update(2,{});check_fade(1);
        fade.set_fade(false,.5f);fade.update(0,{});check_fade(1);
        state=fade.snapshot();assert(state.fade_elapsed==0&&!state.fade_in&&state.fade_duration==.5f);
        fade.update(.25f,{});check_fade(.5f);fade.update(.5f,{});check_fade(-1);
        fade.set_fade(false,.5f); // Level reset precedes the authored first frame; it is not a veto.
        fade.set_fade(true,1);fade.update(0,{});check_fade(0);
        state=fade.snapshot();assert(state.fade_elapsed==0&&state.fade_in&&state.fade_duration==1);
        fade.update(.25f,{});check_fade(.25f);fade.update(1,{});check_fade(1);
    }
    pusu::HudState hud;hud.health=.25f;hud.scope_visible=true;hud.scope_angle_degrees=30;ui.update(0,hud);
    int scope_count=0,margin_masks=0;bool health_found=false;for(const auto& quad:ui.draw_data()){if(quad.shader.starts_with("scope_"))++scope_count;if(quad.mask_legacy_margins)++margin_masks;if(quad.shader=="health_panel_health"){health_found=true;assert(std::abs(quad.rect.x-940)<.01f&&std::abs(quad.rect.y-711)<.01f&&std::abs(quad.rect.width-64)<.01f&&std::abs(quad.rect.height-32)<.01f&&quad.uv.y==.75f&&quad.uv.height==.25f);}if(quad.shader=="scope_inner_left_highlight")assert(quad.rotation_degrees==30);if(quad.shader=="scope_glass_right_highlight")assert(quad.rotation_degrees==-30);}assert(health_found&&scope_count==17&&margin_masks==1);
    hud.scope_visible=false;hud.health=.75f;hud.crosshair=true;hud.camera_blocked=true;hud.game_tick=1500;hud.camera_transition_tick=1000;ui.show_hud(true);
    for(int frame=0;frame<2;++frame){ui.update(3,hud);int bars=0;bool visible_health=false;for(const auto& quad:ui.draw_data()){if(quad.native_bar_fraction){++bars;assert(*quad.native_bar_fraction==.5f);}assert(quad.shader!="crosshair_single");if(quad.shader=="health_panel_health")visible_health=true;}assert(bars==2&&visible_health);}
    hud.game_tick=250;hud.camera_transition_tick=static_cast<std::uint32_t>(-250);ui.update(0,hud);for(const auto& quad:ui.draw_data())if(quad.native_bar_fraction)assert(*quad.native_bar_fraction==.5f);
    {
        auto frame=hud;
        frame.camera_blocked=false;
        frame.weapon_shader="weapon_panel_gun_pistol_cz75";
        frame.weapon_name="CZ75";
        frame.damage_direction=2;
        for(auto [w,h]:{std::pair{640,480},{1024,768},{320,200},{1281,721},{1280,1024},{1280,800},
                        {1920,1080},{2520,1080},{3840,1080},{720,720},{540,960},{320,16384},{16384,200}}){
            ui.set_drawable_size(w,h);
            ui.set_display_width(w);
            ui.update(0,frame);
            const float scale=std::min(w/1024.f,h/768.f);
            bool health=false,icon=false,center=false,damage=false;
            for(const auto& q:ui.draw_data()){
                const auto r=q.rect;
                const float x=r.x*w/1024,y=r.y*h/768,width=r.width*w/1024,height=r.height*h/768;
                if(q.shader=="health_panel_health"){
                    assert(q.full_viewport&&std::abs(w-x-84*scale)<.01f&&std::abs(h-y-height-25*scale)<.01f);
                    assert(std::abs(width-64*scale)<.01f&&std::abs(height-96*scale)<.01f);
                    health=true;
                }else if(q.shader==frame.weapon_shader){
                    assert(q.full_viewport&&x>=0&&x+width<=512*scale&&y>=h-260*scale&&y+height<=h+.01f);
                    icon=true;
                }else if(q.shader=="crosshair_single"){
                    assert(q.full_viewport&&std::abs(width-height)<.01f&&std::abs(2*x+width-w)<.01f&&std::abs(2*y+height-h)<.01f);
                    assert(std::abs(width-w/160.f)<.01f);
                    center=true;
                }else if(q.shader=="take_hit_right"){
                    assert(q.full_viewport&&r.width==1024&&r.height==768);
                    damage=true;
                }
            }
            assert(health&&icon&&center&&damage);
        }
        for(int window_width:{1024,1920,3840}){
            ui.set_drawable_size(window_width,window_width*9/16);
            for(int display_width:{640,1920,3840}){
                ui.set_display_width(display_width);
                ui.update(0,frame);
                const auto quads=ui.draw_data();
                const auto dot=std::find_if(quads.begin(),quads.end(),[](const auto& q){return q.shader=="crosshair_single";});
                assert(dot!=quads.end());
                const float side=dot->rect.width*window_width/1024;
                assert(std::abs(side-(display_width==640?4.f:display_width==1920?12.f:24.f))<.01f);
            }
        }
        ui.set_drawable_size(1024,768);
        ui.set_display_width(1024);
    }
    ui.set_loading("weapon_panel_gun_pistol_cz75",.5f,true);ui.update(0,hud);assert(ui.captures_input());const auto loading=ui.draw_data();assert(loading.size()==3&&loading[0].shader=="weapon_panel_gun_pistol_cz75"&&loading[1].shader=="progress_bar_transparent"&&loading[2].shader=="progress_bar");for(const auto& quad:loading)assert(!quad.full_viewport&&!quad.font_atlas);assert(loading[0].mask_legacy_margins&&loading[2].uv.width==.5f&&std::abs(loading[2].rect.width-409.6f)<.01f);
    ui.set_loading("weapon_panel_gun_pistol_cz75",.75f,true);ui.set_loading("",1,false);ui.update(0,hud);assert(!ui.captures_input());
    const auto console_count=[](const pusu::Interface& value){const auto quads=value.draw_data();return std::count_if(quads.begin(),quads.end(),[](const auto& quad){return quad.drawable_pixel_coordinates;});};
    std::string font_shader,font_metrics;
    float font_spacing{},font_sx{},font_sy{};
    {std::istringstream list(assets.text("font/fonts.lst"));std::string line,name;while(std::getline(list,line)){std::istringstream record(line);record>>std::quoted(name,'"', '\0');if(name=="notification_font"){assert(record>>std::quoted(font_shader,'"', '\0')>>std::quoted(font_metrics,'"', '\0')>>font_spacing>>font_sx>>font_sy);break;}}}
    assert(!font_shader.empty()&&font_spacing==0&&font_sx==1&&font_sy==1);
    const auto font_atlas=assets.bytes(font_shader);assert(font_atlas.size()>=18);
    const float atlas_width=font_atlas[12]+256*font_atlas[13],atlas_height=font_atlas[14]+256*font_atlas[15];
    std::array<pusu::RenderRect,256> glyphs{};float font_height{};
    {std::istringstream metrics(assets.text(font_metrics));assert(metrics>>font_height);int code;float x,y,width;while(metrics>>code>>x>>y>>width)glyphs[static_cast<unsigned char>(code)]={x,y,width,font_height};assert(metrics.eof());}
    assert(font_height==22&&glyphs['A'].width>0&&glyphs['B'].width>0&&glyphs['C'].width>0);
    const auto check_glyph=[&](const pusu::InterfaceQuad& quad,unsigned char code,float x,float y,
                               std::array<float,4> color={1,1,0,1}){
        const auto& glyph=glyphs[code];
        assert(quad.font_atlas&&quad.drawable_pixel_coordinates&&quad.full_viewport&&!quad.history_capture_visible);
        assert(quad.shader==font_shader&&quad.color==color);
        assert(quad.rect.x==x&&quad.rect.y==y&&quad.rect.width==glyph.width&&quad.rect.height==font_height-1);
        assert(quad.uv.x==glyph.x/atlas_width&&quad.uv.y==glyph.y/atlas_height&&quad.uv.width==glyph.width/atlas_width&&quad.uv.height==font_height/atlas_height);
    };
    {
        pusu::Settings console_settings;pusu::Interface console(assets,console_settings,materials);pusu::HudState frame{};
        ResourceSetCheck resources(console);
        console.update(0,frame);assert(console_count(console)==0&&!resources.observe(console));
        console.show_menu();console.show_hud(true);console.update(0,frame);assert(!resources.observe(console));
        frame.game_tick=40000;console.update(0,frame);assert(console_count(console)==0&&!resources.observe(console));
        console.console_warning("A",0);console.console_warning("B",0);
        frame.game_tick=70000;console.update(0,frame);assert(console_count(console)==2);resources.observe(console);
        const auto ordered=console.draw_data();assert(ordered.size()>2);check_glyph(ordered[0],'A',5,0);check_glyph(ordered[1],'B',5,22);
        for(std::size_t i=2;i<ordered.size();++i)assert(!ordered[i].drawable_pixel_coordinates);
        console.hide_menu();console.show_hud(false);frame.game_tick=100000;console.update(0,frame);assert(console_count(console)==2);resources.observe(console);
        frame.game_tick=200000;console.update(0,frame);
        assert(console_count(console)==2&&!resources.observe(console)); // Builds never start the lifetime.
        const auto borrowed=console.draw_data();const std::vector<pusu::InterfaceQuad> saved_quads(borrowed.begin(),borrowed.end());
        std::vector<std::string> saved_shaders;for(const auto& quad:borrowed)saved_shaders.emplace_back(quad.shader);
        console.console_warning("C",200000);console.console_presented(200000);
        assert(console.draw_data().data()==borrowed.data()&&console.draw_data().size()==borrowed.size());
        const auto same_rect=[](const auto& a,const auto& b){return a.x==b.x&&a.y==b.y&&a.width==b.width&&a.height==b.height;};
        for(std::size_t i=0;i<borrowed.size();++i){
            const auto& quad=borrowed[i];const auto& saved_quad=saved_quads[i];
            assert(same_rect(quad.rect,saved_quad.rect)&&same_rect(quad.uv,saved_quad.uv)&&quad.color==saved_quad.color);
            assert(quad.shader.data()==saved_quad.shader.data()&&quad.shader==saved_shaders[i]);
            assert(quad.rotation_degrees==saved_quad.rotation_degrees&&quad.rotation_center.x==saved_quad.rotation_center.x&&quad.rotation_center.y==saved_quad.rotation_center.y);
            assert(quad.mask_legacy_margins==saved_quad.mask_legacy_margins&&quad.full_viewport==saved_quad.full_viewport&&quad.native_bar_fraction==saved_quad.native_bar_fraction);
            assert(quad.history_capture_visible==saved_quad.history_capture_visible&&quad.drawable_pixel_coordinates==saved_quad.drawable_pixel_coordinates&&quad.font_atlas==saved_quad.font_atlas);
        }
        frame.game_tick=230000;console.update(0,frame);assert(console_count(console)==3&&!resources.observe(console));
        console.console_presented(230000);frame.game_tick=230001;console.update(0,frame);
        assert(console_count(console)==1&&!resources.observe(console));check_glyph(console.draw_data()[0],'C',5,0);
        frame.game_tick=260000;console.update(0,frame);assert(console_count(console)==1&&!resources.observe(console));
        frame.game_tick=260001;console.update(0,frame);assert(console_count(console)==0);resources.observe(console);
        frame.game_tick=300000;console.update(0,frame);assert(!resources.observe(console));
    }
    {
        pusu::Settings console_settings;pusu::Interface console(assets,console_settings,materials);pusu::HudState frame{};
        console.hide_menu();console.show_hud(false);console.console_warning("A",0);console.console_presented(0);
        frame.game_tick=40000;console.update(0,frame);assert(console_count(console)==1); // Enqueue/present without a build cannot stamp.
    }
    {
        pusu::Settings settings;pusu::Interface ui(assets,settings,materials);pusu::HudState frame{};
        ui.hide_menu();ui.show_hud(false);
        ui.checkpoint_saved();ui.console_warning("A",0);
        frame.game_tick=7000;ui.update(0,frame);ui.console_presented(frame.game_tick);
        frame.game_tick+=5000;ui.update(0,frame);
        constexpr std::string_view message="Oyun kaydedildi...";
        const auto check_line=[&](std::string_view text,std::array<float,4> color){
            float x=5;
            for(std::size_t i=0;i<text.size();++i){
                const auto code=static_cast<unsigned char>(text[i]);
                check_glyph(ui.draw_data()[i],code,x,0,color);
                x=std::trunc(x+glyphs[code].width+font_spacing);
            }
        };
        assert(console_count(ui)==std::ssize(message)+1);
        check_line(message,{1,0,0,1});
        check_glyph(ui.draw_data()[message.size()],'A',5,22);
        ++frame.game_tick;ui.update(0,frame);
        assert(console_count(ui)==1);check_glyph(ui.draw_data()[0],'A',5,0);
        ui.clear_console();ui.update(0,frame);assert(console_count(ui)==0);
        constexpr std::string_view health="Sa\xf0l\xfdk"; // CP1254
        ui.pickup_notice(health);ui.update(0,frame);ui.console_presented(frame.game_tick);
        frame.game_tick+=3000;ui.update(0,frame);
        assert(console_count(ui)==std::ssize(health));
        check_line(health,{1,1,1,1});
        ++frame.game_tick;ui.update(0,frame);assert(console_count(ui)==0);
    }
    for(const std::uint32_t first_tick:{0u,static_cast<std::uint32_t>(-100)}){
        pusu::Settings console_settings;pusu::Interface console(assets,console_settings,materials);pusu::HudState frame{};
        console.hide_menu();console.show_hud(false);console.console_warning("A",first_tick);
        frame.game_tick=first_tick;console.update(0,frame);console.console_presented(first_tick);
        frame.game_tick=first_tick+30000u;console.update(0,frame);assert(console_count(console)==1);
        frame.game_tick=first_tick+30001u;console.update(0,frame);assert(console_count(console)==0);
    }
    {
        pusu::Settings console_settings;pusu::Interface console(assets,console_settings,materials);pusu::HudState frame{};
        console.hide_menu();console.show_hud(false);console.console_warning("A",0);console.update(0,frame);assert(console_count(console)==1);
        console.set_loading("weapon_panel_gun_pistol_cz75",.5f,true);frame.game_tick=40000;console.update(0,frame);
        assert(console.draw_data().size()==3&&console_count(console)==0);console.console_presented(40000);
        console.set_loading("",1,false);frame.game_tick=80000;console.update(0,frame);assert(console_count(console)==1);
        console.console_presented(80000);frame.game_tick=110000;console.update(0,frame);assert(console_count(console)==1);
        frame.game_tick=110001;console.update(0,frame);assert(console_count(console)==0);
    }
    {
        pusu::Settings console_settings;pusu::Interface console(assets,console_settings,materials);pusu::HudState frame{};
        console.hide_menu();console.show_hud(false);console.set_drawable_size(1024,1);
        for(int i=0;i<80;++i)console.console_warning("A",0);
        frame.game_tick=100000;console.update(0,frame);assert(console_count(console)==1);console.console_presented(100000);
        console.set_drawable_size(1024,2048);frame.game_tick=130000;console.update(0,frame);
        assert(console_count(console)==80);
        for(std::size_t i=0;i<80;++i)check_glyph(console.draw_data()[i],'A',5,22*static_cast<float>(i));
        console.set_drawable_size(1024,1);frame.game_tick=130001;console.update(0,frame);assert(console_count(console)==0);
        console.set_drawable_size(1024,2048);console.update(0,frame);assert(console_count(console)==0); // Offscreen records were also stamped and expired.
    }
    {
        pusu::Settings console_settings;pusu::Interface console(assets,console_settings,materials);pusu::HudState frame{};
        console.hide_menu();console.show_hud(false);console.set_drawable_size(10000,768);
        std::string owned(300,'A');console.console_warning(owned,0);owned.assign(300,'B');console.console_warning("B",0);
        console.console_warning(std::string(1,static_cast<char>(0xfd)),0);
        frame.game_tick=50000;console.update(0,frame);assert(console_count(console)==302);
        float x=5;for(std::size_t i=0;i<300;++i){check_glyph(console.draw_data()[i],'A',x,0);x=std::trunc(x+glyphs['A'].width+font_spacing);}
        check_glyph(console.draw_data()[300],'B',5,22);check_glyph(console.draw_data()[301],0xfd,5,44);
        console.set_drawable_size(static_cast<unsigned>(2*glyphs['A'].width),22);console.update(0,frame);
        assert(console_count(console)==4);
        for(std::size_t i=0;i<3;++i)check_glyph(console.draw_data()[i],'A',5+glyphs['A'].width*static_cast<float>(i),0);
        check_glyph(console.draw_data()[3],'B',5,22); // Pen-origin clipping, no wrapping, and top==height is retained.
    }
    {
        pusu::Settings resource_settings;pusu::Interface value(assets,resource_settings,materials);pusu::HudState frame{};
        ResourceSetCheck resources(value);
        const auto rebuild=[&](float seconds=0){value.update(seconds,frame);return resources.observe(value);};
        const auto contains=[&](std::string_view shader,bool font=false){
            return resources.previous.resources.contains({std::string(shader),font,shader.find("textures")!=std::string_view::npos});
        };
        assert(!rebuild()); // Constructor already publishes its first complete draw set.
        value.hide_menu();value.show_hud(false);assert(!resources.observe(value));assert(rebuild());
        assert(resources.previous.resources.empty());assert(!rebuild());

        std::string menu_atlas;
        {std::istringstream list(assets.text("font/fonts.lst"));std::string line,name,image;while(std::getline(list,line)){std::istringstream record(line);record>>std::quoted(name,'"', '\0')>>std::quoted(image,'"', '\0');if(name=="menu_secenekler")menu_atlas=image;}}
        assert(!menu_atlas.empty());
        value.set_subtitle_text(0,"");value.set_subtitle_quad("",true);assert(!rebuild());
        value.set_subtitle_text(0,"A");assert(rebuild()&&contains(menu_atlas,true));
        value.set_subtitle_text(0,"AB");assert(!rebuild());assert(!rebuild(.051f));
        value.set_subtitle_quad("progress_bar_transparent",true);assert(!rebuild());
        assert(!contains("progress_bar_transparent")); // Stored subtitle material never emits a quad.
        value.set_fullscreen_quad(menu_atlas,true);assert(rebuild());
        assert(resources.previous.resources.size()==2&&contains(menu_atlas)&&contains(menu_atlas,true));
        value.set_subtitle_quad("",false);assert(rebuild()&&resources.previous.resources.size()==1);
        const auto material_only=resources.previous.resources;
        value.set_fullscreen_quad("",false);value.set_subtitle_quad("",true);assert(rebuild());
        assert(resources.previous.resources.size()==material_only.size()&&contains(menu_atlas,true)&&!contains(menu_atlas));
        value.set_subtitle_quad("",false);assert(rebuild()&&resources.previous.resources.empty());

        value.set_fullscreen_quad("progress_bar",true);assert(rebuild());
        const auto one_material_count=resources.previous.resources.size();
        value.set_fullscreen_quad("progress_bar_transparent",true);assert(rebuild());
        assert(resources.previous.resources.size()==one_material_count); // Same count, different identity.
        value.set_fullscreen_quad(menu_atlas,true);assert(rebuild()&&contains(menu_atlas));
        std::string case_variant=menu_atlas;assert(case_variant.starts_with("textures"));case_variant[0]='T';
        value.set_fullscreen_quad(case_variant,true);assert(rebuild()&&contains(case_variant));
        assert(std::get<2>(*resources.previous.resources.begin())==false); // Renderer context is case-sensitive.
        value.set_fullscreen_quad(menu_atlas,true);assert(rebuild()&&contains(menu_atlas));
        value.set_fullscreen_quad("",false);assert(rebuild()&&resources.previous.resources.empty());

        value.set_loading("weapon_panel_gun_pistol_cz75",0,true);assert(rebuild()&&resources.previous.resources.size()==3);
        for(float progress:{.25f,.75f,1.0f}){value.set_loading("weapon_panel_gun_pistol_cz75",progress,true);assert(!rebuild());const auto quads=value.draw_data();assert(quads.size()==3&&quads[2].uv.width==progress);}
        value.show_menu("ayarlar_goruntu");value.show_hud(true);frame.scope_visible=true;frame.notification="A";
        assert(!rebuild()); // Loading hides all changed menu/HUD resources.
        value.set_loading("progress_bar_transparent",.5f,true);assert(rebuild()&&resources.previous.resources.size()==2);
        value.set_loading("weapon_panel_gun_pistol_cz75",.5f,true);assert(rebuild()&&resources.previous.resources.size()==3);
        value.set_loading("",1,false);value.hide_menu();frame={};assert(rebuild());
        frame.health=.7f;assert(!rebuild());
        frame.health=.25f;assert(!rebuild());assert(rebuild(.5f)&&contains("health_panel_base_red"));
        frame.health=1;assert(rebuild()&&contains("health_panel_base_yellow"));
        frame.crosshair=true;frame.camera_blocked=true;assert(!rebuild()&&!contains("crosshair_single"));
        frame.camera_blocked=false;assert(rebuild()&&contains("crosshair_single"));
        frame.camera_blocked=true;assert(rebuild()&&!contains("crosshair_single"));
        frame.crosshair=false;assert(!rebuild());frame.camera_blocked=false;assert(!rebuild());
        frame.scope_visible=true;frame.crosshair=true;assert(rebuild()&&contains("scope_circle")&&!contains("crosshair_single"));
        frame.scope_angle_degrees=45;assert(!rebuild());frame.crosshair=false;assert(!rebuild());
        frame.scope_visible=false;assert(rebuild()&&!contains("scope_circle"));
        frame.damage_direction=0;assert(rebuild()&&contains("take_hit_top"));
        frame.damage_elapsed=.2f;assert(!rebuild());
        frame.damage_elapsed=.6f;assert(rebuild()&&!contains("take_hit_top"));
        frame.damage_elapsed=.1f;assert(rebuild()&&contains("take_hit_top"));
        const auto damage_count=resources.previous.resources.size();
        frame.damage_direction=1;assert(rebuild()&&contains("take_hit_bottom")&&resources.previous.resources.size()==damage_count);
        frame.damage_direction=8;assert(rebuild()&&contains("take_hit_all"));
        frame.damage_direction=9;assert(!rebuild());frame.damage_direction=10;assert(rebuild());
        frame.weapon_shader="weapon_panel_gun_pistol_cz75";frame.weapon_name="";frame.magazine=5;frame.ammunition=20;
        assert(rebuild()&&contains(frame.weapon_shader));
        frame.weapon_name="A";assert(rebuild()&&contains(menu_atlas,true));
        frame.weapon_name="AB";frame.magazine=12;frame.ammunition=99;assert(!rebuild());
        const auto weapon_count=resources.previous.resources.size();
        frame.weapon_shader="weapon_panel_gun_rifle_ak101";frame.weapon_name="AK-101";
        assert(rebuild()&&contains(frame.weapon_shader)&&resources.previous.resources.size()==weapon_count);
        value.show_panel("weapon_name",false);assert(rebuild()&&!contains(menu_atlas,true));
        value.show_panel("weapon_name",true);assert(rebuild()&&contains(menu_atlas,true));
        frame.weapon_shader="";assert(rebuild());
        frame.notification="A";assert(rebuild()&&contains(font_shader,true));
        value.console_warning("A",0);assert(!rebuild()&&console_count(value)==1);
        value.console_presented(0);frame.game_tick=30001;assert(!rebuild()&&console_count(value)==0);
        frame.notification="";assert(rebuild()&&!contains(font_shader,true));
        value.show_hud(false);assert(rebuild()&&resources.previous.resources.empty());
        value.set_fade(true,2);assert(!rebuild(1));assert(!rebuild(1)); // Empty-shader fades/bars are not resources.
        const auto state=value.snapshot();value.restore_state(state);assert(!rebuild());
        auto overlay_state=state;overlay_state.fullscreen_shader="progress_bar";overlay_state.fullscreen_visible=true;
        value.restore_state(overlay_state);assert(rebuild()&&contains("progress_bar"));
        value.restore_state(state);assert(rebuild()&&resources.previous.resources.empty());
        value.set_control_shader("frame_background_pusu","progress_bar");assert(!rebuild());
        value.set_control_shader("frame_background_pusu","menu_background_pusu");assert(!rebuild()); // Hidden-page edits do not invalidate.

        for(const auto page:{"ana_sayfa","ayarlar_goruntu","ayarlar_kontroller","ayarlar_ses","cikis_onay","emegi_gecenler","oyun_yukle","yeni_oyun_onay"}){
            value.show_menu(page);rebuild();assert(!rebuild());value.show_menu(page);assert(!rebuild());
        }
        value.show_menu("ana_sayfa");rebuild();
        value.set_text("label_versiyon","");assert(rebuild()&&!contains(menu_atlas,true));
        value.set_text("label_versiyon","A");assert(rebuild()&&contains(menu_atlas,true));
        value.set_text("label_versiyon","AB");assert(!rebuild());
        const auto menu_count=resources.previous.resources.size();
        // Mutators can replace shader-string storage backing the previous borrowed draw list.
        value.set_control_shader("frame_background_pusu","progress_bar");
        assert(rebuild()&&contains("progress_bar")&&!contains("menu_background_pusu")&&resources.previous.resources.size()==menu_count);
        value.set_control_shader("frame_background_pusu","menu_background_pusu");
        assert(rebuild()&&contains("menu_background_pusu")&&!contains("progress_bar"));
        value.set_control_enabled("ayarlar",false);assert(!rebuild());value.set_control_enabled("ayarlar",true);assert(!rebuild());
        value.show_menu("ayarlar_goruntu");rebuild();
        SDL_Event motion{};motion.type=SDL_MOUSEMOTION;
        const auto help_count=[&]{const auto quads=value.draw_data();return std::count_if(quads.begin(),quads.end(),[&](const auto& quad){return quad.font_atlas&&quad.shader==menu_atlas&&quad.rect.y==700;});};
        value.input(motion,{0,0},false);assert(!rebuild()&&help_count()==0);
        value.input(motion,{380,230},false);assert(!rebuild()&&help_count()>0);
        value.input(motion,{381,230},false);assert(!rebuild()&&help_count()>0);
        value.input(motion,{0,0},false);assert(!rebuild()&&help_count()==0);
        value.show_menu("oyun_yukle");rebuild();
        const std::array<std::string,2> labels{"A","AB"};
        value.set_save_slots(labels);assert(!rebuild());value.set_selected_item("oyun_yukle","list_oyun_yukle_checkpoint",1);assert(!rebuild());
        value.set_save_slots(std::span<const std::string>{});assert(!rebuild());
        value.hide_menu();assert(rebuild());value.show_menu("oyun_yukle");assert(rebuild());assert(!rebuild());
    }
    std::cout<<"Protected original menu/actions/bindings, subtitle/fade/console and exact UI resource-set revision closure checked\n";
}
