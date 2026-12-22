/* The app's Vulkan entry points as pointers (vk_dyn.c fills them), so that the Vulkan loader can be the system's or a
 * custom GPU driver's (libadrenotools). Force-included (-include) in the renderer's sources with VK_NO_PROTOTYPES,
 * which leaves vulkan.h's types and removes its prototypes: `vkCreateInstance(...)` then calls the pointer of that name. */
#pragma once
#ifndef _GNU_SOURCE   /* the sources define it before their first include; this one comes first */
#define _GNU_SOURCE 1
#endif
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR 1
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include "vk_dyn_funcs.h"

#ifdef __cplusplus
extern "C" {
#endif
#define H2_VK_DECL(n) extern PFN_##n n;
H2_VK_FUNCS(H2_VK_DECL)
#undef H2_VK_DECL
/* Opens the Vulkan loader (a custom driver if one is set in <internal>/vkdrivers/active.txt, else the system's) and
 * binds the pointers; 0 on success. Before the first Vulkan call. */
int h2_vk_dyn_init(const char *internal_dir);
/* The custom driver in use ("" for the system's) */
const char *h2_vk_dyn_driver(void);
#ifdef __cplusplus
}
#endif
