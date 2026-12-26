"""The block-by-block search must visit exactly what the instruction walk visits."""
import random
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import compile_overlays as CO  # noqa: E402

LOAD = 0x80100000


def words(*items):
    return struct.pack(f'<{len(items)}I', *items)


def random_image(rng, count, branches):
    """Straight code, transfers of every kind, constant jumps and raw data."""
    out = []
    while len(out) < count:
        pick = rng.random()
        if pick > branches:
            out.append(rng.choice((0, 0x24420001, 0x8FA40010, 0xAFA40010, 0x00851021)))
        elif pick < branches * 0.1:
            out.append(rng.getrandbits(32))
        elif pick < branches * 0.2:
            target = LOAD + 4 * rng.randrange(count)
            out += [0x3C020000 | target >> 16, 0x34420000 | target & 0xFFFF,
                    rng.choice((0x00400008, 0x0040F809))]
        elif pick < branches * 0.3:
            out.append(rng.choice((0x03E00008, 0x00800008)))
        elif pick < branches * 0.45:
            out.append(rng.choice((0x08000000, 0x0C000000)) |
                       ((LOAD + 4 * rng.randrange(count)) & 0x0FFFFFFF) >> 2)
        else:
            op = rng.choice((0x10400000, 0x14400000, 0x10000000, 0x04410000,
                             0x04010000, 0x04110000, 0x18400000, 0x1C400000,
                             0x50400000, 0x54000000, 0x14000000, 0x45010000))
            out.append(op | rng.randrange(-60, 60) & 0xFFFF)
    return words(*out[:count])


class BlockReachTest(unittest.TestCase):
    def compare(self, data, ranges=(), caps=()):
        size = len(data)
        blocks = CO._BlockReach(data, LOAD, size, ranges)
        everything = [LOAD + 4 * i for i in range(size // 4)]
        answered = 0
        for cap in (LOAD + size, *caps):
            for entry in everything[::3]:
                got = blocks.visits(entry, cap, everything)
                if got is None:
                    continue
                answered += 1
                walked = CO._walk_overlay_function(
                    data, LOAD, size, entry, cap, ranges)['visited']
                self.assertEqual(got, walked, f'0x{entry:08X} cap 0x{cap:08X}')
        return answered

    def test_random_images(self):
        rng, answered = random.Random(5), 0
        for _ in range(60):
            data = random_image(rng, 240, rng.choice((0.03, 0.1, 0.3)))
            cap = LOAD + 4 * rng.randrange(20, 240)
            middle = LOAD + 4 * rng.randrange(20, 220)
            answered += self.compare(data, caps=(cap,))
            answered += self.compare(
                data, ((LOAD, middle), (middle, LOAD + len(data))))
        self.assertGreater(answered, 5000)

    def test_jump_table(self):
        table = LOAD + 16 * 4
        data = words(0x2C820003, 0x1040000A, 0, 0x00041080,          # sltiu; beq; nop; sll
                     0x3C010000 | table >> 16, 0x00220821,            # lui; addu
                     0x8C220000 | table & 0xFFFF, 0, 0x00400008, 0,   # lw; nop; jr; nop
                     0x24020001, 0x24020002, 0x03E00008, 0, 0, 0,
                     LOAD + 40, LOAD + 44, LOAD + 48)
        walked = CO._walk_overlay_function(
            data, LOAD, len(data), LOAD, LOAD + len(data))
        self.assertEqual(walked['jump_table_targets'],
                         {LOAD + 40, LOAD + 44, LOAD + 48})
        self.assertTrue(self.compare(data))

    def test_order_dependent_shape_is_left_to_the_walk(self):
        # beq to the delay slot of the next branch: walked or only marked.
        data = words(0x10400002, 0, 0x10600004, 0x24420001,
                     0x24420001, 0x1000FFFC, 0, 0x03E00008, 0)
        self.assertIsNone(CO._BlockReach(data, LOAD, len(data)).visits(
            LOAD, LOAD + len(data), [LOAD]))

    def test_unusable_shapes(self):
        data = words(0, 0, 0x03E00008, 0)
        overlap = ((LOAD, LOAD + 12), (LOAD + 8, LOAD + 16))
        self.assertIsNone(CO._BlockReach(data, LOAD, 16, overlap).visits(
            LOAD, LOAD + 16, [LOAD]))
        self.assertIsNone(CO._BlockReach(data[:8], LOAD, 16).visits(
            LOAD, LOAD + 16, [LOAD]))
        self.assertEqual(CO._BlockReach(data, LOAD, 16).visits(
            LOAD - 4, LOAD + 16, [LOAD]), set())


if __name__ == '__main__':
    unittest.main()
