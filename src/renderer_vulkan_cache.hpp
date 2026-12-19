#pragma once

#include <vulkan/vulkan.h>
#include <openssl/sha.h>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32 // platform: Win32 file and folder calls
#include "platform.hpp"
#endif

namespace pusu::vk_detail {

// The file holds the driver blob followed by its SHA-256. Only the verified
// driver bytes go to Vulkan. The digest detects damage, not malicious changes.
struct PipelineCache {
    VkPipelineCache handle{};

    void initialize(VkDevice device,const VkPhysicalDeviceProperties& properties) noexcept {
        std::vector<unsigned char> blob;
        try {
#ifdef _WIN32 // platform: XDG_CACHE_HOME override or %LOCALAPPDATA%\pusu\cache
            char file[64];
            std::snprintf(file,sizeof file,"pipelines-v1-%08x-%08x.bin",properties.vendorID,properties.deviceID);
            path=platform::pusu_directory("XDG_CACHE_HOME")/file;
            blob=read_blob(properties);
#else
            const char* root=std::getenv("XDG_CACHE_HOME");
            const char* home=std::getenv("HOME");
            if(root&&*root=='/')path=root;
            else if(home&&*home=='/')path=std::filesystem::path(home)/".cache";
            if(!path.empty()) {
                char file[64];
                std::snprintf(file,sizeof file,"pipelines-v1-%08x-%08x.bin",properties.vendorID,properties.deviceID);
                path/="pusu";
                path/=file;
                blob=read_blob(properties);
            }
#endif
        } catch(...) {
            path.clear(); // In-memory caching remains useful on a read-only profile.
        }
        VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        info.initialDataSize=blob.size();
        info.pInitialData=blob.empty()?nullptr:blob.data();
        if(vkCreatePipelineCache(device,&info,nullptr,&handle)==VK_SUCCESS) {
            log(blob.empty()?"empty":"seeded",blob.size());
            return;
        }
        // A rejected seed or unsupported allocation must not prevent rendering.
        initial={};
        info.initialDataSize=0;
        info.pInitialData=nullptr;
        if(blob.empty()||vkCreatePipelineCache(device,&info,nullptr,&handle)!=VK_SUCCESS)handle=VK_NULL_HANDLE;
        log(handle?"retry-empty":"disabled",0);
    }

    void save(VkDevice device,const VkPhysicalDeviceProperties& properties) const noexcept {
        if(!handle||path.empty())return;
        try {
            std::size_t size{};
            if(vkGetPipelineCacheData(device,handle,&size,nullptr)!=VK_SUCCESS||
               size<sizeof(VkPipelineCacheHeaderVersionOne)||size>limit)return;
            std::vector<unsigned char> blob(size+initial.size());
            if(vkGetPipelineCacheData(device,handle,&size,blob.data())!=VK_SUCCESS||
               !compatible(blob.data(),size,properties))return;
            auto* digest=blob.data()+size;
            if(!SHA256(blob.data(),size,digest))return;
            if(!std::memcmp(digest,initial.data(),initial.size())) {
                log("unchanged",size);
                return;
            }
            std::filesystem::create_directories(path.parent_path());
#ifdef _WIN32 // platform: temporary + flush + MoveFileExW
            platform::replace_file(path,std::string_view(reinterpret_cast<const char*>(blob.data()),blob.size()));
            log("saved",size);
#else
            auto temporary=path.string()+".XXXXXX";
            const int fd=::mkstemp(temporary.data());
            if(fd<0)return;
            const auto bytes=size+initial.size();
            const auto written=::write(fd,blob.data(),bytes);
            if(::close(fd)!=0||written!=static_cast<ssize_t>(bytes)||::rename(temporary.c_str(),path.c_str())!=0)
                ::unlink(temporary.c_str());
            else log("saved",size);
#endif
        } catch(...) {
            // Optional persistence must not interrupt device teardown.
        }
    }

private:
    static constexpr std::size_t limit=64u<<20;
    std::filesystem::path path;
    std::array<unsigned char,SHA256_DIGEST_LENGTH> initial{};

    static void log(const char* action,std::size_t bytes) {
        const char* trace=std::getenv("PUSU_VULKAN_CACHE_LOG");
        if(trace&&!std::strcmp(trace,"1"))std::fprintf(stderr,"Vulkan pipeline cache %s %zu\n",action,bytes);
    }
    static bool compatible(const unsigned char* data,std::size_t size,const VkPhysicalDeviceProperties& p) {
        VkPipelineCacheHeaderVersionOne header{};
        if(size<sizeof header)return false;
        std::memcpy(&header,data,sizeof header);
        return header.headerSize==sizeof header&&header.headerVersion==VK_PIPELINE_CACHE_HEADER_VERSION_ONE&&
            header.vendorID==p.vendorID&&header.deviceID==p.deviceID&&
            !std::memcmp(header.pipelineCacheUUID,p.pipelineCacheUUID,VK_UUID_SIZE);
    }
    std::vector<unsigned char> read_blob(const VkPhysicalDeviceProperties& properties) {
#ifdef _WIN32 // platform: whole-file read without links
        std::vector<unsigned char> bytes;
        switch(platform::read_file(path,limit+initial.size(),bytes)) {
        case platform::ReadResult::missing: return {};
        case platform::ReadResult::not_regular: path.clear(); return {};
        case platform::ReadResult::too_large: return {};
        case platform::ReadResult::ok: break;
        }
        if(bytes.size()<sizeof(VkPipelineCacheHeaderVersionOne)+initial.size())return {};
        decltype(initial) stored{},digest{};
        std::memcpy(stored.data(),bytes.data()+bytes.size()-stored.size(),stored.size());
        bytes.resize(bytes.size()-stored.size());
        if(!compatible(bytes.data(),bytes.size(),properties)||
           !SHA256(bytes.data(),bytes.size(),digest.data())||digest!=stored)return {};
        initial=digest;
        return bytes;
#else
        const int fd=::open(path.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
        if(fd<0) {
            if(errno!=ENOENT)path.clear();
            return {};
        }
        auto close=[](FILE* f){std::fclose(f);};
        std::unique_ptr<FILE,decltype(close)> in(::fdopen(fd,"rb"),close);
        if(!in){::close(fd);return {};}
        struct stat st{};
        if(::fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=::geteuid()||(st.st_mode&0022)) {
            path.clear();
            return {};
        }
        if(st.st_size<static_cast<off_t>(sizeof(VkPipelineCacheHeaderVersionOne)+initial.size())||
           st.st_size>static_cast<off_t>(limit+initial.size()))return {};
        std::vector<unsigned char> blob(static_cast<std::size_t>(st.st_size)-initial.size());
        decltype(initial) stored{},digest{};
        if(std::fread(blob.data(),1,blob.size(),in.get())!=blob.size()||
           std::fread(stored.data(),1,stored.size(),in.get())!=stored.size()||
           !compatible(blob.data(),blob.size(),properties)||
           !SHA256(blob.data(),blob.size(),digest.data())||digest!=stored)return {};
        initial=digest;
        return blob;
#endif
    }
};
} // namespace pusu::vk_detail
