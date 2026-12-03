/* vk_android_shim.c -- serve Unity's Android Vulkan loader from OunceVK.
 *
 * Unity 6 dlopen()s libvulkan.so, resolves vkGetInstanceProcAddr and builds
 * an Android surface with VK_KHR_android_surface. OunceVK (linked through
 * libEGL -> libouncevk-gl) implements Vulkan for Switch 2 but presents through
 * VK_NN_vi_surface. This shim advertises the Android surface extension,
 * enables the VI one in its place, and creates the surface on the default
 * NWindow. Every other entry point is OunceVK's own.
 */
#ifdef __SWITCH2__
#include <switch.h>
#include <stdlib.h>
#include <string.h>
#define VK_USE_PLATFORM_VI_NN
#include <vulkan/vulkan.h>

#include "util.h"

#define ANDROID_SURFACE_EXT "VK_KHR_android_surface"

/* Matches VkAndroidSurfaceCreateInfoKHR; vulkan_android.h needs Android
 * headers, so declare the one struct used here. */
typedef struct {
  VkStructureType sType;
  const void *pNext;
  VkFlags flags;
  void *window;
} NxAndroidSurfaceCreateInfo;

static int has_vi_surface(void) {
  static int cached = -1;
  if (cached >= 0) return cached;
  uint32_t n = 0;
  cached = 0;
  if (vkEnumerateInstanceExtensionProperties(NULL, &n, NULL) != VK_SUCCESS || !n) return 0;
  VkExtensionProperties *p = calloc(n, sizeof *p);
  if (!p) return 0;
  if (vkEnumerateInstanceExtensionProperties(NULL, &n, p) == VK_SUCCESS)
    for (uint32_t i = 0; i < n; i++)
      if (!strcmp(p[i].extensionName, VK_NN_VI_SURFACE_EXTENSION_NAME)) cached = 1;
  free(p);
  return cached;
}

static VKAPI_ATTR VkResult VKAPI_CALL
shim_EnumerateInstanceExtensionProperties(const char *layer, uint32_t *count,
                                          VkExtensionProperties *props) {
  if (layer || !count || !has_vi_surface())
    return vkEnumerateInstanceExtensionProperties(layer, count, props);
  uint32_t n = 0;
  VkResult r = vkEnumerateInstanceExtensionProperties(NULL, &n, NULL);
  if (r != VK_SUCCESS) return r;
  VkExtensionProperties *all = calloc(n + 1, sizeof *all);
  if (!all) return VK_ERROR_OUT_OF_HOST_MEMORY;
  r = vkEnumerateInstanceExtensionProperties(NULL, &n, all);
  if (r != VK_SUCCESS) { free(all); return r; }
  int present = 0;
  for (uint32_t i = 0; i < n; i++)
    if (!strcmp(all[i].extensionName, ANDROID_SURFACE_EXT)) present = 1;
  if (!present) {
    strncpy(all[n].extensionName, ANDROID_SURFACE_EXT, VK_MAX_EXTENSION_NAME_SIZE - 1);
    all[n].specVersion = 6;
    n++;
  }
  if (!props) {
    *count = n;
    free(all);
    return VK_SUCCESS;
  }
  const uint32_t copy = *count < n ? *count : n;
  memcpy(props, all, copy * sizeof *props);
  *count = copy;
  free(all);
  return copy < n ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
shim_CreateInstance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *alloc,
                    VkInstance *out) {
  if (!ci) return vkCreateInstance(ci, alloc, out);
  const uint32_t n = ci->enabledExtensionCount;
  const char **names = calloc(n ? n : 1, sizeof *names);
  if (!names) return VK_ERROR_OUT_OF_HOST_MEMORY;
  for (uint32_t i = 0; i < n; i++) {
    const char *e = ci->ppEnabledExtensionNames[i];
    names[i] = (e && !strcmp(e, ANDROID_SURFACE_EXT)) ? VK_NN_VI_SURFACE_EXTENSION_NAME : e;
    debugPrintf("[vk] instance extension: %s%s\n", e ? e : "(null)",
                names[i] != e ? " -> " VK_NN_VI_SURFACE_EXTENSION_NAME : "");
  }
  VkInstanceCreateInfo copy = *ci;
  copy.ppEnabledExtensionNames = names;
  if (ci->pApplicationInfo)
    debugPrintf("[vk] vkCreateInstance apiVersion=%u.%u.%u layers=%u\n",
                VK_API_VERSION_MAJOR(ci->pApplicationInfo->apiVersion),
                VK_API_VERSION_MINOR(ci->pApplicationInfo->apiVersion),
                VK_API_VERSION_PATCH(ci->pApplicationInfo->apiVersion),
                ci->enabledLayerCount);
  VkResult r = vkCreateInstance(&copy, alloc, out);
  free(names);
  debugLogNote("[vk] vkCreateInstance -> %d\n", (int)r);
  return r;
}

/* OunceVK binds one VI surface to the NWindow, and the binding outlives
 * vkDestroySurfaceKHR: the r31 log shows destroy -> create failing with
 * VK_ERROR_SURFACE_LOST_KHR. Unity recreates its Android surface on every
 * surfaceChanged, so keep the one real VI surface for the process lifetime and
 * hand it back each time. */
static VkInstance   g_surface_instance;
static VkSurfaceKHR g_surface;
static unsigned     g_surface_refs;

static VKAPI_ATTR VkResult VKAPI_CALL
shim_CreateAndroidSurfaceKHR(VkInstance instance, const NxAndroidSurfaceCreateInfo *ci,
                             const VkAllocationCallbacks *alloc, VkSurfaceKHR *surface) {
  (void)ci;
  if (g_surface != VK_NULL_HANDLE && g_surface_instance == instance) {
    g_surface_refs++;
    *surface = g_surface;
    debugLogNote("[vk] vkCreateAndroidSurfaceKHR -> reuse VI surface (refs=%u)\n",
                 g_surface_refs);
    return VK_SUCCESS;
  }
  PFN_vkCreateViSurfaceNN create_vi =
    (PFN_vkCreateViSurfaceNN)vkGetInstanceProcAddr(instance, "vkCreateViSurfaceNN");
  if (!create_vi) {
    debugLogNote("[vk] vkCreateViSurfaceNN unavailable\n");
    return VK_ERROR_EXTENSION_NOT_PRESENT;
  }
  VkViSurfaceCreateInfoNN vi = {
    .sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN,
    .window = nwindowGetDefault(),
  };
  VkResult r = create_vi(instance, &vi, alloc, surface);
  if (r == VK_SUCCESS) {
    g_surface_instance = instance;
    g_surface = *surface;
    g_surface_refs = 1;
  }
  debugLogNote("[vk] vkCreateAndroidSurfaceKHR -> vkCreateViSurfaceNN(default NWindow) = %d\n",
               (int)r);
  return r;
}

static VKAPI_ATTR void VKAPI_CALL
shim_DestroySurfaceKHR(VkInstance instance, VkSurfaceKHR surface,
                       const VkAllocationCallbacks *alloc) {
  if (surface != VK_NULL_HANDLE && surface == g_surface && instance == g_surface_instance) {
    if (g_surface_refs) g_surface_refs--;
    debugLogNote("[vk] vkDestroySurfaceKHR -> VI surface kept (refs=%u)\n", g_surface_refs);
    return;
  }
  PFN_vkDestroySurfaceKHR destroy =
    (PFN_vkDestroySurfaceKHR)vkGetInstanceProcAddr(instance, "vkDestroySurfaceKHR");
  if (destroy) destroy(instance, surface, alloc);
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
shim_GetInstanceProcAddr(VkInstance instance, const char *name);

/* Presentation diagnostics: swapchain creation and the first presents tell
 * whether a black screen is "nothing drawn" or "nothing reaching the panel". */
static PFN_vkCreateSwapchainKHR   real_CreateSwapchainKHR;
static PFN_vkDestroySwapchainKHR  real_DestroySwapchainKHR;
static PFN_vkAcquireNextImageKHR  real_AcquireNextImageKHR;
static PFN_vkQueuePresentKHR      real_QueuePresentKHR;
static PFN_vkGetDeviceProcAddr    real_GetDeviceProcAddr;
static PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR real_GetSurfaceCaps;
static PFN_vkGetPhysicalDeviceSurfaceSupportKHR      real_GetSurfaceSupport;
static unsigned g_present_n, g_acquire_fail_n, g_present_fail_n, g_caps_log_n;
static VkImageUsageFlags g_surface_usage;

/* The r32 log: Unity destroyed its first swapchain on surfaceChanged, reused
 * the VI surface, then never built a new swapchain and dropped the surface.
 * Like the surface, OunceVK's window binding does not survive that cycle, so
 * the real swapchain is parked instead of destroyed. A compatible re-create
 * gets the parked swapchain back; an incompatible one retires it through
 * oldSwapchain, the path Vulkan defines for replacing a live swapchain. */
static VkDevice       g_sc_dev;
static VkSwapchainKHR g_sc_live;
static int            g_sc_parked;
static VkExtent2D     g_sc_extent;
static VkFormat       g_sc_format;
static VkImageUsageFlags g_sc_usage;
static VkPresentModeKHR  g_sc_mode;
static uint32_t       g_sc_min_images;
static int            g_sc_overlay_ok;

static int sc_compatible(const VkSwapchainCreateInfoKHR *ci) {
  return ci->imageExtent.width == g_sc_extent.width &&
         ci->imageExtent.height == g_sc_extent.height &&
         ci->imageFormat == g_sc_format && ci->imageUsage == g_sc_usage &&
         ci->presentMode == g_sc_mode && ci->minImageCount == g_sc_min_images;
}

static void sc_remember(VkDevice dev, VkSwapchainKHR sc, const VkSwapchainCreateInfoKHR *ci) {
  g_sc_dev = dev;
  g_sc_live = sc;
  g_sc_parked = 0;
  g_sc_extent = ci->imageExtent;
  g_sc_format = ci->imageFormat;
  g_sc_usage = ci->imageUsage;
  g_sc_mode = ci->presentMode;
  g_sc_min_images = ci->minImageCount;
}

static VKAPI_ATTR VkResult VKAPI_CALL
shim_CreateSwapchainKHR(VkDevice dev, const VkSwapchainCreateInfoKHR *ci,
                        const VkAllocationCallbacks *alloc, VkSwapchainKHR *out) {
  if (!ci) return real_CreateSwapchainKHR(dev, ci, alloc, out);
  if (g_sc_parked && dev == g_sc_dev && ci->oldSwapchain == VK_NULL_HANDLE &&
      sc_compatible(ci)) {
    g_sc_parked = 0;
    *out = g_sc_live;
    debugLogNote("[vk] vkCreateSwapchainKHR %ux%u -> reuse parked swapchain %p\n",
                 ci->imageExtent.width, ci->imageExtent.height, (void *)g_sc_live);
    return VK_SUCCESS;
  }
  VkSwapchainCreateInfoKHR copy = *ci;
  if (g_surface_usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)
    copy.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;   /* cursor overlay */
  VkSwapchainKHR retire = VK_NULL_HANDLE;
  if (g_sc_parked && dev == g_sc_dev && ci->oldSwapchain == VK_NULL_HANDLE) {
    copy.oldSwapchain = g_sc_live;
    retire = g_sc_live;
  }
  VkResult r = real_CreateSwapchainKHR(dev, &copy, alloc, out);
  debugLogNote("[vk] vkCreateSwapchainKHR %ux%u fmt=%d images=%u mode=%d "
               "transform=0x%x old=%p -> %d\n",
               ci->imageExtent.width, ci->imageExtent.height, (int)ci->imageFormat,
               ci->minImageCount, (int)ci->presentMode, (unsigned)ci->preTransform,
               (void *)copy.oldSwapchain, (int)r);
  if (r == VK_SUCCESS) {
    if (retire != VK_NULL_HANDLE) real_DestroySwapchainKHR(dev, retire, alloc);
    sc_remember(dev, *out, ci);
    g_sc_overlay_ok = (copy.imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0;
  }
  return r;
}

static VKAPI_ATTR void VKAPI_CALL
shim_DestroySwapchainKHR(VkDevice dev, VkSwapchainKHR sc, const VkAllocationCallbacks *alloc) {
  if (sc != VK_NULL_HANDLE && sc == g_sc_live && dev == g_sc_dev) {
    g_sc_parked = 1;
    debugLogNote("[vk] vkDestroySwapchainKHR %p -> parked\n", (void *)sc);
    return;
  }
  debugLogNote("[vk] vkDestroySwapchainKHR %p\n", (void *)sc);
  real_DestroySwapchainKHR(dev, sc, alloc);
}

static VKAPI_ATTR VkResult VKAPI_CALL
shim_GetSurfaceCaps(VkPhysicalDevice pd, VkSurfaceKHR surface,
                    VkSurfaceCapabilitiesKHR *caps) {
  VkResult r = real_GetSurfaceCaps(pd, surface, caps);
  if (r == VK_SUCCESS && caps) g_surface_usage = caps->supportedUsageFlags;
  if (r == VK_SUCCESS && caps &&
      (caps->currentExtent.width == 0 || caps->currentExtent.height == 0)) {
    u32 w = 0, h = 0;
    nwindowGetDimensions(nwindowGetDefault(), &w, &h);
    if (w && h) {
      caps->currentExtent.width = w;
      caps->currentExtent.height = h;
    }
  }
  if (g_caps_log_n++ < 12)
    debugLogNote("[vk] surface caps -> %d extent=%ux%u images=%u..%u transform=0x%x\n",
                 (int)r, caps ? caps->currentExtent.width : 0,
                 caps ? caps->currentExtent.height : 0,
                 caps ? caps->minImageCount : 0, caps ? caps->maxImageCount : 0,
                 caps ? (unsigned)caps->currentTransform : 0);
  return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
shim_GetSurfaceSupport(VkPhysicalDevice pd, uint32_t family, VkSurfaceKHR surface,
                       VkBool32 *supported) {
  VkResult r = real_GetSurfaceSupport(pd, family, surface, supported);
  static unsigned n;
  if (n++ < 6)
    debugLogNote("[vk] surface support family=%u -> %d supported=%u\n",
                 family, (int)r, supported ? (unsigned)*supported : 0);
  return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
shim_AcquireNextImageKHR(VkDevice dev, VkSwapchainKHR sc, uint64_t timeout,
                         VkSemaphore sem, VkFence fence, uint32_t *idx) {
  VkResult r = real_AcquireNextImageKHR(dev, sc, timeout, sem, fence, idx);
  if (r != VK_SUCCESS && g_acquire_fail_n++ < 8)
    debugLogNote("[vk] vkAcquireNextImageKHR -> %d\n", (int)r);
  return r;
}


/* ---- controller cursor overlay ------------------------------------------
 * nx_pointer draws its cursor with GL inside the eglSwapBuffers wrapper, but
 * Unity 6 presents through Vulkan here, so that never runs. Instead, right
 * before each present, copy the cursor's opaque pixels into the swapchain
 * image with vkCmdCopyBufferToImage (one region per horizontal run), between
 * PRESENT_SRC <-> TRANSFER_DST barriers, on the present queue. Unity's wait
 * semaphores move to that submit; the present waits on ours. */
#include "nx_pointer.h"

#define OV_SLOTS 8
#define OV_MAX_REGIONS 2048
typedef struct { uint16_t y, x0, len; } OvSpan;
static struct {
  int failed, ready;
  VkPhysicalDevice pd;
  VkDevice dev;
  VkQueue queue;
  uint32_t family;
  VkCommandPool pool;
  VkCommandBuffer cmd[OV_SLOTS];
  VkSemaphore sem[OV_SLOTS];
  VkFence fence[OV_SLOTS];
  VkBuffer buf[2];
  VkDeviceMemory mem[2];
  const uint8_t *src[2];
  OvSpan *spans[2];
  int nspans[2];
  VkSwapchainKHR sc;
  VkImage images[OV_SLOTS];
  uint32_t nimages;
} g_ov;
static VkBufferImageCopy g_ov_regions[OV_MAX_REGIONS];

static PFN_vkCreateDevice real_CreateDevice;
static PFN_vkGetDeviceQueue real_GetDeviceQueue;
static PFN_vkGetSwapchainImagesKHR real_GetSwapchainImages;

static VKAPI_ATTR VkResult VKAPI_CALL
shim_CreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci,
                  const VkAllocationCallbacks *alloc, VkDevice *out) {
  VkResult r = real_CreateDevice(pd, ci, alloc, out);
  if (r == VK_SUCCESS) { g_ov.pd = pd; g_ov.dev = *out; }
  return r;
}

static VKAPI_ATTR void VKAPI_CALL
shim_GetDeviceQueue(VkDevice dev, uint32_t family, uint32_t index, VkQueue *q) {
  real_GetDeviceQueue(dev, family, index, q);
  if (q && *q && dev == g_ov.dev && !g_ov.queue) { g_ov.queue = *q; g_ov.family = family; }
}

static VKAPI_ATTR VkResult VKAPI_CALL
shim_GetSwapchainImages(VkDevice dev, VkSwapchainKHR sc, uint32_t *count, VkImage *images) {
  VkResult r = real_GetSwapchainImages(dev, sc, count, images);
  if ((r == VK_SUCCESS || r == VK_INCOMPLETE) && images && count && *count <= OV_SLOTS) {
    g_ov.sc = sc;
    g_ov.nimages = *count;
    memcpy(g_ov.images, images, *count * sizeof *images);
  }
  return r;
}

#define OV_FN(name) PFN_##name name##_p = (PFN_##name)real_GetDeviceProcAddr(g_ov.dev, #name)

static int ov_init(void) {
  if (g_ov.ready) return 1;
  if (g_ov.failed || !g_ov.dev || !g_ov.queue || !real_GetDeviceProcAddr) return 0;
  OV_FN(vkCreateCommandPool); OV_FN(vkAllocateCommandBuffers);
  OV_FN(vkCreateSemaphore); OV_FN(vkCreateFence);
  if (!vkCreateCommandPool_p || !vkAllocateCommandBuffers_p ||
      !vkCreateSemaphore_p || !vkCreateFence_p) { g_ov.failed = 1; return 0; }
  VkCommandPoolCreateInfo pci = {
    .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
    .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
    .queueFamilyIndex = g_ov.family,
  };
  VkCommandBufferAllocateInfo cai = {
    .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
    .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = OV_SLOTS,
  };
  VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
  VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
                            .flags = VK_FENCE_CREATE_SIGNALED_BIT };
  if (vkCreateCommandPool_p(g_ov.dev, &pci, NULL, &g_ov.pool) != VK_SUCCESS) goto fail;
  cai.commandPool = g_ov.pool;
  if (vkAllocateCommandBuffers_p(g_ov.dev, &cai, g_ov.cmd) != VK_SUCCESS) goto fail;
  for (int i = 0; i < OV_SLOTS; i++)
    if (vkCreateSemaphore_p(g_ov.dev, &sci, NULL, &g_ov.sem[i]) != VK_SUCCESS ||
        vkCreateFence_p(g_ov.dev, &fci, NULL, &g_ov.fence[i]) != VK_SUCCESS) goto fail;
  g_ov.ready = 1;
  debugLogNote("[vk] cursor overlay ready (queue family %u)\n", g_ov.family);
  return 1;
fail:
  g_ov.failed = 1;
  debugLogNote("[vk] cursor overlay init failed -- cursor hidden\n");
  return 0;
}

/* Upload one cursor bitmap to a host-visible buffer and index its runs. */
static int ov_upload(const NxpCursorImage *img) {
  const int k = img->id & 1;
  if (g_ov.src[k] == img->rgba) return 1;
  OV_FN(vkCreateBuffer); OV_FN(vkGetBufferMemoryRequirements); OV_FN(vkAllocateMemory);
  OV_FN(vkBindBufferMemory); OV_FN(vkMapMemory);
  PFN_vkGetPhysicalDeviceMemoryProperties props_fn = (PFN_vkGetPhysicalDeviceMemoryProperties)
    vkGetInstanceProcAddr(g_surface_instance, "vkGetPhysicalDeviceMemoryProperties");
  if (!vkCreateBuffer_p || !vkGetBufferMemoryRequirements_p || !vkAllocateMemory_p ||
      !vkBindBufferMemory_p || !vkMapMemory_p || !props_fn) return 0;

  const VkDeviceSize size = (VkDeviceSize)img->w * img->h * 4;
  VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                             .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                             .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
  if (vkCreateBuffer_p(g_ov.dev, &bci, NULL, &g_ov.buf[k]) != VK_SUCCESS) return 0;
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements_p(g_ov.dev, g_ov.buf[k], &req);
  VkPhysicalDeviceMemoryProperties mp;
  props_fn(g_ov.pd, &mp);
  const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  uint32_t type = UINT32_MAX;
  for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
    if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) {
      type = i; break;
    }
  if (type == UINT32_MAX) return 0;
  VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                               .allocationSize = req.size, .memoryTypeIndex = type };
  void *map = NULL;
  if (vkAllocateMemory_p(g_ov.dev, &mai, NULL, &g_ov.mem[k]) != VK_SUCCESS ||
      vkBindBufferMemory_p(g_ov.dev, g_ov.buf[k], g_ov.mem[k], 0) != VK_SUCCESS ||
      vkMapMemory_p(g_ov.dev, g_ov.mem[k], 0, size, 0, &map) != VK_SUCCESS) return 0;
  memcpy(map, img->rgba, (size_t)size);   /* stays mapped; coherent */

  int n = 0;
  OvSpan *sp = malloc(sizeof *sp * OV_MAX_REGIONS);
  if (!sp) return 0;
  for (int y = 0; y < img->h && n < OV_MAX_REGIONS; y++) {
    int x = 0;
    while (x < img->w && n < OV_MAX_REGIONS) {
      while (x < img->w && img->rgba[((size_t)y * img->w + x) * 4 + 3] < 128) x++;
      const int x0 = x;
      while (x < img->w && img->rgba[((size_t)y * img->w + x) * 4 + 3] >= 128) x++;
      if (x > x0) sp[n++] = (OvSpan){ (uint16_t)y, (uint16_t)x0, (uint16_t)(x - x0) };
    }
  }
  free(g_ov.spans[k]);
  g_ov.spans[k] = sp;
  g_ov.nspans[k] = n;
  g_ov.src[k] = img->rgba;
  debugLogNote("[vk] cursor %d uploaded %dx%d, %d runs\n", k, img->w, img->h, n);
  return 1;
}

/* Returns the semaphore the present must wait on, or VK_NULL_HANDLE to
 * present unchanged. */
static VkSemaphore ov_draw(VkQueue q, const VkPresentInfoKHR *pi) {
  if (!nxp_cursor_visible() || !g_sc_overlay_ok || pi->swapchainCount != 1 ||
      pi->pSwapchains[0] != g_ov.sc) return VK_NULL_HANDLE;
  if (!g_ov.queue) { g_ov.queue = q; g_ov.family = 0; }   /* single-family device */
  if (q != g_ov.queue) return VK_NULL_HANDLE;
  const uint32_t idx = pi->pImageIndices[0];
  if (idx >= g_ov.nimages || !ov_init()) return VK_NULL_HANDLE;
  NxpCursorImage img;
  if (!nxp_cursor_image(&img) || !ov_upload(&img)) return VK_NULL_HANDLE;
  const int k = img.id & 1;

  int rw = 0, rh = 0;
  nxp_render_size(&rw, &rh);
  float cx = 0, cy = 0;
  nxp_cursor_pos(&cx, &cy);
  if (rw > 0 && rh > 0) {
    cx = cx * g_sc_extent.width / rw;
    cy = cy * g_sc_extent.height / rh;
  }
  const int ox = (int)(cx - img.hot_x), oy = (int)(cy - img.hot_y);
  const int ew = (int)g_sc_extent.width, eh = (int)g_sc_extent.height;

  uint32_t nr = 0;
  for (int i = 0; i < g_ov.nspans[k]; i++) {
    const OvSpan s = g_ov.spans[k][i];
    const int y = oy + s.y;
    int x0 = ox + s.x0, x1 = x0 + s.len;
    if (y < 0 || y >= eh) continue;
    const int skip = x0 < 0 ? -x0 : 0;
    if (x0 < 0) x0 = 0;
    if (x1 > ew) x1 = ew;
    if (x1 <= x0) continue;
    g_ov_regions[nr++] = (VkBufferImageCopy){
      .bufferOffset = ((VkDeviceSize)s.y * img.w + s.x0 + skip) * 4,
      .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
      .imageOffset = { x0, y, 0 },
      .imageExtent = { (uint32_t)(x1 - x0), 1, 1 },
    };
  }
  if (!nr) return VK_NULL_HANDLE;

  OV_FN(vkWaitForFences); OV_FN(vkResetFences); OV_FN(vkResetCommandBuffer);
  OV_FN(vkBeginCommandBuffer); OV_FN(vkEndCommandBuffer); OV_FN(vkCmdPipelineBarrier);
  OV_FN(vkCmdCopyBufferToImage); OV_FN(vkQueueSubmit);
  const int slot = (int)idx;
  if (vkWaitForFences_p(g_ov.dev, 1, &g_ov.fence[slot], VK_TRUE, 100000000ull) != VK_SUCCESS)
    return VK_NULL_HANDLE;
  vkResetFences_p(g_ov.dev, 1, &g_ov.fence[slot]);
  VkCommandBuffer cb = g_ov.cmd[slot];
  vkResetCommandBuffer_p(cb, 0);
  VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                  .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
  vkBeginCommandBuffer_p(cb, &bi);
  VkImageMemoryBarrier b = {
    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
    .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
    .oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
    .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .image = g_ov.images[idx],
    .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
  };
  vkCmdPipelineBarrier_p(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
  vkCmdCopyBufferToImage_p(cb, g_ov.buf[k], g_ov.images[idx],
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, nr, g_ov_regions);
  b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  b.dstAccessMask = 0;
  b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  vkCmdPipelineBarrier_p(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
  vkEndCommandBuffer_p(cb);

  VkPipelineStageFlags stages[8];
  const uint32_t nwait = pi->waitSemaphoreCount < 8 ? pi->waitSemaphoreCount : 8;
  for (uint32_t i = 0; i < nwait; i++) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  VkSubmitInfo si = {
    .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
    .waitSemaphoreCount = nwait, .pWaitSemaphores = pi->pWaitSemaphores,
    .pWaitDstStageMask = stages,
    .commandBufferCount = 1, .pCommandBuffers = &cb,
    .signalSemaphoreCount = 1, .pSignalSemaphores = &g_ov.sem[slot],
  };
  if (vkQueueSubmit_p(q, 1, &si, g_ov.fence[slot]) != VK_SUCCESS) {
    static int warned;
    if (!warned++) debugLogNote("[vk] cursor overlay submit failed\n");
    return VK_NULL_HANDLE;
  }
  return g_ov.sem[slot];
}

static VKAPI_ATTR VkResult VKAPI_CALL
shim_QueuePresentKHR(VkQueue q, const VkPresentInfoKHR *pi) {
  VkPresentInfoKHR copy;
  VkSemaphore cursor_done = pi ? ov_draw(q, pi) : VK_NULL_HANDLE;
  if (cursor_done != VK_NULL_HANDLE) {
    copy = *pi;
    copy.waitSemaphoreCount = 1;
    copy.pWaitSemaphores = &cursor_done;
    pi = &copy;
  }
  VkResult r = real_QueuePresentKHR(q, pi);
  g_present_n++;
  if (g_present_n <= 3 || (g_present_n % 300) == 0)
    debugLogNote("[vk] present #%u -> %d\n", g_present_n, (int)r);
  else if (r != VK_SUCCESS && g_present_fail_n++ < 8)
    debugLogNote("[vk] present #%u FAILED -> %d\n", g_present_n, (int)r);
  return r;
}

static PFN_vkVoidFunction device_override(const char *name, PFN_vkVoidFunction real) {
  if (!real) return NULL;
  if (!strcmp(name, "vkCreateDevice")) {
    real_CreateDevice = (PFN_vkCreateDevice)real;
    return (PFN_vkVoidFunction)shim_CreateDevice;
  }
  if (!strcmp(name, "vkGetDeviceQueue")) {
    real_GetDeviceQueue = (PFN_vkGetDeviceQueue)real;
    return (PFN_vkVoidFunction)shim_GetDeviceQueue;
  }
  if (!strcmp(name, "vkGetSwapchainImagesKHR")) {
    real_GetSwapchainImages = (PFN_vkGetSwapchainImagesKHR)real;
    return (PFN_vkVoidFunction)shim_GetSwapchainImages;
  }
  if (!strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR")) {
    real_GetSurfaceCaps = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)real;
    return (PFN_vkVoidFunction)shim_GetSurfaceCaps;
  }
  if (!strcmp(name, "vkGetPhysicalDeviceSurfaceSupportKHR")) {
    real_GetSurfaceSupport = (PFN_vkGetPhysicalDeviceSurfaceSupportKHR)real;
    return (PFN_vkVoidFunction)shim_GetSurfaceSupport;
  }
  if (!strcmp(name, "vkCreateSwapchainKHR")) {
    real_CreateSwapchainKHR = (PFN_vkCreateSwapchainKHR)real;
    return (PFN_vkVoidFunction)shim_CreateSwapchainKHR;
  }
  if (!strcmp(name, "vkDestroySwapchainKHR")) {
    real_DestroySwapchainKHR = (PFN_vkDestroySwapchainKHR)real;
    return (PFN_vkVoidFunction)shim_DestroySwapchainKHR;
  }
  if (!strcmp(name, "vkAcquireNextImageKHR")) {
    real_AcquireNextImageKHR = (PFN_vkAcquireNextImageKHR)real;
    return (PFN_vkVoidFunction)shim_AcquireNextImageKHR;
  }
  if (!strcmp(name, "vkQueuePresentKHR")) {
    real_QueuePresentKHR = (PFN_vkQueuePresentKHR)real;
    return (PFN_vkVoidFunction)shim_QueuePresentKHR;
  }
  return real;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
shim_GetDeviceProcAddr(VkDevice dev, const char *name) {
  if (!name || !real_GetDeviceProcAddr) return NULL;
  if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)shim_GetDeviceProcAddr;
  return device_override(name, real_GetDeviceProcAddr(dev, name));
}

static PFN_vkVoidFunction shim_override(const char *name) {
  if (!strcmp(name, "vkGetInstanceProcAddr"))
    return (PFN_vkVoidFunction)shim_GetInstanceProcAddr;
  if (!strcmp(name, "vkEnumerateInstanceExtensionProperties"))
    return (PFN_vkVoidFunction)shim_EnumerateInstanceExtensionProperties;
  if (!strcmp(name, "vkCreateInstance"))
    return (PFN_vkVoidFunction)shim_CreateInstance;
  if (!strcmp(name, "vkCreateAndroidSurfaceKHR"))
    return (PFN_vkVoidFunction)shim_CreateAndroidSurfaceKHR;
  if (!strcmp(name, "vkDestroySurfaceKHR"))
    return (PFN_vkVoidFunction)shim_DestroySurfaceKHR;
  return NULL;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
shim_GetInstanceProcAddr(VkInstance instance, const char *name) {
  if (!name) return NULL;
  PFN_vkVoidFunction f = shim_override(name);
  if (f) return f;
  f = vkGetInstanceProcAddr(instance, name);
  if (!f) {
    debugPrintf("[vk] vkGetInstanceProcAddr(%s) -> NULL\n", name);
    return NULL;
  }
  if (!strcmp(name, "vkGetDeviceProcAddr")) {
    real_GetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)f;
    return (PFN_vkVoidFunction)shim_GetDeviceProcAddr;
  }
  return device_override(name, f);
}

void *nx_vk_dlsym(const char *name) {
  if (!name || strncmp(name, "vk", 2)) return NULL;
  void *f = (void *)shim_GetInstanceProcAddr(VK_NULL_HANDLE, name);
  debugPrintf("[vk] dlsym(%s) -> %p\n", name, f);
  return f;
}
#endif /* __SWITCH2__ */
