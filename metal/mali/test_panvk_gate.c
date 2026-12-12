// SPDX-License-Identifier: MIT
// Manual PanVK submission test through the GPU host-call gate. It maps stub.bin, synthesizes
// the xs_config page, sets ONEIOS_GPU_GATE, dlopens a built libvulkan_panfrost.so, creates a
// logical device, records a 4 KiB vkCmdFillBuffer, submits it with a fence, and reads the BO back.
// It does not install seccomp. Build it in Termux against Vulkan headers, then run with
// XS_STUB_BIN=<stub.bin> PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 ./test_panvk_gate <libvulkan_panfrost.so>.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#define XS_GPU_OFF 0x100ull
#define XS_CONFIG_OFF 0x10000ull
#define XS_CONFIG_MAGIC 0x4f4e45494f534750ull

typedef PFN_vkVoidFunction (VKAPI_PTR *PFN_icd_gipa)(VkInstance, const char *);

static int read_file(const char *path, void *dst, size_t cap)
{
   int fd = open(path, O_RDONLY | O_CLOEXEC);
   if (fd < 0) return -1;
   size_t got = 0;
   for (;;) {
      ssize_t n = read(fd, (char *)dst + got, cap - got);
      if (n < 0) { close(fd); return -1; }
      if (n == 0) break;
      got += (size_t)n;
      if (got == cap) break;
   }
   close(fd);
   return (int)got;
}

static void set_gate_env(const char *stub)
{
   const size_t region_size = 0x11000;
   unsigned char *region = mmap(NULL, region_size, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
   if (region == MAP_FAILED) { perror("mmap"); exit(1); }
   int n = read_file(stub, region, 0x10000);
   if (n <= 0) { fprintf(stderr, "read %s failed\n", stub); exit(1); }
   if (mprotect(region, (size_t)((n + 4095) & ~4095), PROT_READ | PROT_EXEC) < 0) {
      perror("mprotect"); exit(1);
   }
   const uintptr_t base = (uintptr_t)region;
   volatile uint64_t *cfg = (volatile uint64_t *)(base + XS_CONFIG_OFF);
   cfg[0] = base;
   cfg[5] = XS_CONFIG_MAGIC;
   cfg[6] = base + XS_GPU_OFF;
   char text[32];
   snprintf(text, sizeof text, "0x%llx", (unsigned long long)(base + XS_GPU_OFF));
   setenv("ONEIOS_GPU_GATE", text, 1);
}

#define LOAD_DEV(dev, gdpa, name) \
   PFN_##name name = (PFN_##name)gdpa(dev, #name); \
   if (!name) { fprintf(stderr, "missing %s\n", #name); return 1; }

int main(int argc, char **argv)
{
   setbuf(stdout, NULL);
   const char *libpath = argc > 1 ? argv[1] : "./libvulkan_panfrost.so";
   const char *stub = getenv("XS_STUB_BIN");
   if (!stub || !*stub) stub = "build/android/stub.bin";
   set_gate_env(stub);

   void *lib = dlopen(libpath, RTLD_NOW | RTLD_LOCAL);
   if (!lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }
   PFN_icd_gipa gipa = (PFN_icd_gipa)dlsym(lib, "vk_icdGetInstanceProcAddr");
   if (!gipa) { fprintf(stderr, "no gipa\n"); return 1; }

   PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                             .pApplicationName = "panvk-submit-gate",
                             .apiVersion = VK_API_VERSION_1_3 };
   VkInstanceCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                               .pApplicationInfo = &app };
   VkInstance inst = NULL;
   VkResult r = create(&ci, NULL, &inst);
   printf("vkCreateInstance: %d\n", r);
   if (r != VK_SUCCESS) return 1;

   PFN_vkEnumeratePhysicalDevices ed = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
   PFN_vkGetPhysicalDeviceQueueFamilyProperties gqf =
      (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
   PFN_vkGetPhysicalDeviceProperties gp =
      (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
   PFN_vkGetPhysicalDeviceMemoryProperties gmp =
      (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
   PFN_vkCreateDevice cd = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
   PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");

   uint32_t count = 0;
   r = ed(inst, &count, NULL);
   printf("devices: %d n=%u\n", r, count);
   if (r != VK_SUCCESS || count < 1) return 1;
   VkPhysicalDevice phys = NULL;
   r = ed(inst, &count, &phys);
   if (r != VK_SUCCESS) return 1;
   VkPhysicalDeviceProperties props;
   gp(phys, &props);
   printf("device: %s\n", props.deviceName);

   uint32_t qcount = 0;
   gqf(phys, &qcount, NULL);
   VkQueueFamilyProperties *qprops = calloc(qcount, sizeof(*qprops));
   gqf(phys, &qcount, qprops);
   uint32_t qfi = UINT32_MAX;
   for (uint32_t i = 0; i < qcount; i++) {
      printf("queue family %u: flags=0x%x count=%u\n", i, qprops[i].queueFlags, qprops[i].queueCount);
      if (qprops[i].queueCount && (qprops[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))) {
         qfi = i;
         break;
      }
   }
   free(qprops);
   if (qfi == UINT32_MAX) { fprintf(stderr, "no graphics/compute queue\n"); return 1; }

   float priority = 1.0f;
   VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                   .queueFamilyIndex = qfi, .queueCount = 1,
                                   .pQueuePriorities = &priority };
   VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                              .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci };
   VkDevice dev = NULL;
   r = cd(phys, &dci, NULL, &dev);
   printf("vkCreateDevice: %d\n", r);
   if (r != VK_SUCCESS) return 1;

   LOAD_DEV(dev, gdpa, vkGetDeviceQueue);
   LOAD_DEV(dev, gdpa, vkCreateBuffer);
   LOAD_DEV(dev, gdpa, vkGetBufferMemoryRequirements);
   LOAD_DEV(dev, gdpa, vkAllocateMemory);
   LOAD_DEV(dev, gdpa, vkBindBufferMemory);
   LOAD_DEV(dev, gdpa, vkMapMemory);
   LOAD_DEV(dev, gdpa, vkUnmapMemory);
   LOAD_DEV(dev, gdpa, vkCmdFillBuffer);
   LOAD_DEV(dev, gdpa, vkDestroyBuffer);
   LOAD_DEV(dev, gdpa, vkFreeMemory);
   LOAD_DEV(dev, gdpa, vkCreateCommandPool);
   LOAD_DEV(dev, gdpa, vkAllocateCommandBuffers);
   LOAD_DEV(dev, gdpa, vkBeginCommandBuffer);
   LOAD_DEV(dev, gdpa, vkEndCommandBuffer);
   LOAD_DEV(dev, gdpa, vkCreateFence);
   LOAD_DEV(dev, gdpa, vkQueueSubmit);
   LOAD_DEV(dev, gdpa, vkWaitForFences);
   LOAD_DEV(dev, gdpa, vkQueueWaitIdle);
   LOAD_DEV(dev, gdpa, vkDestroyFence);
   LOAD_DEV(dev, gdpa, vkDestroyCommandPool);
   LOAD_DEV(dev, gdpa, vkDestroyDevice);

   VkQueue queue = NULL;
   vkGetDeviceQueue(dev, qfi, 0, &queue);

   VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                              .size = 4096,
                              .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                              .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
   VkBuffer buf = NULL;
   r = vkCreateBuffer(dev, &bci, NULL, &buf);
   printf("vkCreateBuffer: %d\n", r);
   if (r != VK_SUCCESS) return 1;
   VkMemoryRequirements mreq;
   vkGetBufferMemoryRequirements(dev, buf, &mreq);
   VkPhysicalDeviceMemoryProperties mp;
   gmp(phys, &mp);
   uint32_t mt = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      if (!(mreq.memoryTypeBits & (1u << i))) continue;
      if (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) { mt = i; break; }
   }
   if (mt == UINT32_MAX) { fprintf(stderr, "no host-visible memory type\n"); return 1; }
   VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                               .allocationSize = mreq.size, .memoryTypeIndex = mt };
   VkDeviceMemory mem = NULL;
   r = vkAllocateMemory(dev, &mai, NULL, &mem);
   printf("vkAllocateMemory: %d size=%llu type=%u\n", r, (unsigned long long)mreq.size, mt);
   if (r != VK_SUCCESS) return 1;
   r = vkBindBufferMemory(dev, buf, mem, 0);
   printf("vkBindBufferMemory: %d\n", r);
   if (r != VK_SUCCESS) return 1;

   VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .queueFamilyIndex = qfi };
   VkCommandPool pool = NULL;
   r = vkCreateCommandPool(dev, &pci, NULL, &pool);
   printf("vkCreateCommandPool: %d\n", r);
   if (r != VK_SUCCESS) return 1;

   VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                      .commandPool = pool,
                                      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                      .commandBufferCount = 1 };
   VkCommandBuffer cb = NULL;
   r = vkAllocateCommandBuffers(dev, &ai, &cb);
   printf("vkAllocateCommandBuffers: %d\n", r);
   if (r != VK_SUCCESS) return 1;

   VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
   r = vkBeginCommandBuffer(cb, &bi);
   printf("vkBeginCommandBuffer: %d\n", r);
   if (r != VK_SUCCESS) return 1;
   vkCmdFillBuffer(cb, buf, 0, 4096, 0x12345678);
   r = vkEndCommandBuffer(cb);
   printf("vkEndCommandBuffer: %d\n", r);
   if (r != VK_SUCCESS) return 1;

   VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
   VkFence fence = NULL;
   r = vkCreateFence(dev, &fci, NULL, &fence);
   printf("vkCreateFence: %d\n", r);
   if (r != VK_SUCCESS) return 1;

   VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                       .commandBufferCount = 1, .pCommandBuffers = &cb };
   r = vkQueueSubmit(queue, 1, &si, fence);
   printf("vkQueueSubmit: %d\n", r);
   if (r == VK_SUCCESS) {
      r = vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
      printf("vkWaitForFences: %d\n", r);
      r = vkQueueWaitIdle(queue);
      printf("vkQueueWaitIdle: %d\n", r);
      if (r == VK_SUCCESS) {
         void *ptr = NULL;
         r = vkMapMemory(dev, mem, 0, 4096, 0, &ptr);
         printf("vkMapMemory: %d ptr=%p\n", r, ptr);
         if (r == VK_SUCCESS) {
            uint32_t *w = ptr;
            printf("fill: w0=0x%08x w1023=0x%08x\n", w[0], w[1023]);
            vkUnmapMemory(dev, mem);
         }
      }
   }

   vkDestroyFence(dev, fence, NULL);
   vkDestroyBuffer(dev, buf, NULL);
   vkFreeMemory(dev, mem, NULL);
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyDevice(dev, NULL);

   return 0;
}
