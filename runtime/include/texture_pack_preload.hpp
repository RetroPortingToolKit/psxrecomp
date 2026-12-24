#ifndef PSX_TEXTURE_PACK_PRELOAD_HPP
#define PSX_TEXTURE_PACK_PRELOAD_HPP

/* Shared machinery for the elective full texture-pack preload
 * (hd_texture_pack_preload, hashed_texture_pack_preload): an aggregate
 * resident-byte budget and a bounded worker pool that can neither leak a
 * joinable std::thread nor let an exception escape a thread entry. */

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef PSX_HD_TEXTURE_LZ4
#include <lz4.h>
#endif

struct HashedTexturePack;

namespace psx_texpreload {

/* Test-only fault injection. 1: the first item's decode throws
 * std::bad_alloc. 2: creating the second pool thread throws std::system_error.
 * 3: publication fails after the first pinned image. */
inline std::atomic<int>& fault_mode() {
    static std::atomic<int> mode{0};
    return mode;
}
inline void after_publish(size_t count) {
    if (count == 1 && fault_mode().load() == 3) throw std::bad_alloc();
}

/* Worker scratch is bounded by the decoder's per-image limit and pool
 * size. Charge only the final allocation, before handing it to the pack. */
class Budget {
public:
    explicit Budget(size_t cap) : cap_(cap) {}
    bool may_fit(size_t rgba_bytes) const {
        const size_t left = cap_ - used_.load();
#ifdef PSX_HD_TEXTURE_LZ4
        // Even a long LZ4 match needs an extension byte per 255 bytes.
        // Skip impossible decodes without assuming a typical compression ratio.
        if (rgba_bytes <= LZ4_MAX_INPUT_SIZE)
            return left >= 4 && left >= (rgba_bytes + 254) / 255;
#endif
        return left >= rgba_bytes;
    }
    bool reserve(size_t bytes) {
        size_t cur = used_.load();
        do {
            if (bytes > cap_ || cur > cap_ - bytes) return false;
        } while (!used_.compare_exchange_weak(cur, cur + bytes));
        return true;
    }
    void release(size_t bytes) { used_.fetch_sub(bytes); }
private:
    size_t cap_;
    std::atomic<size_t> used_{0};
};

struct Image {
    std::vector<uint8_t> pixels;
    uint32_t width = 0, height = 0;
    bool compressed = false;

    size_t rgba_bytes() const {
        if (!width || !height || width > UINT32_MAX / 4 ||
            static_cast<uint64_t>(width) * height > SIZE_MAX / 4) return 0;
        return static_cast<size_t>(width) * height * 4;
    }

    bool pin(Budget& budget) {
        const size_t bytes = rgba_bytes();
        if (!bytes || pixels.size() != bytes) return false;
#ifdef PSX_HD_TEXTURE_LZ4
        if (bytes <= LZ4_MAX_INPUT_SIZE) {
            // A block as large as the input is not worth retaining.
            std::unique_ptr<char[]> scratch(new (std::nothrow) char[bytes - 1]);
            const int size = scratch ? LZ4_compress_default(
                reinterpret_cast<const char*>(pixels.data()), scratch.get(),
                static_cast<int>(bytes), static_cast<int>(bytes - 1)) : 0;
            if (size > 0) {
                try {
                    std::vector<uint8_t> block(scratch.get(), scratch.get() + size);
                    if (block.capacity() < bytes) {
                        pixels.swap(block);
                        compressed = true;
                    }
                } catch (const std::bad_alloc&) {
                    // The original RGBA allocation is still usable.
                }
            }
        }
#endif
        return budget.reserve(pixels.capacity());
    }
};

// Hold the same source across a composition cache lookup and a possible
// draw. Taking this reference does not expand compressed pixels.
int acquire_source(HashedTexturePack* pack, uint64_t id, std::shared_ptr<const Image>& source);

/* An immutable raw image can be shared directly. Expanded pixels belong to
 * one lease, so other acquisitions and pack replacement cannot invalidate it. */
struct Lease {
    std::shared_ptr<const Image> image;
    std::unique_ptr<uint8_t[]> expanded;

    template<class View>
    static bool acquire(std::shared_ptr<const Image> image, View& out) {
        if (!image) return false;
        const size_t bytes = image->rgba_bytes();
        if (!bytes) return false;
        std::unique_ptr<Lease> lease(new (std::nothrow) Lease);
        if (!lease) return false;
        const auto& pixels = image->pixels;
        if (image->compressed) {
#ifdef PSX_HD_TEXTURE_LZ4
            if (bytes > LZ4_MAX_INPUT_SIZE || pixels.empty() || pixels.size() >= bytes)
                return false;
            lease->expanded.reset(new (std::nothrow) uint8_t[bytes]);
            if (!lease->expanded || LZ4_decompress_safe(
                    reinterpret_cast<const char*>(pixels.data()),
                    reinterpret_cast<char*>(lease->expanded.get()),
                    static_cast<int>(pixels.size()), static_cast<int>(bytes)) != static_cast<int>(bytes))
                return false;
#else
            return false;
#endif
        } else if (pixels.size() != bytes) {
            return false;
        }
        out.rgba = lease->expanded ? lease->expanded.get() : pixels.data();
        out.width = image->width;
        out.height = image->height;
        out.stride = image->width * 4;
        lease->image = std::move(image);
        out.lease = lease.release();
        return true;
    }
};

/* Per-item outcome, written by exactly one worker. */
enum ItemStatus : unsigned char { kPending = 0, kLoaded, kFailed, kOverBudget };

/* Joins every started thread when the pool goes out of scope, including while
 * unwinding from a failed std::thread construction. */
struct Joiner {
    std::vector<std::thread>& threads;
    ~Joiner() {
        for (auto& t : threads)
            if (t.joinable()) t.join();
    }
};

/* Runs item(k) for every k < n on at most max_threads threads, the caller
 * being one of them. An exception from item(k) is caught and counted, never
 * propagated out of a thread entry. A failure to start a thread only lowers
 * concurrency. Returns the number of items whose item(k) threw. */
template <class F>
size_t run(size_t n, unsigned max_threads, F&& item) {
    std::atomic<size_t> next{0}, errors{0};
    auto work = [&]() noexcept {
        for (size_t k; (k = next.fetch_add(1)) < n;) {
            try {
                if (k == 0 && fault_mode().load() == 1) throw std::bad_alloc();
                item(k);
            } catch (...) {
                errors.fetch_add(1);
            }
        }
    };
    unsigned hw = std::thread::hardware_concurrency();
    if (hw == 0) hw = 1;
    const unsigned threads = std::max(1u, std::min(max_threads ? max_threads : 1u, hw));
    std::vector<std::thread> pool;
    {
        Joiner joiner{pool};
        for (unsigned t = 1; t < threads && t < n; ++t) {
            try {
                if (t == 1 && fault_mode().load() == 2)
                    throw std::system_error(
                        std::make_error_code(std::errc::resource_unavailable_try_again));
                pool.emplace_back(work);
            } catch (...) {
                break;
            }
        }
        work();
    }
    return errors.load();
}

} // namespace psx_texpreload

#endif
