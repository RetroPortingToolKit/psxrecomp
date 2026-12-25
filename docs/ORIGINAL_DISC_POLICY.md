# Required original-disc identity

A title can require verified original content with an allowlist in `game.toml`:

```toml
[game]
required_disc_sha256 = ["<64 hexadecimal characters for an original supported dump>"]
required_disc_fps = ["<64 hexadecimal characters for its canonical mounted TOC>"]
```

A title that needs the original game data, but not one exact image, lists the
files instead. The value is the SHA-256 of the file's bytes, or a table that also
fixes its first sector for a program that finds its data by sector:

```toml
[game.required_disc_files]
"SLUS_000.00" = "<64 hexadecimal characters>"
"GAME.DAT" = { sha256 = "<64 hexadecimal characters>", lba = 211998 }
```

Every listed file must match. Files that are not listed, sector headers,
error-correction bytes and the image length may differ. A refusal names the file.
The keys can be combined; every configured policy must pass.

Each present allowlist must contain at least one valid SHA-256. Values normalize
to lowercase; empty or malformed policies reject the configuration. Older
unconfigured titles keep their previous policy. This is a title contract,
not a launcher preference or mod option.

The same content hash serves package targets and mandatory base verification.
For CUE/BIN, it hashes the resolved data-track file; for CHD, it hashes all
2352-byte decoded raw sectors. Renaming a CUE does not change the identity.
Compressed bytes and CUE text are not the disc identity. The optional
`required_disc_fps` uses the same versioned `disc_fp` as DiscIdentity/netplay to
require original track count, lead-out, audio flags, start LBAs and pregaps.
Configure both lists to require original bytes and original mount geometry.
A mounted ISO9660 header is also required by this geometry policy, catching a
wrong decoded container data-sector mode over otherwise original raw bytes.
Changing a CUE to add an audio track or alter INDEX positions cannot reuse the
original data-file digest to satisfy the full policy. A cooked ISO does
not match a raw original hash and cannot substitute for discarded XA sectors.

Verification runs in the disc-selection badge, launcher preparation, direct
launch, and session boot/rematch. It reads the current bytes, including when
the selected filename is unchanged. A read failure or mismatch rejects boot
even with every mod disabled or no initialized mod catalog. Header, serial,
and executable-text checks alone do not prove the original assets.

Mod content applies over the verified untouched base. A runtime-generated
private mod image is not reclassified as an owner-supplied original disc.
Persistent memory cards and native saves have no policy or format change.
