#pragma once

#include <cstdint>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace mojorecomp::host {

constexpr uint32_t ByteSwap32(uint32_t value) noexcept
{
#if defined(_MSC_VER)
    return _byteswap_ulong(value);
#else
    return __builtin_bswap32(value);
#endif
}

} // namespace mojorecomp::host
