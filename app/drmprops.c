// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// drmprops: list the properties (with current values and enum names) of every DRM connector, CRTC and plane.
// Read-only; works while another program is the DRM master.   usage: drmprops [/dev/dri/card0]
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#define NLS "%c", 10

static int xioctl(int fd, unsigned long req, void *arg) { int r; do r = ioctl(fd, req, arg); while (r < 0 && (errno == EINTR || errno == EAGAIN)); return r; }

static void props(int fd, uint32_t id, uint32_t type, const char *what) {
    struct drm_mode_obj_get_properties g = {.obj_id = id, .obj_type = type};
    if (xioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &g) || !g.count_props) { printf("%s %u: no properties\n", what, id); return; }
    uint32_t n = g.count_props; uint32_t *ids = calloc(n, 4); uint64_t *vals = calloc(n, 8);
    g.props_ptr = (uintptr_t)ids; g.prop_values_ptr = (uintptr_t)vals;
    if (xioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &g)) { perror("props"); return; }
    printf("%s %u:\n", what, id);
    for (uint32_t i = 0; i < n && i < g.count_props; i++) {
        struct drm_mode_get_property p = {.prop_id = ids[i]};
        if (xioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &p)) continue;
        printf("   %-28s = %llu", p.name, (unsigned long long)vals[i]);
        if ((p.flags & (DRM_MODE_PROP_ENUM | DRM_MODE_PROP_BITMASK)) && p.count_enum_blobs) {
            struct drm_mode_property_enum *e = calloc(p.count_enum_blobs, sizeof *e);
            struct drm_mode_get_property q = {.prop_id = ids[i], .count_enum_blobs = p.count_enum_blobs, .enum_blob_ptr = (uintptr_t)e};
            if (!xioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &q)) {
                printf("  [");
                for (uint32_t k = 0; k < q.count_enum_blobs; k++) printf("%s%llu=%s", k ? ", " : "", (unsigned long long)e[k].value, e[k].name);
                printf("]");
            }
            free(e);
        } else if ((p.flags & DRM_MODE_PROP_RANGE) && p.count_values == 2) {
            uint64_t r[2]; struct drm_mode_get_property q = {.prop_id = ids[i], .count_values = 2, .values_ptr = (uintptr_t)r};
            if (!xioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &q)) printf("  (range %llu..%llu)", (unsigned long long)r[0], (unsigned long long)r[1]);
        }
        printf("%s\n", (p.flags & DRM_MODE_PROP_IMMUTABLE) ? "  (fixed)" : "");
    }
    free(ids); free(vals);
}

int main(int argc, char **argv) {
    int fd = open(argc > 1 ? argv[1] : "/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open"); return 1; }
    struct drm_set_client_cap cap = {.capability = DRM_CLIENT_CAP_UNIVERSAL_PLANES, .value = 1}; xioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap);
    struct drm_set_client_cap cap2 = {.capability = DRM_CLIENT_CAP_ATOMIC, .value = 1}; xioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap2);
    struct drm_mode_card_res res = {0};
    if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) { perror("resources"); return 1; }
    uint32_t conn[16], crtc[16];
    struct drm_mode_card_res r2 = {.connector_id_ptr = (uintptr_t)conn, .count_connectors = res.count_connectors < 16 ? res.count_connectors : 16,
                                   .crtc_id_ptr = (uintptr_t)crtc, .count_crtcs = res.count_crtcs < 16 ? res.count_crtcs : 16};
    if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &r2)) { perror("resources"); return 1; }
    for (uint32_t i = 0; i < r2.count_connectors && i < 16; i++) props(fd, conn[i], DRM_MODE_OBJECT_CONNECTOR, "connector");
    for (uint32_t i = 0; i < r2.count_crtcs && i < 16; i++) props(fd, crtc[i], DRM_MODE_OBJECT_CRTC, "crtc");
    uint32_t planes[64]; struct drm_mode_get_plane_res pr = {.plane_id_ptr = (uintptr_t)planes, .count_planes = 64};
    if (!xioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr))
        for (uint32_t i = 0; i < pr.count_planes && i < 64; i++) {
            uint32_t fmt[64]; struct drm_mode_get_plane gp = {.plane_id = planes[i], .count_format_types = 64, .format_type_ptr = (uintptr_t)fmt};
            if (xioctl(fd, DRM_IOCTL_MODE_GETPLANE, &gp)) continue;
            printf("plane %u: crtc %u fb %u possible_crtcs 0x%x formats:", planes[i], gp.crtc_id, gp.fb_id, gp.possible_crtcs);
            for (uint32_t k = 0; k < gp.count_format_types && k < 64; k++) printf(" %c%c%c%c", fmt[k] & 255, (fmt[k] >> 8) & 255, (fmt[k] >> 16) & 255, (fmt[k] >> 24) & 255);
            printf(NLS);
            if (gp.fb_id || (argc > 2)) props(fd, planes[i], DRM_MODE_OBJECT_PLANE, gp.fb_id ? "plane (in use)" : "plane");
        }
    close(fd);
    return 0;
}
