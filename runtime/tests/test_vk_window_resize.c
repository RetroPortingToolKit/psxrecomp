/* The swapchain follows the window (#1242) without help from the driver: this
 * one never reports VK_ERROR_OUT_OF_DATE_KHR. The functions under test are cut
 * from gpu_vk_renderer.c; no Vulkan device or window is needed. */
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "vkhost/surface.h"
#include "resize_declarations.inc"

typedef struct SDL_Window SDL_Window;
static SDL_Window *s_win;
static int window_w, window_h;              /* what SDL reports */
static VkExtent2D surface;                  /* what the surface reports */
static int created, destroyed, acquired;

static void SDL_Vulkan_GetDrawableSize(SDL_Window *win, int *w, int *h) { (void)win; *w = window_w; *h = window_h; }
static uint64_t SDL_GetPerformanceCounter(void) { return 0; }
static uint64_t perf_elapsed_us(uint64_t t) { return t; }
static int vk_die(const char *why) { fprintf(stderr, "FAIL vk_die: %s\n", why); return 0; }

static VkPhysicalDevice s_phys;
static VkSurfaceKHR s_surface;
static VkDevice s_dev;
static VkSwapchainKHR s_swapchain;
static VkFormat s_sc_format;
static VkExtent2D s_sc_extent;
static int s_sc_window_w, s_sc_window_h;
static uint32_t s_sc_count, s_frame_idx;
static VkImage s_sc_images[8];
static VkSemaphore s_sem_acquire[VK_FRAMES];
static VkFence s_fence[VK_FRAMES];
static VkCommandBuffer s_cmd[VK_FRAMES];
static int s_dp_env, s_ut_ok;
static struct { uint64_t acquire_us; } s_perf_cur;

static void dp_read_env(void) {}
static void ut_read_env(void) {}
static void ut_sc_lock(void) {}
static void ut_sc_unlock(void) {}
static void dp_drain(void) {}
static void pp_release_swapchain(void) {}
static void destroy_present_semaphores(void) {}
static int create_present_semaphores(void) { return 1; }
static VkPresentModeKHR choose_present_mode(void) { return VK_PRESENT_MODE_FIFO_KHR; }

static VkResult p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice p, VkSurfaceKHR s, VkSurfaceCapabilitiesKHR *c) {
    (void)p; (void)s;
    memset(c, 0, sizeof *c);
    c->minImageCount = 2; c->maxImageCount = 8; c->currentExtent = surface;
    c->maxImageExtent.width = c->maxImageExtent.height = 16384;
    c->supportedUsageFlags = ~0u; c->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL p_vkGetPhysicalDeviceSurfaceFormatsKHR(
    VkPhysicalDevice p, VkSurfaceKHR s, uint32_t *n, VkSurfaceFormatKHR *f) {
    (void)p; (void)s;
    if (f) { f->format = VK_FORMAT_B8G8R8A8_UNORM; f->colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR; }
    *n = 1;
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL p_vkGetPhysicalDeviceFormatProperties(
    VkPhysicalDevice p, VkFormat f, VkFormatProperties *out) {
    (void)p; (void)f;
    memset(out, 0xFF, sizeof *out);
}
static VkResult p_vkCreateSwapchainKHR(VkDevice d, const VkSwapchainCreateInfoKHR *i, const void *a, VkSwapchainKHR *out) {
    (void)d; (void)i; (void)a;
    *out = (VkSwapchainKHR)(uintptr_t)++created;
    return VK_SUCCESS;
}
static void p_vkDestroySwapchainKHR(VkDevice d, VkSwapchainKHR s, const void *a) { (void)d; (void)s; (void)a; ++destroyed; }
static VkResult p_vkGetSwapchainImagesKHR(VkDevice d, VkSwapchainKHR s, uint32_t *n, VkImage *images) {
    (void)d; (void)s;
    *n = 3;
    if (images) memset(images, 0, 3 * sizeof *images);
    return VK_SUCCESS;
}
static VkResult p_vkAcquireNextImageKHR(VkDevice d, VkSwapchainKHR s, uint64_t t, VkSemaphore m, VkFence f, uint32_t *i) {
    (void)d; (void)s; (void)t; (void)m; (void)f;
    *i = 0; ++acquired;
    return VK_SUCCESS;
}
static void p_vkDeviceWaitIdle(VkDevice d) { (void)d; }
static void p_vkWaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t) { (void)d; (void)n; (void)f; (void)all; (void)t; }
static void p_vkResetFences(VkDevice d, uint32_t n, const VkFence *f) { (void)d; (void)n; (void)f; }
static void p_vkResetCommandBuffer(VkCommandBuffer c, uint32_t f) { (void)c; (void)f; }
static void p_vkBeginCommandBuffer(VkCommandBuffer c, const VkCommandBufferBeginInfo *i) { (void)c; (void)i; }

#include "resize_functions.inc"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s (created %d, %ux%u)\n", \
    __LINE__, #c, created, s_sc_extent.width, s_sc_extent.height); return 1; } } while (0)

static int frames(int n) {
    VkImage image; VkCommandBuffer cb; uint32_t idx, fr;
    int shown = 0;
    for (; n > 0; --n) { shown += acquire_present(&image, &cb, &idx, &fr); ++s_frame_idx; }
    return shown;
}

int main(void) {
    window_w = 960; window_h = 720; surface.width = 960; surface.height = 720;
    CHECK(frames(10) == 10 && created == 1);

    /* Fullscreen on the reporter's PC: the window is one line taller than the
     * surface. One rebuild, no lost picture, and no rebuild on later frames. */
    window_w = 1920; window_h = 1081; surface.width = 1920; surface.height = 1080;
    CHECK(frames(10) == 10 && created == 2 && destroyed == 1);
    CHECK(s_sc_extent.width == 1920 && s_sc_extent.height == 1080);

    /* Minimized: SDL reports no size. The swapchain stays. */
    window_w = window_h = 0;
    CHECK(frames(3) == 3 && created == 2);

    /* A surface that leaves the size to the application (Wayland). */
    window_w = 1280; window_h = 800; surface.width = surface.height = UINT32_MAX;
    CHECK(frames(10) == 10 && created == 3);
    CHECK(s_sc_extent.width == 1280 && s_sc_extent.height == 800);
    printf("PASS the swapchain follows the window, one rebuild per change\n");
    return 0;
}
