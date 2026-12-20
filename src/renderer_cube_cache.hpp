#pragma once

#include "assets.hpp"
#include <memory>
#include <thread>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <unistd.h>

namespace pusu {
class AssetStore;
class CubeCacheValidationError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
struct CubeCacheEntry { Vec3 center;std::uint32_t offset; };
struct CubeCache { std::vector<CubeCacheEntry> entries;std::vector<std::uint8_t> rgb; };
std::uint32_t cube_read_word(std::span<const std::uint8_t>,std::size_t offset);
std::vector<CubeCacheEntry> cube_cache_entries(std::span<const std::uint8_t>);
int cube_cache_quality(std::string_view marker);
std::optional<CubeCache> read_cube_cache(AssetStore&,std::string_view cache_base,int reflection_divisor);
std::uint32_t cube_cache_offset(const CubeCache&,Vec3 center);
void validate_cube_cache_geometry(const CubeCache&);
std::size_t cube_cache_region_bytes(const CubeCache&,std::uint32_t offset);
std::span<const std::uint8_t> cube_cache_faces_at_offset(const CubeCache&,std::uint32_t offset,int side);
std::span<const std::uint8_t> cube_cache_faces(const CubeCache&,Vec3 center,int side);
std::span<const std::uint8_t> compatible_cube_faces(const CubeCache&,Vec3 center,int side);
std::span<const std::uint8_t> owned_cube_cache_faces(const CubeCache&,std::size_t index,Vec3 center,int side);
// Identity of a six-face RGB payload (FNV-1a 64 over the bytes; never 0).
std::uint64_t cube_faces_signature(std::span<const std::uint8_t> rgb) noexcept;
namespace cube_cache_detail {
struct Fd {
    int value{-1};
    Fd() = default;
    explicit Fd(int fd):value(fd) {}
    ~Fd() noexcept { if(value>=0)::close(value); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept:value(std::exchange(other.value,-1)) {}
    Fd& operator=(Fd&& other) noexcept {
        if(this!=&other){if(value>=0)::close(value);value=std::exchange(other.value,-1);}return *this;
    }
};
}
class CubeCacheOutput {
public:
    ~CubeCacheOutput() noexcept;
    CubeCacheOutput(const CubeCacheOutput&) = delete;
    CubeCacheOutput& operator=(const CubeCacheOutput&) = delete;
    CubeCacheOutput(CubeCacheOutput&&) noexcept;
    CubeCacheOutput& operator=(CubeCacheOutput&&) = delete;
    void begin_cube(Vec3 center);
    void face(std::span<const std::uint8_t> rgb);
    void copy_faces(std::span<const std::uint8_t> rgb);
    void commit(int divisor);
private:
    friend class PrivateCubeCache;
#ifdef _WIN32 // platform: folder paths instead of directory descriptors (renderer_cube_cache_win32.cpp)
    CubeCacheOutput(std::filesystem::path parent,cube_cache_detail::Fd lock,
                    const std::string& leaf_name,std::string_view basename);
    std::filesystem::path parent_path_,final_path_,stage_path_;
#else
    CubeCacheOutput(cube_cache_detail::Fd parent,cube_cache_detail::Fd lock,
                    const std::string& leaf_name,std::string_view basename);
#endif
    cube_cache_detail::Fd parent_,lock_,final_,stage_;
    std::array<cube_cache_detail::Fd,3> files_;
    std::string pending_;
    std::array<std::string,3> names_;
    std::uint64_t offset_{},info_size_{};
    std::size_t face_size_{};
    unsigned faces_{};
    bool has_cube_{},stage_owned_{},committed_{};
    void require_open() const;
    void write_record(std::array<std::uint32_t,4> words);
    void cleanup() noexcept;
};
class PrivateCubeCache {
public:
    PrivateCubeCache(std::filesystem::path cache_root,std::string_view normalized_extensionless_bsp,std::string_view shape);
    PrivateCubeCache(const PrivateCubeCache&) = delete;
    PrivateCubeCache& operator=(const PrivateCubeCache&) = delete;
    PrivateCubeCache(PrivateCubeCache&&) = default;
    PrivateCubeCache& operator=(PrivateCubeCache&&) = default;
    std::optional<CubeCache> read_registry(int divisor,std::span<const std::pair<Vec3,int>> registry);
    CubeCacheOutput begin_output();
    static constexpr int cube_cache_slots=4;
private:
    std::optional<CubeCache> read(int reflection_divisor);
    void select_slot(int slot);
    std::filesystem::path root_,level_,dir_;
    std::string leaf_name_,basename_,slot_base_;
#ifdef _WIN32 // platform: folder paths instead of directory descriptors (renderer_cube_cache_win32.cpp)
    std::filesystem::path open_parent(bool create) const;
    cube_cache_detail::Fd open_lock(const std::filesystem::path& parent,bool create,bool* created=nullptr) const;
#else
    cube_cache_detail::Fd open_parent(bool create) const;
    cube_cache_detail::Fd open_lock(int parent,bool create,bool* created=nullptr) const;
#endif
};
// Writes captured registries to the private cache on a background thread. Making a publication
// durable takes several fsyncs (seconds on a spinning disk) and must not hold the loading screen
// or the first frame. Publications are written one after another in capture order; the
// destructor waits for the last (and so all) of them.
class CubeCachePublisher {
public:
    struct Record { Vec3 center; std::vector<std::uint8_t> rgb; };
    CubeCachePublisher() = default;
    CubeCachePublisher(const CubeCachePublisher&) = delete;
    CubeCachePublisher& operator=(const CubeCachePublisher&) = delete;
    ~CubeCachePublisher();
    void publish(PrivateCubeCache cache,std::vector<Record> records,int divisor);
    void wait() noexcept;
private:
    std::thread worker_;
};
} // namespace pusu
