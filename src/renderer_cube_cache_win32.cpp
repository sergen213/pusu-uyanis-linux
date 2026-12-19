// Windows version of the private cubemap cache transactions in renderer_cube_cache.cpp. Same on-disk layout and
// ownership rules; folder paths replace directory descriptors, a LockFileEx lock file replaces flock, and
// MoveFileExW publishes the staged files (closed first: Windows cannot rename files that are still open).
#include "renderer_cube_cache.hpp"
#include "platform.hpp"
#include "resources.hpp"

#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <iostream>
#include <system_error>

namespace pusu {
using CubeCacheFd=cube_cache_detail::Fd;
namespace {
namespace fs = std::filesystem;
constexpr std::string_view cube_cache_owner = "Pusu native owned cubemap cache 1\n";
[[noreturn]] void cube_cache_io(std::string_view operation) {
    throw std::system_error(errno,std::generic_category(),std::string(operation));
}
[[noreturn]] void cube_cache_win32(std::string_view operation) {
    throw std::system_error(int(GetLastError()),std::system_category(),std::string(operation));
}
void cube_cache_write(int fd,std::string_view text) {
    while(!text.empty()){
        const int count=::_write(fd,text.data(),unsigned(std::min<std::size_t>(text.size(),1u<<30)));
        if(count<0)cube_cache_io("write private cubemap cache");
        if(!count)throw std::runtime_error("Private cubemap cache write made no progress");
        text.remove_prefix(std::size_t(count));
    }
}
bool cube_cache_component(std::string_view name) {
    if(name.empty()||name=="."||name==".."||name.ends_with(".lock")||name.ends_with(".pending"))return false;
    return std::all_of(name.begin(),name.end(),[](unsigned char c){
        return (c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.';
    });
}
std::array<std::string,3> cube_cache_names(std::string_view basename) {
    return {std::string(basename),std::string(basename)+"_info.txt",std::string(basename)+".txt"};
}
// Existing plain folder (no link), created when asked; false when absent and not created.
bool cube_cache_directory(const fs::path& path,bool create) {
    if(platform::is_plain_directory(path))return true;
    std::error_code error;
    if(fs::exists(fs::symlink_status(path,error)))
        throw std::runtime_error("Private cubemap cache folder is not a plain folder: "+path.string());
    if(!create)return false;
    if(!CreateDirectoryW(path.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)
        cube_cache_win32("create private cubemap directory");
    if(!platform::is_plain_directory(path))throw std::runtime_error("Private cubemap cache folder is not a plain folder");
    return true;
}
template<class Visit> void cube_cache_visit(const fs::path& directory,Visit visit) {
    std::size_t count=0;
    for(const auto& entry:fs::directory_iterator(directory)){
        if(++count>65536)throw std::runtime_error("Private cubemap state directory exceeds its entry bound");
        visit(entry.path().filename().string(),entry.path());
    }
}
void cube_cache_check_stamp(int fd) {
    if(::_lseeki64(fd,0,SEEK_END)!=std::int64_t(cube_cache_owner.size()))
        throw std::runtime_error("Private cubemap cache lock has no valid ownership stamp");
    std::array<char,64> bytes{};
    if(::_lseeki64(fd,0,SEEK_SET)!=0)cube_cache_io("read private cubemap ownership stamp");
    const int count=::_read(fd,bytes.data(),unsigned(cube_cache_owner.size()));
    if(count<0)cube_cache_io("read private cubemap ownership stamp");
    if(std::string_view(bytes.data(),std::size_t(count))!=cube_cache_owner)
        throw std::runtime_error("Private cubemap cache lock has a foreign ownership stamp");
}
void cube_cache_single_directory(const fs::path& directory,std::string_view allowed) {
    cube_cache_visit(directory,[&](const std::string& name,const fs::path& path){
        if(name!=allowed||!platform::is_plain_directory(path))
            throw std::runtime_error("Unexpected entry in private cubemap cache root: "+name);
    });
}
void cube_cache_state_directory(const fs::path& directory) {
    cube_cache_visit(directory,[&](const std::string& name,const fs::path& path){
        if(platform::is_plain_directory(path)){
            if(name.ends_with(".pending")){
                const std::string base=name.substr(0,name.size()-8);
                if(!cube_cache_component(base)||!platform::is_plain_file(directory/(base+".lock")))
                    throw std::runtime_error("Unowned pending private cubemap cache directory");
            }else if(!cube_cache_component(name))throw std::runtime_error("Unexpected private cubemap state directory");
            return;
        }
        if(!name.ends_with(".lock")||!cube_cache_component(name.substr(0,name.size()-5))||!platform::is_plain_file(path))
            throw std::runtime_error("Unexpected private cubemap state entry: "+name);
        CubeCacheFd lock(platform::open_file(path,_O_RDONLY));
        if(lock.value<0)cube_cache_io("open private cubemap ownership lock");
        if(!platform::try_lock(lock.value,false))return;
        cube_cache_check_stamp(lock.value);
    });
}
unsigned cube_cache_leaf(const fs::path& directory,const std::array<std::string,3>& names) {
    unsigned present=0;
    cube_cache_visit(directory,[&](const std::string& name,const fs::path& path){
        auto found=std::find(names.begin(),names.end(),name);
        if(found==names.end()||!platform::is_plain_file(path))
            throw std::runtime_error("Unexpected entry in owned private cubemap leaf: "+name);
        present|=1u<<std::size_t(found-names.begin());
    });return present;
}
void cube_cache_remove_stage(const fs::path& stage,const std::array<std::string,3>& files) {
    cube_cache_leaf(stage,files);
    for(const auto& file:files)
        if(!DeleteFileW((stage/file).c_str())&&GetLastError()!=ERROR_FILE_NOT_FOUND)
            cube_cache_win32("remove owned private cubemap staging file");
    if(!RemoveDirectoryW(stage.c_str()))cube_cache_win32("remove owned private cubemap staging directory");
}
}
CubeCacheOutput::CubeCacheOutput(fs::path parent,CubeCacheFd lock,const std::string& leaf_name,std::string_view basename):
        lock_(std::move(lock)),pending_(leaf_name+".pending"),names_(cube_cache_names(basename)) {
        parent_path_=std::move(parent);final_path_=parent_path_/leaf_name;stage_path_=parent_path_/pending_;
        cube_cache_directory(final_path_,true);
        cube_cache_leaf(final_path_,names_);
        if(cube_cache_directory(stage_path_,false)){
            std::cerr<<"Discarding stale owned private cubemap staging directory: "<<pending_<<'\n';
            cube_cache_remove_stage(stage_path_,names_);
        }
        cube_cache_directory(stage_path_,true);stage_owned_=true;
        try{
            for(unsigned i=0;i<files_.size();++i){
                files_[i]=CubeCacheFd(platform::open_file(stage_path_/names_[i],_O_WRONLY|_O_CREAT|_O_EXCL));
                if(files_[i].value<0)cube_cache_io("create private cubemap staging file");
            }
        }catch(...){cleanup();throw;}
    }
CubeCacheOutput::~CubeCacheOutput() noexcept { cleanup(); }
CubeCacheOutput::CubeCacheOutput(CubeCacheOutput&& other) noexcept:
        parent_path_(std::move(other.parent_path_)),final_path_(std::move(other.final_path_)),
        stage_path_(std::move(other.stage_path_)),parent_(std::move(other.parent_)),lock_(std::move(other.lock_)),
        final_(std::move(other.final_)),stage_(std::move(other.stage_)),files_(std::move(other.files_)),
        pending_(std::move(other.pending_)),names_(std::move(other.names_)),offset_(other.offset_),
        info_size_(other.info_size_),face_size_(other.face_size_),faces_(other.faces_),
        has_cube_(other.has_cube_),stage_owned_(std::exchange(other.stage_owned_,false)),committed_(other.committed_) {}
void CubeCacheOutput::commit(int divisor) {
        require_open();
        if(divisor<=0||(has_cube_&&faces_!=6))throw std::runtime_error("Cannot commit incomplete private cubemap output");
        write_record({99999999,99999999,99999999,99999999});
        std::array<char,32> decimal{};auto result=std::to_chars(decimal.data(),decimal.data()+decimal.size(),divisor);
        if(result.ec!=std::errc{})throw std::runtime_error("Cannot encode private cubemap quality");
        cube_cache_write(files_[2].value,std::string_view(decimal.data(),std::size_t(result.ptr-decimal.data())));
        for(auto& file:files_){platform::sync(file.value);file=CubeCacheFd();}
        // The original quality file is the commit marker; readers hold the same lock.
        cube_cache_leaf(final_path_,names_);
        if(!DeleteFileW((final_path_/names_[2]).c_str())&&GetLastError()!=ERROR_FILE_NOT_FOUND)
            cube_cache_win32("invalidate private cubemap quality marker");
        for(const auto& name:names_)
            if(!MoveFileExW((stage_path_/name).c_str(),(final_path_/name).c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
                cube_cache_win32("publish private cubemap cache file");
        committed_=true;
        cube_cache_remove_stage(stage_path_,names_);stage_owned_=false;
    }
void CubeCacheOutput::cleanup() noexcept {
        if(!stage_owned_)return;
        try{
            for(auto& file:files_)file=CubeCacheFd();
            cube_cache_remove_stage(stage_path_,names_);stage_owned_=false;
        }catch(const std::exception& error){::fprintf(stderr,"Private cubemap staging cleanup refused: %s\n",error.what());}
    }
std::optional<CubeCache> PrivateCubeCache::read(int reflection_divisor) {
        const auto parent=open_parent(false);if(parent.empty())return std::nullopt;
        auto lock=open_lock(parent,false);
        if(lock.value<0)return std::nullopt;
        if(!platform::try_lock(lock.value,false)){
            std::cerr<<"Private cubemap cache is busy: "<<dir_<<'\n';return std::nullopt;
        }
        cube_cache_check_stamp(lock.value);
        if(!cube_cache_directory(parent/leaf_name_,false))return std::nullopt;
        if(cube_cache_leaf(parent/leaf_name_,cube_cache_names(basename_))!=7){
            std::cerr<<"Incomplete owned private cubemap cache will be regenerated: "<<dir_<<'\n';return std::nullopt;
        }
        AssetStore assets(dir_);
        try{return read_cube_cache(assets,basename_,reflection_divisor);}
        catch(const CubeCacheValidationError& error){
            std::cerr<<"Malformed owned private cubemap cache will be regenerated: "<<dir_<<": "<<error.what()<<'\n';
            return std::nullopt;
        }
    }
CubeCacheOutput PrivateCubeCache::begin_output() {
        bool created=false;
        const auto parent=open_parent(true);auto lock=open_lock(parent,true,&created);
        if(!platform::try_lock(lock.value,true))throw std::runtime_error("Private cubemap cache is locked by another process");
        if(created){cube_cache_write(lock.value,cube_cache_owner);platform::sync(lock.value);}
        cube_cache_check_stamp(lock.value);
        platform::touch(lock.value); // Most recently used: the next new registry evicts another slot.
        return CubeCacheOutput(parent,std::move(lock),leaf_name_,basename_);
    }
fs::path PrivateCubeCache::open_parent(bool create) const {
        if(create)fs::create_directories(root_);
        if(!platform::is_plain_directory(root_)){
            if(!create&&!fs::exists(root_))return {};
            throw std::runtime_error("Private cubemap cache root is not a plain folder");
        }
        fs::path current=root_/"textures";
        if(!cube_cache_directory(current,create))return {};
        cube_cache_single_directory(current,"cubemaps");
        current/="cubemaps";
        if(!cube_cache_directory(current,create))return {};
        cube_cache_state_directory(current);
        for(const auto& part:level_.parent_path()){
            current/=part;
            if(!cube_cache_directory(current,create))return {};
            cube_cache_state_directory(current);
        }return current;
    }
CubeCacheFd PrivateCubeCache::open_lock(const fs::path& parent,bool create,bool* created) const {
        const auto path=parent/(leaf_name_+".lock");
        if(platform::is_plain_file(path)){
            CubeCacheFd lock(platform::open_file(path,_O_RDWR));
            if(lock.value<0)cube_cache_io("open private cubemap ownership lock");
            return lock;
        }
        std::error_code error;
        if(fs::exists(fs::symlink_status(path,error)))throw std::runtime_error("Private cubemap cache lock is not a plain file");
        for(const auto& candidate:{leaf_name_,leaf_name_+".pending"})
            if(fs::exists(fs::symlink_status(parent/candidate,error)))
                throw std::runtime_error("Refusing to adopt an unstamped private cubemap cache directory: "+candidate);
        if(!create)return {};
        CubeCacheFd lock(platform::open_file(path,_O_RDWR|_O_CREAT|_O_EXCL));
        if(lock.value<0)cube_cache_io("create private cubemap ownership lock");
        if(created)*created=true;
        return lock;
    }
} // namespace pusu
