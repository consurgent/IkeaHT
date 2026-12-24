// Copyright 2026 Ashton Six
// SPDX-License-Identifier: Apache-2.0
#pragma once

// MSVC reports its actual dialect in _MSVC_LANG even without /Zc:__cplusplus.
#if __cplusplus >= 202002L || (defined(_MSVC_LANG) && _MSVC_LANG >= 202002L)
#define IKEAHT_CXX20 1
#else
#define IKEAHT_CXX20 0
#endif

// GCC 10+ accepts these attributes in strict C++17. They improve the
// scalar submission loop on GCC 15. GCC 9 ignores them on blocks and
// Clang diagnoses them as C++20 extensions.
#if IKEAHT_CXX20 || (defined(__GNUC__) && __GNUC__ >= 10 && !defined(__clang__))
#define IKEAHT_IF_LIKELY(x) if (x) [[likely]]
#define IKEAHT_IF_UNLIKELY(x) if (x) [[unlikely]]
#elif defined(__GNUC__) || defined(__clang__)
#define IKEAHT_IF_LIKELY(x) if (__builtin_expect(bool(x), 1))
#define IKEAHT_IF_UNLIKELY(x) if (__builtin_expect(bool(x), 0))
#else
#define IKEAHT_IF_LIKELY(x) if (x)
#define IKEAHT_IF_UNLIKELY(x) if (x)
#endif
