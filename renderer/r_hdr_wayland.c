/* Keep SDL_syswm's native window headers and generated Wayland interfaces out of the renderer's unity builds. */
#include "r_hdr_display.h"
#if defined(BZ_HDR_WAYLAND) && defined(SDL_VIDEO_DRIVER_WAYLAND)
#include <SDL2/SDL_syswm.h>
#include <stdio.h>
#include <unistd.h>
#include "color-management-v1.h"
#include "frog-color-management-v1.h"
#include "color-management-v1.inc"
#include "frog-color-management-v1.inc"

typedef struct wp_image_description_info_v1 imageInfo_t;
typedef struct wp_image_description_v1 imageDesc_t;
typedef struct wp_color_manager_v1 manager_t;
typedef struct wp_color_management_surface_feedback_v1 feedback_t;

static struct {
    struct wl_registry *registry;
    manager_t *manager;
    struct wp_color_management_surface_v1 *surface;
    feedback_t *feedback;
    imageDesc_t *preferred, *pq;
    imageInfo_t *info;
    struct frog_color_management_factory_v1 *factory;
    struct frog_color_managed_surface *frog;
    uint32_t manager_id, factory_id, maximum, reference, target, peak;
    bool parametric, st2084, bt2020, ready, removed;
} wayland_hdr;

/* Proxy creation alone says nothing about the output. Wait for the complete preferred image description. */
static void HDR_InfoDone(void *data, imageInfo_t *info) {
    uint32_t const peak = wayland_hdr.target ? wayland_hdr.target : wayland_hdr.maximum;
    wayland_hdr.peak = wayland_hdr.reference && peak > wayland_hdr.reference ? peak : 0;
    wp_image_description_info_v1_destroy(info);
    wayland_hdr.info = NULL;
    if (!wayland_hdr.peak) fprintf(stderr, "HDR: compositor reports no headroom on this display. Using SDR\n");
}

static void HDR_Luminances(void *data, imageInfo_t *info, uint32_t min, uint32_t max, uint32_t reference) {
    wayland_hdr.maximum = max;
    wayland_hdr.reference = reference;
}

static void HDR_Target(void *data, imageInfo_t *info, uint32_t min, uint32_t max) { wayland_hdr.target = max; }

/* get_preferred_parametric never needs an ICC profile. Consume all events in the v1 listener contract. */
static void HDR_ICC(void *data, imageInfo_t *info, int32_t fd, uint32_t size) { close(fd); }
static void HDR_IgnoreValue(void *data, imageInfo_t *info, uint32_t value) {}
static void HDR_IgnorePrimaries(void *data, imageInfo_t *info, int32_t rx, int32_t ry, int32_t gx, int32_t gy,
                                int32_t bx, int32_t by, int32_t wx, int32_t wy) {}

static struct wp_image_description_info_v1_listener const hdr_info = {
    .done = HDR_InfoDone, .icc_file = HDR_ICC, .primaries = HDR_IgnorePrimaries, .primaries_named = HDR_IgnoreValue,
    .tf_power = HDR_IgnoreValue, .tf_named = HDR_IgnoreValue, .luminances = HDR_Luminances,
    .target_primaries = HDR_IgnorePrimaries, .target_luminance = HDR_Target,
    .target_max_cll = HDR_IgnoreValue, .target_max_fall = HDR_IgnoreValue,
};

static void HDR_Failed(void *data, imageDesc_t *desc, uint32_t cause, char const *message) {
    fprintf(stderr, "HDR: compositor rejected image description (%u, %s). Using SDR\n", cause, message);
}

/* The compositor may finish either request first. A client-created description cannot be queried. */
static void HDR_Ready(void *data, imageDesc_t *desc, uint32_t identity) {
    if (desc == wayland_hdr.pq) {
        wayland_hdr.ready = true;
        return;
    }
    wayland_hdr.info = wp_image_description_v1_get_information(desc);
    wp_image_description_info_v1_add_listener(wayland_hdr.info, &hdr_info, NULL);
}

static struct wp_image_description_v1_listener const hdr_description = { HDR_Failed, HDR_Ready };

/* Drop stale replies and stop PQ immediately when the window moves or the desktop changes HDR settings. */
static void HDR_Preferred(void *data, feedback_t *feedback, uint32_t identity) {
    if (wayland_hdr.info) wp_image_description_info_v1_destroy(wayland_hdr.info);
    if (wayland_hdr.preferred) wp_image_description_v1_destroy(wayland_hdr.preferred);
    wayland_hdr.info = NULL;
    wayland_hdr.target = wayland_hdr.maximum = wayland_hdr.reference = wayland_hdr.peak = 0;
    wayland_hdr.preferred = wp_color_management_surface_feedback_v1_get_preferred_parametric(feedback);
    wp_image_description_v1_add_listener(wayland_hdr.preferred, &hdr_description, NULL);
}

static struct wp_color_management_surface_feedback_v1_listener const hdr_feedback = { HDR_Preferred };

/* Gamescope's older protocol supplies the active transfer function and small-area maximum in cd/m² directly. */
static void HDR_Metadata(void *data, struct frog_color_managed_surface *surface, uint32_t tf,
                         uint32_t rx, uint32_t ry, uint32_t gx, uint32_t gy, uint32_t bx, uint32_t by,
                         uint32_t wx, uint32_t wy, uint32_t peak, uint32_t min, uint32_t sustained) {
    wayland_hdr.peak = tf == FROG_COLOR_MANAGED_SURFACE_TRANSFER_FUNCTION_ST2084_PQ ? peak : 0;
    if (!wayland_hdr.peak) fprintf(stderr, "HDR: Gamescope reports no PQ headroom. Using SDR\n");
}

static struct frog_color_managed_surface_listener const hdr_frog = { HDR_Metadata };

static void HDR_Intent(void *data, manager_t *manager, uint32_t intent) {}
static void HDR_CapsDone(void *data, manager_t *manager) {}
static void HDR_Feature(void *data, manager_t *manager, uint32_t feature) {
    if (feature == WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC) wayland_hdr.parametric = true;
}
static void HDR_Transfer(void *data, manager_t *manager, uint32_t tf) {
    if (tf == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ) wayland_hdr.st2084 = true;
}
static void HDR_Primaries(void *data, manager_t *manager, uint32_t primaries) {
    if (primaries == WP_COLOR_MANAGER_V1_PRIMARIES_BT2020) wayland_hdr.bt2020 = true;
}
static struct wp_color_manager_v1_listener const hdr_caps = { HDR_Intent, HDR_Feature, HDR_Transfer, HDR_Primaries, HDR_CapsDone };

static void HDR_Global(void *data, struct wl_registry *registry, uint32_t name, char const *interface, uint32_t version) {
    if (!strcmp(interface, wp_color_manager_v1_interface.name) && !wayland_hdr.manager) {
        wayland_hdr.manager_id = name;
        wayland_hdr.manager = wl_registry_bind(registry, name, &wp_color_manager_v1_interface, 1);
        wp_color_manager_v1_add_listener(wayland_hdr.manager, &hdr_caps, NULL);
    } else if (!strcmp(interface, frog_color_management_factory_v1_interface.name) && !wayland_hdr.factory) {
        wayland_hdr.factory_id = name;
        wayland_hdr.factory = wl_registry_bind(registry, name, &frog_color_management_factory_v1_interface, 1);
    }
}

static void HDR_Remove(void *data, struct wl_registry *registry, uint32_t name) {
    if (name == (wayland_hdr.frog ? wayland_hdr.factory_id : wayland_hdr.manager_id)) wayland_hdr.removed = true;
}

static struct wl_registry_listener const hdr_registry = { HDR_Global, HDR_Remove };

/* Perceptual intent is mandatory. Ask only for named features the compositor explicitly advertised. */
static void HDR_SetupSurface(struct wl_surface *surface) {
    struct wp_image_description_creator_params_v1 *params = wp_color_manager_v1_create_parametric_creator(wayland_hdr.manager);
    wp_image_description_creator_params_v1_set_tf_named(params, WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ);
    wp_image_description_creator_params_v1_set_primaries_named(params, WP_COLOR_MANAGER_V1_PRIMARIES_BT2020);
    wayland_hdr.pq = wp_image_description_creator_params_v1_create(params);
    wp_image_description_v1_add_listener(wayland_hdr.pq, &hdr_description, NULL);
    wayland_hdr.surface = wp_color_manager_v1_get_surface(wayland_hdr.manager, surface);
    wayland_hdr.feedback = wp_color_manager_v1_get_surface_feedback(wayland_hdr.manager, surface);
    wp_color_management_surface_feedback_v1_add_listener(wayland_hdr.feedback, &hdr_feedback, NULL);
    HDR_Preferred(NULL, wayland_hdr.feedback, 0);
}

bool R_HDRRequest10(void) {
    char const *driver = SDL_GetCurrentVideoDriver();
    return driver && !strcmp(driver, "wayland");
}

/* SDL owns the display and dispatches the default event queue. Round trips only at startup, never per frame. */
void R_HDRDisplayInit(SDL_Window *window) {
    SDL_SysWMinfo info;
    int r = 0, g = 0, b = 0;
    SDL_VERSION(&info.version);
    SDL_GL_GetAttribute(SDL_GL_RED_SIZE, &r);
    SDL_GL_GetAttribute(SDL_GL_GREEN_SIZE, &g);
    SDL_GL_GetAttribute(SDL_GL_BLUE_SIZE, &b);
    if (r < 10 || g < 10 || b < 10 || !SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_WAYLAND) {
        fprintf(stderr, "HDR: native 10-bit Wayland drawable unavailable (RGB %d/%d/%d). Using SDR\n", r, g, b);
        return;
    }
    struct wl_display *display = info.info.wl.display;
    wayland_hdr.registry = wl_display_get_registry(display);
    wl_registry_add_listener(wayland_hdr.registry, &hdr_registry, NULL);
    if (wl_display_roundtrip(display) < 0 || wl_display_roundtrip(display) < 0) {
        fprintf(stderr, "HDR: Wayland discovery failed. Using SDR\n");
    } else if (wayland_hdr.parametric && wayland_hdr.st2084 && wayland_hdr.bt2020) {
        HDR_SetupSurface(info.info.wl.surface);
    } else if (wayland_hdr.factory) {
        wayland_hdr.frog = frog_color_management_factory_v1_get_color_managed_surface(wayland_hdr.factory, info.info.wl.surface);
        frog_color_managed_surface_add_listener(wayland_hdr.frog, &hdr_frog, NULL);
    } else fprintf(stderr, "HDR: compositor offers no supported PQ protocol. Using SDR\n");
}

float R_HDRDisplayPeak(void) {
    if (wayland_hdr.removed || (!wayland_hdr.frog && !wayland_hdr.ready)) return 0;
    return (float)wayland_hdr.peak;
}

/* These requests are double-buffered with the next wl_surface commit made by SDL_GL_SwapWindow. */
void R_HDRSignal(bool enabled) {
    if (wayland_hdr.surface) {
        if (enabled) wp_color_management_surface_v1_set_image_description(wayland_hdr.surface, wayland_hdr.pq, WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
        else wp_color_management_surface_v1_unset_image_description(wayland_hdr.surface);
    } else if (wayland_hdr.frog) {
        uint32_t const tf = enabled ? FROG_COLOR_MANAGED_SURFACE_TRANSFER_FUNCTION_ST2084_PQ : FROG_COLOR_MANAGED_SURFACE_TRANSFER_FUNCTION_UNDEFINED;
        uint32_t const primaries = enabled ? FROG_COLOR_MANAGED_SURFACE_PRIMARIES_REC2020 : FROG_COLOR_MANAGED_SURFACE_PRIMARIES_UNDEFINED;
        frog_color_managed_surface_set_known_transfer_function(wayland_hdr.frog, tf);
        frog_color_managed_surface_set_known_container_color_volume(wayland_hdr.frog, primaries);
    }
}

/* Release only our proxies, before SDL destroys the native window. */
void R_HDRDisplayShutdown(void) {
    if (wayland_hdr.info) wp_image_description_info_v1_destroy(wayland_hdr.info);
    if (wayland_hdr.preferred) wp_image_description_v1_destroy(wayland_hdr.preferred);
    if (wayland_hdr.feedback) wp_color_management_surface_feedback_v1_destroy(wayland_hdr.feedback);
    if (wayland_hdr.surface) wp_color_management_surface_v1_destroy(wayland_hdr.surface);
    if (wayland_hdr.pq) wp_image_description_v1_destroy(wayland_hdr.pq);
    if (wayland_hdr.manager) wp_color_manager_v1_destroy(wayland_hdr.manager);
    if (wayland_hdr.frog) frog_color_managed_surface_destroy(wayland_hdr.frog);
    if (wayland_hdr.factory) frog_color_management_factory_v1_destroy(wayland_hdr.factory);
    if (wayland_hdr.registry) wl_registry_destroy(wayland_hdr.registry);
    memset(&wayland_hdr, 0, sizeof(wayland_hdr));
}
#endif
