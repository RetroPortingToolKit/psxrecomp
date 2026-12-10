#ifndef PSX_DIAGNOSTICS_POLICY_H
#define PSX_DIAGNOSTICS_POLICY_H

/* Runtime targets set this from player/development build mode, independently
 * of the optional TCP listener and the compiler's optimization level: on in
 * development modes, off in player (PSX_BUILD_MODE=release) builds unless the
 * title opts in with build.release_diag_rings. Other targets (tools, tests,
 * the reference oracle) are development code and keep the rings. */
#ifndef PSX_HAS_DIAGNOSTIC_RINGS
#if defined(PSX_PACKAGED_PLAYER)
#define PSX_HAS_DIAGNOSTIC_RINGS 0
#else
#define PSX_HAS_DIAGNOSTIC_RINGS 1
#endif
#endif

/* Capacity of a diagnostic ring's storage: the full capacity when rings are
 * compiled in, one inert slot otherwise (C needs a non-zero array bound).
 * Writers test PSX_HAS_DIAGNOSTIC_RINGS first, so a player build neither
 * records into nor touches the slot. */
#define PSX_DIAGNOSTIC_RING_CAP(n) (PSX_HAS_DIAGNOSTIC_RINGS ? (n) : 1)

/* The answer every history query gives when rings are compiled out. */
#define PSX_DIAGNOSTICS_UNAVAILABLE "diagnostic histories are unavailable in player builds"

#if PSX_HAS_DIAGNOSTIC_RINGS
#define PSX_DIAGNOSTIC_LOG(...) fprintf(stderr, __VA_ARGS__)
#define PSX_DIAGNOSTIC_FLUSH() fflush(stderr)
#else
#define PSX_DIAGNOSTIC_LOG(...) ((void)0)
#define PSX_DIAGNOSTIC_FLUSH() ((void)0)
#endif

#endif
