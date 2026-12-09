#ifndef PSX_DIAGNOSTICS_POLICY_H
#define PSX_DIAGNOSTICS_POLICY_H

/* Runtime targets set this from player/development build mode, independently
 * of the optional TCP listener and the compiler's optimization level. */
#ifndef PSX_HAS_DIAGNOSTIC_RINGS
#if defined(PSX_NO_DEBUG_TOOLS) || defined(PSX_PACKAGED_PLAYER)
#define PSX_HAS_DIAGNOSTIC_RINGS 0
#else
#define PSX_HAS_DIAGNOSTIC_RINGS 1
#endif
#endif

#if PSX_HAS_DIAGNOSTIC_RINGS
#define PSX_DIAGNOSTIC_LOG(...) fprintf(stderr, __VA_ARGS__)
#define PSX_DIAGNOSTIC_FLUSH() fflush(stderr)
#else
#define PSX_DIAGNOSTIC_LOG(...) ((void)0)
#define PSX_DIAGNOSTIC_FLUSH() ((void)0)
#endif

#endif
