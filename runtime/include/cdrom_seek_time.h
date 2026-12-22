/* How long the drive needs to bring the pickup to a sector.
 *
 * Every constant below comes from public hardware documentation or a published
 * hardware log. docs/CD_SEEK_TIME.md names the source of each one, shows the
 * arithmetic, and lists what no public source gives and what is assumed
 * instead. Integers only: every host and netplay peer gets the same value. */
#ifndef CDROM_SEEK_TIME_H
#define CDROM_SEEK_TIME_H

#include <stdint.h>

/* The spiral: 1.6 um pitch, sector 0 at 25 mm, 1.2 m/s, 75 sectors a second.
 * One sector sweeps 1.2e9 / 75 * 1600 / pi square nanometres of radius^2. */
#define CDROM_SPIRAL_INNER_NM     25000000ull
#define CDROM_SPIRAL_NM2_SECTOR   8148733086ull

/* Up to half a millimetre the lens moves alone. */
#define CDROM_LENS_REACH_NM       500000
#define CDROM_LENS_SEEK_1X        337973
#define CDROM_LENS_SEEK_2X        642956

/* Further, the sled moves: 0.34 s for a third of its stroke, 0.53 s for all
 * of it. The stroke is the 33 mm that hold data. */
#define CDROM_SLED_THIRD_NM       11000000
#define CDROM_SLED_FULL_NM        33000000
#define CDROM_SLED_THIRD_CYCLES   11515392   /* 340 ms */
#define CDROM_SLED_FULL_CYCLES    17950464   /* 530 ms */

/* A stopped disc comes up to speed in the time it takes to stop. */
#define CDROM_SPIN_UP_1X          0x0D38ACA
#define CDROM_SPIN_UP_2X          0x18A6076

/* Distance of a sector from the middle of the disc. */
static inline int64_t cdrom_sector_radius_nm(int64_t lba) {
    /* The lead-in lies inside sector 0; its first sectors count as sector 0. */
    const uint64_t area = CDROM_SPIRAL_INNER_NM * CDROM_SPIRAL_INNER_NM +
        CDROM_SPIRAL_NM2_SECTOR * (uint64_t)(lba > 0 ? lba : 0);
    uint64_t root = 0;
    for (uint64_t bit = 1ull << 26; bit; bit >>= 1)
        if ((root + bit) * (root + bit) <= area) root += bit;
    return (int64_t)root;
}

/* CPU cycles from the command to the pickup reading at `to`. A running drive
 * that is already there (not paused) needs none. */
static inline int64_t cdrom_seek_time(int64_t from, int64_t to, int motor_on,
                                      int paused, int double_speed) {
    int64_t cycles = 0;
    if (!motor_on) {
        cycles = double_speed ? CDROM_SPIN_UP_2X : CDROM_SPIN_UP_1X;
        from = 0;   /* Stop takes the pickup to the start of the first track */
        paused = 1;
    }
    if (from == to && !paused) return cycles;
    int64_t nm = cdrom_sector_radius_nm(to) - cdrom_sector_radius_nm(from);
    if (nm < 0) nm = -nm;
    if (nm <= CDROM_LENS_REACH_NM)
        return cycles + (double_speed ? CDROM_LENS_SEEK_2X : CDROM_LENS_SEEK_1X);
    return cycles + CDROM_SLED_THIRD_CYCLES +
           (nm - CDROM_SLED_THIRD_NM) *
               (CDROM_SLED_FULL_CYCLES - CDROM_SLED_THIRD_CYCLES) /
               (CDROM_SLED_FULL_NM - CDROM_SLED_THIRD_NM);
}

#endif
