#ifndef PSXRECOMP_HASHED_TEXTURE_PACK_H
#define PSXRECOMP_HASHED_TEXTURE_PACK_H

#include "hd_texture_pack.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HashedTexturePack HashedTexturePack;

enum HashedTextureKind { HASHED_TEXTURE_UPLOAD = 0, HASHED_TEXTURE_PAGE = 1 };

/* Independent representation of the modern filename wire format. Source
 * width is in VRAM words; offsets and rectangle sizes are expanded texels.
 * Hashes are unseeded XXH3-64 over explicitly little-endian native words. */
typedef struct HashedTextureKey {
    uint64_t source_hash;
    uint64_t palette_hash;
    uint16_t source_width_words;
    uint16_t source_height;
    uint16_t offset_x;
    uint16_t offset_y;
    uint16_t width;
    uint16_t height;
    uint8_t kind;
    uint8_t depth; /* enum HdTextureDepth */
    uint8_t semitransparent; /* STP4 / STP8 / STC16 alpha convention */
    uint8_t palette_min;
    uint8_t palette_max;
} HashedTextureKey;

typedef struct HashedTexturePackInfo {
    const char* root;
    const char* diagnostic; /* unsupported config/formats and malformed names */
    size_t replacement_count;
    size_t ambiguous_count;
    size_t ignored_count;
    size_t queued_dump_count; /* Cumulative jobs actually submitted to writer. */
    size_t pending_dump_sources;
    size_t pending_palette_records;
    size_t snapshot_bytes;
    uint64_t decoded_images, decode_evictions;
    size_t decoded_bytes;
} HashedTexturePackInfo;

typedef struct HashedTextureMatch {
    HashedTextureKey key;
    uint64_t entry_id;
    const char* replacement_path;
    /* Origin of replacement rectangle relative to current texture page, in
     * texels. May be negative for uploads spanning more than one page. */
    int32_t origin_u;
    int32_t origin_v;
    uint16_t source_width;
    uint16_t source_height;
    /* Intersection with this draw and the surviving native source region.
     * These page-space texels clip the full replacement mapping above. */
    int32_t clip_u;
    int32_t clip_v;
    uint16_t clip_width;
    uint16_t clip_height;
} HashedTextureMatch;

typedef struct HashedTextureConfig {
    uint16_t max_vram_write_splits;
    uint16_t max_vram_write_coalesce_width;
    uint16_t max_vram_write_coalesce_height;
    uint16_t texture_dump_width_threshold;
    uint16_t texture_dump_height_threshold;
    uint16_t vram_write_dump_width_threshold;
    uint16_t vram_write_dump_height_threshold;
    uint8_t dump_texture_pages;
    uint8_t dump_full_texture_pages;
    uint8_t dump_texture_force_alpha_channel;
    uint8_t dump_vram_write_force_alpha_channel;
    uint8_t dump_c16_textures;
    uint8_t reduce_palette_range;
    uint8_t convert_copies_to_writes;
    uint8_t replacement_scale_linear_filter;
} HashedTextureConfig;

typedef struct HashedTexturePixels {
    const uint8_t* rgba;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    void* lease;
} HashedTexturePixels;

/* Accepts a game/package folder containing replacements/ and dumps/, or the
 * replacements directory itself. Missing folders are valid empty packs, so
 * a new pack can start by dumping. Recursive image scan; no game assets bundled.
 * PNG, JPEG and WebP payloads; unsupported options and invalid names are
 * diagnosed. Upstream config.yaml keys are root-level scalar options. */
int hashed_texture_pack_create(const char* root, HashedTexturePack** out_pack,
                             char* error, size_t error_capacity);
void hashed_texture_pack_destroy(HashedTexturePack* pack);
void hashed_texture_pack_get_info(const HashedTexturePack* pack,
                                HashedTexturePackInfo* out_info);
void hashed_texture_pack_get_config(const HashedTexturePack* pack,
                                  HashedTextureConfig* out_config);
int hashed_texture_pack_linear_filter(const HashedTexturePack* pack);
uint64_t hashed_texture_pack_revision(const HashedTexturePack* pack);

int hashed_texture_parse_name(const char* filename, HashedTextureKey* out_key);
int hashed_texture_format_name(const HashedTextureKey* key, char* output,
                             size_t capacity); /* stem only, without .png */
uint64_t hashed_texture_hash_words_le(const uint16_t* words, size_t count);
/* Native word rectangle must not wrap. Zero on invalid input (also a valid
 * hash value); use valid geometry rather than zero as a success indication. */
uint64_t hashed_texture_hash_rect(const uint16_t* vram, size_t count,
                                uint16_t x, uint16_t y,
                                uint16_t width_words, uint16_t height);

/* Track post-write native VRAM, after PSX set/check-mask semantics. Wrapped
 * uploads are invalidated but deliberately not tracked. Immutable original
 * words survive partial overwrites and configurable active-region splits. */
int hashed_texture_pack_track_upload(HashedTexturePack* pack,
                                   uint16_t x, uint16_t y,
                                   uint16_t width_words, uint16_t height,
                                   const uint16_t* vram, size_t count);
void hashed_texture_pack_invalidate(HashedTexturePack* pack,
                                  uint16_t x, uint16_t y,
                                  uint16_t width_words, uint16_t height);
void hashed_texture_pack_reset_tracking(HashedTexturePack* pack);
/* Tests only. invalidate() leaves at once when the written cells hold nothing
 * tracked; full_walk makes it look through every list instead, and the digest
 * of all that is tracked must come out the same either way. */
void hashed_texture_pack_set_full_walk(HashedTexturePack* pack, int full_walk);
uint64_t hashed_texture_pack_tracking_digest(const HashedTexturePack* pack);
/* Same-session reload only: clone immutable sources and owned observations
 * while the caller keeps native VRAM unchanged. Lookup/image caches remain
 * independent; only same-root filename deduplication history is shared.
 * This is not a savestate restoration API. Strong replacement on success. */
int hashed_texture_pack_copy_tracking(HashedTexturePack* destination,
                                    const HashedTexturePack* source);
/* Begin before changing native VRAM, end after PSX mask semantics. Default
 * copies invalidate destination identities. ConvertCopiesToWrites updates an
 * existing destination write's original extent when its active region covers
 * the copy; it does not clone the source upload into the destination. */
int hashed_texture_pack_begin_copy(HashedTexturePack* pack,
                                 uint16_t source_x, uint16_t source_y,
                                 uint16_t destination_x, uint16_t destination_y,
                                 uint16_t width_words, uint16_t height,
                                 const uint16_t* vram, size_t count);
int hashed_texture_pack_end_copy(HashedTexturePack* pack,
                               const uint16_t* vram, size_t count);

/* Only one replacement covering the entire inclusive query is accepted.
 * UV wrapping, edge-wrapped pages and multi-image composition fall back.
 * Uses HD_TEXTURE_LOOKUP_* statuses. Query geometry is shared with Beetle. */
int hashed_texture_pack_match(HashedTexturePack* pack,
                            const HdTextureDrawQuery* query,
                            HashedTextureMatch* out_match);
/* Prefer ST names on semitransparent primitives and ordinary names otherwise;
 * when only the other convention exists it remains usable. The filename's
 * convention always determines how the renderer interprets its alpha. */
int hashed_texture_pack_match_draw(HashedTexturePack* pack,
                                 const HdTextureDrawQuery* query,
                                 int semitransparent, HashedTextureMatch* out_match);
/* All intersecting parts, in composition order: pages before uploads, larger
 * rectangles before smaller ones. Same-coverage ST variants prefer this draw's
 * convention. An insufficient capacity returns ERROR and zero parts, never a
 * silently truncated composition. At most 64 parts are supported. */
int hashed_texture_pack_match_parts(HashedTexturePack* pack,
                                  const HdTextureDrawQuery* query,
                                  int semitransparent,
                                  HashedTextureMatch* out_matches,
                                  size_t capacity, size_t* out_count);

/* One bounded background worker; no PNG decoding in the render thread.
 * Pixels retain the file's raw alpha bytes. The renderer interprets the
 * key.semitransparent flag; this is not conventional opacity for ST names.
 * Release the lease even after pack destruction. */
void hashed_texture_pack_set_decode_budget(HashedTexturePack* pack, size_t bytes);
int hashed_texture_pack_request_decode(HashedTexturePack* pack, uint64_t entry_id);
/* Elective full preload with the hd_texture_pack_preload contract: bounded
 * aggregate retained pixel bytes and concurrency, pinned images outside the decode
 * budget, everything not preloaded left to the asynchronous decode path.
 * Returns 1 complete, 0 partial (see out), -1 on error. */
int hashed_texture_pack_preload(HashedTexturePack* pack, size_t max_bytes,
                              unsigned max_threads, HdTexturePreloadResult* out);
int hashed_texture_pack_acquire_decoded(HashedTexturePack* pack, uint64_t entry_id,
                                     HashedTexturePixels* out_pixels);
void hashed_texture_pixels_release(HashedTexturePixels* pixels);

/* Records a draw's used region and captured palette, unioning nested crops
 * until the upload/page retires or a flush occurs. Upload-only by default;
 * minimum 16x16, C16 off and reduced palette ranges on. Any semi draw selects
 * ST unless ForceAlpha is enabled. FOUND means new usage was recorded, not
 * that a file was written. Existing files are never overwritten. */
int hashed_texture_pack_dump_draw(HashedTexturePack* pack,
                                const HdTextureDrawQuery* query,
                                int semitransparent,
                                char* error, size_t error_capacity);
/* Finalize current usage without discarding live identities, then drain dump
 * writes. Call before disabling dumps/changing folders. Reset/destruction also
 * finalize. Reload copies own independent sources and share same-root filename
 * history, so destroying a copied pack never steals the original's records.
 * Returns FOUND on success (including empty flush), ERROR on failure. */
int hashed_texture_pack_flush_dumps(HashedTexturePack* pack,
                                  char* error, size_t error_capacity);
void hashed_texture_pack_reset_dump(HashedTexturePack* pack);
/* Queue changed captures without retiring source/palette observations. Draws
 * also checkpoint periodically so resident backgrounds appear while playing.
 * flush_dumps additionally waits for durable files. */
int hashed_texture_pack_checkpoint_dumps(HashedTexturePack* pack,
                                      char* error, size_t error_capacity);

#ifdef __cplusplus
}
#endif
#endif
