// AddressSanitizer manual poisoning for mem/'s own allocators.
// Compiles to no-ops when AddressSanitizer is not active.
#ifndef CELIX_MEM_ASAN_INTERNAL_H
#define CELIX_MEM_ASAN_INTERNAL_H

#ifdef __SANITIZE_ADDRESS__
#define CELIX_MEM_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define CELIX_MEM_ASAN 1
#else
#define CELIX_MEM_ASAN 0
#endif
#else
#define CELIX_MEM_ASAN 0
#endif

#if CELIX_MEM_ASAN
#include <sanitizer/asan_interface.h>
#define MEM_ASAN_POISON(addr, size) ASAN_POISON_MEMORY_REGION((addr), (size))
#define MEM_ASAN_UNPOISON(addr, size) ASAN_UNPOISON_MEMORY_REGION((addr), (size))
#else
#define MEM_ASAN_POISON(addr, size)                                            \
    do {                                                                       \
        (void)(addr);                                                          \
        (void)(size);                                                          \
    } while (0)
#define MEM_ASAN_UNPOISON(addr, size)                                          \
    do {                                                                       \
        (void)(addr);                                                          \
        (void)(size);                                                          \
    } while (0)
#endif

#endif
