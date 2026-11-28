#pragma once

#if defined( __cplusplus ) && defined( LPP_ENABLED ) && ! defined( LXX_NO_AUTOINIT ) && ( ( defined( _MSVC_LANG ) && _MSVC_LANG >= 201703L ) || __cplusplus >= 201703L )

namespace lxx {
bool autoInit() noexcept;
namespace detail {
//! One object for the whole program (an inline variable): the first translation unit initialized creates the default agent, unless LXX_NO_AUTOINIT is defined.
inline const bool autoInitialized = ::lxx::autoInit();
}
}

#endif
