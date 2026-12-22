/* Link stub for tests over the real sio.c; see latency_ring_stub.c. */
#include <stdint.h>

uint8_t psx_host_read_byte(uint32_t addr);
uint8_t psx_host_read_byte(uint32_t addr) { (void)addr; return 0; }
