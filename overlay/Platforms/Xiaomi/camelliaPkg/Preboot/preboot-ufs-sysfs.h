/* SPDX-License-Identifier: GPL-2.0-only */
/* PID 1 extension: keep the actual payload device's UFS hierarchy awake.
 * No physical-memory/register accesses, storage writes or device unbinds.
 */
#include <limits.h>

/* drm_linear displays decimal numbers only for SIGRTMIN values
 * 100000..104095. Keep these small step codes separate from that wire value.
 */
static int ufs_failure_code = 930;
static int ufs_failure_errno;

static int ufs_setting(const char *root, const char *attribute, const char *value,
                       int required)
{
    char path[PATH_MAX];
    char buffer[128];
    ssize_t length;
    size_t expected = strlen(value);
    int fd;

    if (snprintf(path, sizeof(path), "%s/%s", root, attribute) >= (int)sizeof(path)) {
        ufs_failure_errno = ENAMETOOLONG;
        return -1;
    }
    fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        if (!required && errno == ENOENT)
            return 0;
        ufs_failure_errno = errno;
        log_text("preboot: UFS setting open failed: ");
        log_text(path);
        log_value(" errno=", errno);
        return -1;
    }
    length = write(fd, value, expected);
    if (length != (ssize_t)expected || lseek(fd, 0, SEEK_SET) < 0) {
        ufs_failure_errno = errno ? errno : EIO;
        close(fd);
        return -1;
    }
    length = read(fd, buffer, sizeof(buffer) - 1);
    if (length <= 0) {
        ufs_failure_errno = errno ? errno : EIO;
        close(fd);
        return -1;
    }
    close(fd);
    buffer[length] = 0;
    if (strncmp(buffer, value, expected) != 0 ||
        (buffer[expected] != '\n' && buffer[expected] != 0)) {
        ufs_failure_errno = EPROTO;
        return -1;
    }
    log_text("preboot: UFS pinned ");
    log_text(path);
    log_text("=");
    log_text(buffer);
    return 1;
}


/* The platform device may be renamed (for example to bootdevice). Identify
 * only an ancestor of the actual payload disk, using immutable OF metadata.
 * These are sysfs reads, not accesses to the controller's MMIO registers.
 */
static ssize_t ufs_identity_read(const char *root, const char *attribute,
                                 unsigned char *buffer, size_t capacity)
{
    char path[PATH_MAX];
    unsigned char extra;
    size_t used = 0;
    ssize_t count;
    int fd;

    if (snprintf(path, sizeof(path), "%s/of_node/%s", root, attribute) >=
        (int)sizeof(path)) {
        ufs_failure_errno = ENAMETOOLONG;
        return -1;
    }
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        ufs_failure_errno = errno;
        return -1;
    }
    while (used < capacity) {
        count = read(fd, buffer + used, capacity - used);
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0) {
            ufs_failure_errno = errno;
            close(fd);
            return -1;
        }
        if (!count)
            break;
        used += (size_t)count;
    }
    do {
        count = read(fd, &extra, 1);
    } while (count < 0 && errno == EINTR);
    if (count != 0) {
        ufs_failure_errno = count < 0 ? errno : EOVERFLOW;
        close(fd);
        return -1;
    }
    close(fd);
    return (ssize_t)used;
}

static int ufs_controller_identity(const char *root)
{
    static const unsigned char expected_reg[16] = {
        0, 0, 0, 0, 0x11, 0x27, 0, 0,
        0, 0, 0, 0, 0, 0, 0x23, 0
    };
    static const char expected_compatible[] = "mediatek,ufshci";
    unsigned char compatible[256];
    unsigned char reg[sizeof(expected_reg)];
    char subsystem_path[PATH_MAX];
    char subsystem[PATH_MAX];
    const unsigned char *end;
    size_t offset;
    ssize_t length;
    int found = 0;

    length = ufs_identity_read(root, "compatible", compatible,
                               sizeof(compatible));
    if (length <= 0)
        return 0;
    for (offset = 0; offset < (size_t)length;) {
        end = memchr(compatible + offset, 0, (size_t)length - offset);
        if (!end)
            return 0;
        if ((size_t)(end - compatible - offset) ==
                sizeof(expected_compatible) - 1 &&
            memcmp(compatible + offset, expected_compatible,
                   sizeof(expected_compatible) - 1) == 0)
            found = 1;
        offset = (size_t)(end - compatible) + 1;
    }
    if (!found)
        return 0;

    /* A SCSI child must not be mistaken for the platform controller even
     * if a kernel happens to propagate its parent's OF node to it.
     */
    if (snprintf(subsystem_path, sizeof(subsystem_path), "%s/subsystem", root) >=
        (int)sizeof(subsystem_path))
        return 0;
    if (!realpath(subsystem_path, subsystem) ||
        strcmp(subsystem, "/sys/bus/platform") != 0)
        return 0;

    /* Stock DT root uses two address cells and two size cells:
     * reg = <0 0x11270000 0 0x2300>. Check all 16 big-endian bytes.
     */
    ufs_failure_code = 943;
    length = ufs_identity_read(root, "reg", reg, sizeof(reg));
    if (length != (ssize_t)sizeof(expected_reg) ||
        memcmp(reg, expected_reg, sizeof(reg)) != 0) {
        if (length >= 0)
            ufs_failure_errno = EPROTO;
        log_text("preboot: UFS compatible found but reg identity rejected: ");
        log_text(root);
        log_text("\n");
        return -1;
    }
    ufs_failure_errno = 0;
    return 1;
}

static int ufs_find_controller(const char *device, char *controller)
{
    char current[PATH_MAX];
    char *end;
    int result;

    memcpy(current, device, strlen(device) + 1);
    ufs_failure_code = 932;
    while (strncmp(current, "/sys/devices/", 13) == 0) {
        result = ufs_controller_identity(current);
        if (result < 0)
            return -1;
        if (result > 0) {
            memcpy(controller, current, strlen(current) + 1);
            return 0;
        }
        end = strrchr(current, '/');
        if (!end || end <= current + 12)
            break;
        *end = 0;
    }
    ufs_failure_errno = ENODEV;
    return -1;
}

static int keep_ufs_awake(void)
{
    char device[PATH_MAX];
    char controller[PATH_MAX];
    char current[PATH_MAX];
    char sector[4096] __attribute__((aligned(4096)));
    char *end;
    char *component;
    size_t length;
    int fd;
    int result;

    ufs_failure_code = 930;
    ufs_failure_errno = 0;
    if (!realpath("/sys/class/block/sdc31", device)) {
        ufs_failure_errno = errno;
        return -1;
    }
    log_text("preboot: payload canonical path ");
    log_text(device);
    log_text("\n");
    ufs_failure_code = 931;
    if (strncmp(device, "/sys/devices/", 13) != 0)
        return -1;
    if (ufs_find_controller(device, controller) < 0)
        return -1;
    length = strlen(controller);
    log_text("preboot: UFS controller ");
    log_text(controller);
    log_text("\n");

    // Parent first, then the SCSI LU and block device runtime-PM hierarchy.
    memcpy(current, controller, length + 1);
    ufs_failure_code = 933;
    if (ufs_setting(current, "power/control", "on", 1) < 0)
        return -1;
    // A disabled gating flag alone need not wake already gated clocks.
    // A real read below ungates them before the final module payload read.
    ufs_failure_code = 934;
    if (ufs_setting(controller, "clkgate_enable", "0", 1) < 0)
        return -1;
    ufs_failure_code = 935;
    if (ufs_setting(controller, "clkscale_enable", "0", 0) < 0)
        return -1;
    ufs_failure_code = 936;
    if (ufs_setting(controller, "auto_hibern8", "0", 0) < 0)
        return -1;

    component = device + length;
    ufs_failure_code = 937;
    while (*component) {
        end = strchr(component + 1, '/');
        length = end ? (size_t)(end - device) : strlen(device);
        memcpy(current, device, length);
        current[length] = 0;
        result = ufs_setting(current, "power/control", "on", 0);
        if (result < 0)
            return -1;
        if (!end)
            break;
        component = end;
    }
    // Bypass page cache so this read actually resumes/ungates the UFS path.
    ufs_failure_code = 938;
    fd = open(PAYLOAD_NODE, O_RDONLY | O_DIRECT | O_CLOEXEC);
    if (fd < 0) {
        ufs_failure_errno = errno;
        return -1;
    }
    ufs_failure_code = 939;
    result = pread(fd, sector, sizeof(sector), 0) == sizeof(sector) ? 0 : -1;
    if (result < 0)
        ufs_failure_errno = errno ? errno : EIO;
    close(fd);
    if (result < 0)
        return -1;
    log_text("preboot: UFS awake, runtime PM and clock gating pinned; O_DIRECT read passed\n");
    return 0;
}
