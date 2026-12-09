#!/usr/bin/env python3
"""extract_generic splits a PS-X EXE that straddles the boot text floor into
two records. The cut must not separate a branch from its delay slot.

Before this test the cut was the floor itself. Micro Machines V3's MICRO.GER
(0x80013A40) has a branch in its last word below the floor 0x80019000, so its
head record ended at the branch and the recompiler refused the whole shard:
"cannot emit control flow at 0x80018FFC: mandatory delay slot 0x80019000 is
outside the input image". The 21 KB head then ran interpreted.

Build/run: ctest -R extract_floor_cut
"""
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'aot_overlay_spike'))
sys.path.insert(0, os.path.join(HERE, '..'))
import extract_generic as eg  # noqa: E402

BASE = 0x00013A40
FLOOR = 0x00019000
NOP = 0x00000000
ADDIU = 0x24420001          # addiu v0, v0, 1
BNE = 0x1440FFFD            # bne v0, zero, -3
JR_RA = 0x03E00008          # jr ra


def body_with(word_below_floor, size=FLOOR - BASE + 0x100):
    words = [ADDIU] * (size // 4)
    words[(FLOOR - BASE) // 4 - 1] = word_below_floor
    return b''.join(w.to_bytes(4, 'little') for w in words)


class FloorCut(unittest.TestCase):
    def test_plain_word_cuts_at_floor(self):
        self.assertEqual(eg.floor_cut(body_with(ADDIU), BASE, FLOOR), FLOOR)

    def test_branch_keeps_its_delay_slot(self):
        self.assertEqual(eg.floor_cut(body_with(BNE), BASE, FLOOR), FLOOR + 4)

    def test_jump_register_keeps_its_delay_slot(self):
        self.assertEqual(eg.floor_cut(body_with(JR_RA), BASE, FLOOR), FLOOR + 4)

    def test_nop_cuts_at_floor(self):
        self.assertEqual(eg.floor_cut(body_with(NOP), BASE, FLOOR), FLOOR)

    def test_body_not_straddling_floor_is_not_cut(self):
        body = body_with(ADDIU)
        self.assertIsNone(eg.floor_cut(body, FLOOR, FLOOR))
        self.assertIsNone(eg.floor_cut(body[:FLOOR - BASE], BASE, FLOOR))

    def test_branch_in_last_word_of_image_is_not_moved_past_end(self):
        body = body_with(BNE, size=FLOOR - BASE + 4)
        self.assertEqual(eg.floor_cut(body, BASE, FLOOR), FLOOR)


if __name__ == '__main__':
    unittest.main()
