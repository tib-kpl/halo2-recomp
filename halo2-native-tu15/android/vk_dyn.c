/* Loads the Vulkan loader the app draws with: the system's libvulkan.so, or a custom GPU driver imported from the
 * settings menu (SettingsMenu.java, VulkanDriver.java), opened through libadrenotools (Adreno GPUs only).
 *
 *   <files>/vkdrivers/active.txt   "folder\nlibrary.so\nname\n" of the driver to use (absent: the system's)
 *   <files>/vkdrivers/<folder>/    the driver's .so
 *   <files>/vkdrivers/starting     made here, removed by MainActivity once frames are shown: if it is still there at
 *                                  the next start, that driver never got to draw and is switched off (active.failed)
 */
#include "vk_dyn.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <adrenotools/driver.h>

#define H2_VK_DEF(n) PFN_##n n;
H2_VK_FUNCS(H2_VK_DEF)
#undef H2_VK_DEF

static char s_driver[256];

static int bind_all(void *lib)
{
    int missing = 0;
#define H2_VK_BIND(n) if (!(n = (PFN_##n)dlsym(lib, #n))) { fprintf(stderr, "[VK] missing %s\n", #n); missing++; }
    H2_VK_FUNCS(H2_VK_BIND)
#undef H2_VK_BIND
    return missing;
}

static int read_active(const char *dir, char *folder, char *lib, char *name, size_t n)
{
    char p[1024];
    FILE *f;
    snprintf(p, sizeof p, "%s/vkdrivers/active.txt", dir);
    if (!(f = fopen(p, "r"))) return 0;
    folder[0] = lib[0] = name[0] = 0;
    if (!fgets(folder, (int)n, f) || !fgets(lib, (int)n, f)) { fclose(f); return 0; }
    if (!fgets(name, (int)n, f)) name[0] = 0;
    fclose(f);
    folder[strcspn(folder, "\r\n")] = lib[strcspn(lib, "\r\n")] = name[strcspn(name, "\r\n")] = 0;
    return folder[0] && lib[0];
}

const char *h2_vk_dyn_driver(void) { return s_driver; }

int h2_vk_dyn_init(const char *internal_dir)
{
    char folder[256], lib[256], name[256], p[1024], q[1024];
    void *h = NULL;
    const char *hooks = getenv("H2_NATIVE_LIB_DIR");
    s_driver[0] = 0;
    if (internal_dir && hooks && read_active(internal_dir, folder, lib, name, sizeof folder)) {
        struct stat sb;
        snprintf(p, sizeof p, "%s/vkdrivers/starting", internal_dir);
        if (stat(p, &sb) == 0) {        /* the last start with this driver never drew a frame: off */
            snprintf(p, sizeof p, "%s/vkdrivers/active.txt", internal_dir);
            snprintf(q, sizeof q, "%s/vkdrivers/active.failed", internal_dir);
            rename(p, q);
            snprintf(p, sizeof p, "%s/vkdrivers/starting", internal_dir);
            unlink(p);
            fprintf(stderr, "[VK] the custom driver %s did not start last time: using the system's\n", name);
        } else {
            FILE *f;
            if ((f = fopen(p, "w")) != NULL) fclose(f);
            snprintf(p, sizeof p, "%s/vkdrivers/%s/", internal_dir, folder);
            fprintf(stderr, "[VK] custom driver %s (%s%s), hooks in %s\n", name, p, lib, hooks);
            h = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM, NULL, hooks, p, lib, NULL, NULL);
            if (h && bind_all(h) == 0) { snprintf(s_driver, sizeof s_driver, "%s", name); return 0; }
            fprintf(stderr, "[VK] the custom driver did not load: using the system's\n");
            snprintf(p, sizeof p, "%s/vkdrivers/starting", internal_dir);
            unlink(p);
        }
    }
    h = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "[VK] libvulkan.so: %s\n", dlerror()); return 1; }
    return bind_all(h) ? 2 : 0;
}
