#ifndef PSX_EXECUTION_COUNTS_H
#define PSX_EXECUTION_COUNTS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Host-lifetime accounting, outside simulation and snapshot state. Native
 * CFG spans are accounted at entry; full-function bodies at instruction
 * dispatch. Coverage misses are included in interpreted instructions. */
void psx_native_instruction_count_add(uint32_t count);
void psx_interpreted_instruction_count_add(uint32_t count);
/* Dirty-RAM retirement is included through its existing counter; this records
 * coverage separately and performs the QA check before interpreting a PC. */
void psx_interpreted_instruction_check(uint32_t pc);
void psx_execution_counts(uint64_t *native_count, uint64_t *interpreted,
                          uint64_t *missed);
#ifdef __cplusplus
}
#endif
#endif
