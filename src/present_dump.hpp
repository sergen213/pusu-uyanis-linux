#pragma once
#include <cstddef>
#include <cstdint>

namespace pusu {
// Diagnostic only: PUSU_PRESENT_DUMP=<file> appends a small RGB thumbnail of every image the
// renderer hands to the window system (loading pictures, game frames, generated frames), and a
// PUSU_LOADING_LOG line with its sequence number and mean luminance. Record: "PDMP", u32 seq,
// u32 kind, u32 width, u32 height, then width*height RGB bytes, rows top-down.
enum class PresentKind : std::uint32_t { loading, native, generated };
inline constexpr std::uint32_t present_dump_width=320, present_dump_height=180;
bool present_dump_enabled() noexcept;
std::uint32_t present_dump_next() noexcept;
void present_dump_write(std::uint32_t seq,PresentKind kind,const std::uint8_t* rgba,std::size_t row_pitch,bool bottom_up);
}
