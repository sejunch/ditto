/*
 * vkload.exe: a Windows program that does not import vulkan-1.dll but
 * loads it itself, as programs built with volk do: LoadLibraryA, then
 * vkGetInstanceProcAddr from GetProcAddress and everything else through
 * it.  winrun has to hand such a program to winrun-linux before it starts
 * (user/w64/vulkan.c finds the DLL's name in its file).  It makes an
 * instance, prints the first physical device ("vkload: 장치 NAME") and
 * exits with 0 when all of that worked.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"

#define VK_NO_PROTOTYPES
#include "../inc/vulkan/vulkan_core.h"

IMP HMODULE WINAPI LoadLibraryA(const char *);

int _fltused;

static int run(void)
{
    HMODULE m = LoadLibraryA("vulkan-1.dll");
    PFN_vkGetInstanceProcAddr gipa = m ? (PFN_vkGetInstanceProcAddr)GetProcAddress(m, "vkGetInstanceProcAddr") : NULL;
    if (!gipa) {
        printf("vkload: vulkan-1.dll을 불러오지 못했습니다\n");
        return 1;
    }
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "vkload",
                             .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst = NULL;
    VkResult r = create ? create(&ci, NULL, &inst) : VK_ERROR_INITIALIZATION_FAILED;
    if (r != VK_SUCCESS) {
        printf("vkload: vkCreateInstance가 %d\n", (int)r);
        return 2;
    }
    PFN_vkEnumeratePhysicalDevices enum_devs = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
    VkPhysicalDevice dev = NULL;
    uint32_t n = 1;
    if (!enum_devs || !props || !destroy || enum_devs(inst, &n, &dev) < 0 || !n || !dev) {
        printf("vkload: 장치가 없습니다\n");
        return 3;
    }
    VkPhysicalDeviceProperties p;
    props(dev, &p);
    printf("vkload: 장치 %s\n", p.deviceName);
    destroy(inst, NULL);
    return 0;
}

IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);

void start(void)
{
    int argc, si = 0;
    char **argv, **envp;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    exit(run());
}
