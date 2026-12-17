"""Bounded six-word archive descriptors and 16-bit, LSB-first LZ tokens.

The descriptor is (identity, decoded_size, stored_size, offset, identity,
identity). A zero stored_size denotes an uncompressed member. Offsets are
sector aligned; table order need not match physical order. Placement and code
entry evidence belong to the consuming profile, never this format reader.
"""
from dataclasses import dataclass
import struct


@dataclass(frozen=True)
class Member:
    index: int
    decoded_size: int
    stored_size: int
    source_offset: int
    payload: memoryview


def require(condition, message):
    if not condition:
        raise ValueError(message)


def members(data, *, count=None, alignment=2048):
    require(alignment > 0 and alignment & (alignment - 1) == 0,
            'Archive alignment must be a power of two')
    require(len(data) >= 28, 'Truncated archive header')
    actual, = struct.unpack_from('<I', data)
    require(0 < actual <= 65536 and (count is None or count == actual),
            'Archive member count changed')
    table_end = 4 + actual * 24
    require(table_end <= len(data), 'Truncated archive descriptors')
    first_payload = (table_end + alignment - 1) & -alignment
    require(first_payload <= len(data) and not any(data[table_end:first_payload]),
            'Unexpected archive directory padding')
    view = memoryview(data)
    result, spans = [], []
    for index in range(actual):
        _, decoded, stored, offset, _, _ = struct.unpack_from('<6I', data, 4 + index * 24)
        size = stored or decoded
        require(decoded > 0 and size > 0 and offset >= first_payload and
                offset % alignment == 0 and offset + size <= len(data),
                'Archive member outside aligned payload')
        spans.append((offset, offset + size))
        result.append(Member(index, decoded, stored, offset, view[offset:offset + size]))
    spans.sort()
    require(all(left[1] <= right[0] for left, right in zip(spans, spans[1:])),
            'Overlapping archive members')
    return result


def decode(data, decoded_size, *, max_output=64 * 1024 * 1024, work=None):
    require(0 < decoded_size <= max_output, 'Decoded member exceeds output bound')
    from compression_tools import decoder
    core = decoder(work)
    return core.decode(core.FLAGGED_LZ, data, max_output, expected=decoded_size)[0]
