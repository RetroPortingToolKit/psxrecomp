/* Shared by the CD controller tests that #include "../src/cdrom.c": let a
 * command written to 0x1F801801 finish its controller latency and run, the way
 * cdrom_advance() picks it up at its deadline, without moving the drive or the
 * other device deadlines. A command queued behind an unacknowledged INT stays
 * queued, as on hardware. */
#ifndef CDROM_TEST_LATENCY_H
#define CDROM_TEST_LATENCY_H
static void finish_command_latency(void) {
    if (!queued_cmd.pending || irq_flag != 0) return;
    if (psx_cycle_count < queued_run_due()) psx_cycle_count = queued_run_due();
    try_execute_queued_command();
}
#endif
