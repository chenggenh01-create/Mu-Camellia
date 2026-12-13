// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal PID 1 for the camellia pre-Android UEFI handoff.
 *
 * This program runs directly from initramfs. It prepares only the kernel
 * interfaces needed by drm_linear and uefi_jump, then hands control to UEFI.
 * It does not mount Android, start Magisk, or open an ADB connection.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <dirent.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/usb/functionfs.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef SYS_finit_module
#define SYS_finit_module 273
#endif

#ifndef SYS_delete_module
#define SYS_delete_module 106
#endif

#define DRM_DEV_PATH "/sys/class/drm/card0/dev"
#define DRM_NODE     "/dev/dri/card0"
#define PAYLOAD_DEV_PATH "/sys/class/block/sdc31/dev"
#define PAYLOAD_NODE     "/dev/block/sdc31"
#define PAYLOAD_BYTES    0x4000000UL
#define MODULE_PATH  "/uefi_jump.ko"
#define FD_PATH      "/uefi.fd"
#define JUMP_ARGS \
	"fd_path=" FD_PATH " payload_path=" PAYLOAD_NODE \
	" payload_bytes=67108864 jump=1 contig_fb=0 hb=0"
#define MAPDUMP_ARGS \
	"fd_path=" FD_PATH " jump=0 contig_fb=0 hb=0 mapdump=1"
#define USB_READY_FD "/tmp/camellia-usb-ready.fd"
#define USB_JUMP_ARGS \
	"fd_path=" USB_READY_FD " payload_path=" PAYLOAD_NODE \
	" payload_bytes=67108864 jump=1 contig_fb=0 hb=0"

static int log_fd = -1;
static pid_t drm_pid = -1;
static int module_errno;

static size_t text_len(const char *text)
{
	size_t length = 0;

	while (text[length] != '\0')
		length++;
	return length;
}

static void write_fd(int fd, const char *text)
{
	ssize_t ignored;

	if (fd < 0)
		return;

	ignored = write(fd, text, text_len(text));
	(void)ignored;
}

static void write_hex(int fd, uint64_t value)
{
	char buffer[20];
	static const char digits[] = "0123456789abcdef";
	size_t index = sizeof(buffer) - 1;
	int started = 0;

	buffer[index] = '\0';
	do {
		unsigned int digit = (unsigned int)(value & 0xfU);

		buffer[--index] = digits[digit];
		value >>= 4;
		started = 1;
	} while (value != 0 || !started);

	buffer[--index] = 'x';
	buffer[--index] = '0';
	write_fd(fd, &buffer[index]);
	write_fd(fd, "\n");
}

static void log_text(const char *text)
{
	write_fd(log_fd, text);
}

static void log_value(const char *name, int64_t value)
{
	write_fd(log_fd, name);
	if (value < 0) {
		write_fd(log_fd, "-");
		write_hex(log_fd, (uint64_t)(-value));
	} else {
		write_hex(log_fd, (uint64_t)value);
	}
}

static void sleep_ms(unsigned int milliseconds)
{
	struct timespec delay;

	delay.tv_sec = milliseconds / 1000U;
	delay.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	while (nanosleep(&delay, &delay) < 0 && errno == EINTR)
		;
}

static int make_dir(const char *path)
{
	if (mkdir(path, 0755) == 0 || errno == EEXIST)
		return 0;
	return -1;
}

static int make_node(const char *path, mode_t mode, unsigned int major,
		     unsigned int minor)
{
	dev_t device = makedev(major, minor);

	unlink(path);
	return mknod(path, mode, device);
}

static int mount_early_filesystems(void)
{
	make_dir("/proc");
	make_dir("/sys");
	make_dir("/dev");
	make_dir("/dev/dri");
	make_dir("/dev/block");
	make_dir("/tmp");

	if (mount("proc", "/proc", "proc", 0, NULL) < 0 && errno != EBUSY)
		return -1;
	if (mount("sysfs", "/sys", "sysfs", 0, NULL) < 0 && errno != EBUSY)
		return -1;
	if (mount("tmpfs", "/dev", "tmpfs", 0, "mode=0755") < 0 &&
	    errno != EBUSY)
		return -1;

	make_dir("/dev/dri");
	make_dir("/dev/block");
	if (make_node("/dev/console", S_IFCHR | 0600, 5, 1) < 0)
		return -1;
	if (make_node("/dev/null", S_IFCHR | 0666, 1, 3) < 0)
		return -1;
	if (make_node("/dev/kmsg", S_IFCHR | 0600, 1, 11) < 0)
		return -1;

	return 0;
}

static int read_device_numbers(const char *path, unsigned int *major_out,
			       unsigned int *minor_out)
{
	char buffer[64];
	char *separator;
	char *end;
	ssize_t length;
	long major_value;
	long minor_value;
	int fd;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;

	length = read(fd, buffer, sizeof(buffer) - 1);
	close(fd);
	if (length <= 0)
		return -1;
	buffer[length] = '\0';

	separator = strchr(buffer, ':');
	if (separator == NULL)
		return -1;
	*separator = '\0';

	errno = 0;
	major_value = strtol(buffer, &end, 10);
	if (errno != 0 || end == buffer || major_value < 0)
		return -1;

	errno = 0;
	minor_value = strtol(separator + 1, &end, 10);
	if (errno != 0 || end == separator + 1 || minor_value < 0)
		return -1;

	*major_out = (unsigned int)major_value;
	*minor_out = (unsigned int)minor_value;
	return 0;
}

static int wait_for_drm(unsigned int timeout_ms)
{
	unsigned int waited = 0;
	unsigned int major;
	unsigned int minor;

	while (waited < timeout_ms) {
		if (read_device_numbers(DRM_DEV_PATH, &major, &minor) == 0) {
			if (make_node(DRM_NODE, S_IFCHR | 0666, major, minor) == 0) {
				log_text("preboot: created /dev/dri/card0\n");
				return 0;
			}
			log_value("preboot: mknod card0 errno=", errno);
		}
		sleep_ms(100);
		waited += 100;
	}

	log_text("preboot: timeout waiting for DRM card0\n");
	return -1;
}

static int wait_for_payload_block(unsigned int timeout_ms)
{
	unsigned int waited = 0;
	unsigned int major;
	unsigned int minor;

	while (waited < timeout_ms) {
		if (read_device_numbers(PAYLOAD_DEV_PATH, &major, &minor) == 0) {
			if (make_node(PAYLOAD_NODE, S_IFBLK | 0600,
				      major, minor) == 0) {
				log_text("preboot: created /dev/block/sdc31\n");
				return 0;
			}
			log_value("preboot: mknod payload errno=", errno);
		}
		sleep_ms(100);
		waited += 100;
	}

	log_text("preboot: timeout waiting for payload partition\n");
	return -1;
}

static int start_linear_framebuffer(void)
{
	pid_t child;
	int status = 0;
	int tries;

	child = fork();
	if (child < 0) {
		log_value("preboot: fork drm_linear errno=", errno);
		return -1;
	}
	if (child == 0) {
		char *const argv[] = {
			"/drm_linear",
			"/dev/dri/card0",
			"0xFFFF0000",
			NULL
		};

		if (log_fd >= 0) {
			dup2(log_fd, STDOUT_FILENO);
			dup2(log_fd, STDERR_FILENO);
		}
		execv(argv[0], argv);
		_exit(127);
	}

	drm_pid = child;
	for (tries = 0; tries < 30; tries++) {
		sleep_ms(100);
		if (waitpid(child, &status, WNOHANG) == child) {
			log_value("preboot: drm_linear exited status=", status);
			return -1;
		}
	}

	log_text("preboot: drm_linear is active\n");
	return 0;
}

static int set_status_color(int signal_number)
{
	if (drm_pid <= 0)
		return -1;
	if (kill(drm_pid, signal_number) < 0)
		return -1;
	sleep_ms(200);
	return 0;
}

static int set_status_code(int code)
{
	union sigval value;

	if (drm_pid <= 0)
		return -1;
	value.sival_int = code;
	if (sigqueue(drm_pid, SIGRTMIN, value) < 0)
		return -1;
	sleep_ms(200);
	return 0;
}

static int load_uefi_jump(const char *arguments, int expect_return)
{
	int fd;
	int result;

	fd = open(MODULE_PATH, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		log_value("preboot: open uefi_jump.ko errno=", errno);
		return -1;
	}

	log_text("preboot: calling finit_module\n");
	result = (int)syscall(SYS_finit_module, fd, arguments, 0);
	if (result < 0) {
		module_errno = errno;
		log_value("preboot: finit_module errno=", module_errno);
		close(fd);
		return -1;
	}

	close(fd);
	if (expect_return) {
		log_text("preboot: finit_module returned successfully\n");
		return 0;
	}
	log_text("preboot: finit_module returned unexpectedly\n");
	return -1;
}

static int unload_uefi_jump(void)
{
	int result;

	result = (int)syscall(SYS_delete_module, "uefi_jump", O_NONBLOCK);
	if (result < 0) {
		log_value("preboot: delete_module errno=", errno);
		return -1;
	}
	log_text("preboot: mapdump module unloaded\n");
	return 0;
}

static _Noreturn void halt_forever(void)
{
	log_text("preboot: halted; hold VolDown+Power to enter fastboot\n");
	for (;;)
		pause();
}

#include "preboot-ufs-sysfs.h"

/* The release kernel has CONFIG_USB_MTK_HDRC and CONFIG_USB_CONFIGFS_F_FS.
 * The USB2 controller can switch off its PHY when its gadget is unbound.
 * Keep a control-only gadget bound until the jump. No bulk/interrupt
 * endpoints or QMU requests are allocated to this FunctionFS function.
 */
#define USB_CONFIGFS "/sys/kernel/config"
#define USB_GADGET USB_CONFIGFS "/usb_gadget/camellia_preboot"
#define USB_FFS "/dev/usb-ffs-camellia"
#define USB_FD_BYTES 0x200000U
#define USB_MARKER_OFFSET 0x1ff000U
static const unsigned char marker_off[] =
	"CAMELLIA-USB-HO1" "\0\0\0\0" "MUSB-EP0-V01";
static const unsigned char marker_on[] =
	"CAMELLIA-USB-HO1" "RADY" "MUSB-EP0-V01";

static int usb_write_once(int fd, const void *buf, size_t size)
{
	ssize_t ret;
	do {
		ret = write(fd, buf, size);
	} while (ret < 0 && errno == EINTR);
	return ret == (ssize_t)size ? 0 : -1;
}

static int usb_attr_write(const char *path, const char *value)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	int ret;
	if (fd < 0)
		return -1;
	ret = usb_write_once(fd, value, strlen(value));
	close(fd);
	return ret;
}

static int usb_attr_read(const char *path, char *out, size_t size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n;
	if (fd < 0)
		return -1;
	do {
		n = read(fd, out, size - 1);
	} while (n < 0 && errno == EINTR);
	close(fd);
	if (n < 0 || (size_t)n == size - 1)
		return -1;
	while (n && (out[n-1] == '\n' || out[n-1] == '\r'))
		--n;
	out[n] = 0;
	return 0;
}

/* Find the UDC by the physical identity of its platform ancestor. The
 * vendor's child may be named musb-hdrc or musb-hdrc.N by Linux.
 */
static int usb_find_udc(char *name, size_t size)
{
	static const unsigned char reg[32] = {
		0,0,0,0,0x11,0x20,0,0, 0,0,0,0,0,1,0,0,
		0,0,0,0,0x11,0xe4,0,0, 0,0,0,0,0,1,0,0
	};
	static const char compatible[] = "mediatek,mt6833-usb20";
	unsigned char buf[64];
	char path[PATH_MAX], ancestor[PATH_MAX];
	struct dirent *entry;
	DIR *dir = opendir("/sys/class/udc");
	int found = 0;
	if (!dir)
		return -1;
	while ((entry = readdir(dir)) != NULL) {
		if (entry->d_name[0] == '.' || strlen(entry->d_name) >= size)
			continue;
		snprintf(path, sizeof(path), "/sys/class/udc/%s", entry->d_name);
		if (!realpath(path, ancestor) || strncmp(ancestor, "/sys/devices/", 13))
			continue;
		for (;;) {
			char *slash;
			if (ufs_identity_read(ancestor, "compatible", buf, sizeof(buf)) ==
			    (ssize_t)sizeof(compatible) &&
			    !memcmp(buf, compatible, sizeof(compatible)) &&
			    ufs_identity_read(ancestor, "reg", buf, sizeof(buf)) == (ssize_t)sizeof(reg) &&
			    !memcmp(buf, reg, sizeof(reg))) {
				strcpy(name, entry->d_name);
				found++;
				break;
			}
			slash = strrchr(ancestor, '/');
			if (!slash || slash <= ancestor + 4)
				break;
			*slash = 0;
		}
	}
	closedir(dir);
	return found == 1 ? 0 : -1;
}

struct handoff_ffs_desc {
	struct usb_functionfs_descs_head_v2 head;
	uint32_t fs_count;
	uint32_t hs_count;
	struct usb_interface_descriptor fs;
	struct usb_interface_descriptor hs;
} __attribute__((packed));

static int usb_bind_control_only(const char *udc)
{
	const struct usb_interface_descriptor iface = {
		.bLength = USB_DT_INTERFACE_SIZE, .bDescriptorType = USB_DT_INTERFACE,
		.bNumEndpoints = 0, .bInterfaceClass = USB_CLASS_VENDOR_SPEC
	};
	const struct handoff_ffs_desc descriptors = {
		.head = {.magic = htole32(FUNCTIONFS_DESCRIPTORS_MAGIC_V2),
			 .length = htole32(sizeof(descriptors)),
			 .flags = htole32(FUNCTIONFS_HAS_FS_DESC | FUNCTIONFS_HAS_HS_DESC)},
		.fs_count = htole32(1), .hs_count = htole32(1), .fs = iface, .hs = iface
	};
	const struct usb_functionfs_strings_head strings = {
		.magic = htole32(FUNCTIONFS_STRINGS_MAGIC), .length = htole32(sizeof(strings))
	};
	int ep0;
	if (make_dir(USB_CONFIGFS) ||
	    (mount("none", USB_CONFIGFS, "configfs", 0, NULL) < 0 && errno != EBUSY) ||
	    mkdir(USB_GADGET, 0755) < 0 ||
	    usb_attr_write(USB_GADGET "/idVendor", "0x1209") ||
	    usb_attr_write(USB_GADGET "/idProduct", "0x0002") ||
	    mkdir(USB_GADGET "/strings/0x409", 0755) < 0 ||
	    usb_attr_write(USB_GADGET "/strings/0x409/manufacturer", "Camellia") ||
	    usb_attr_write(USB_GADGET "/strings/0x409/product", "Camellia Linux handoff") ||
	    usb_attr_write(USB_GADGET "/strings/0x409/serialnumber", "camellia00000001") ||
	    mkdir(USB_GADGET "/configs/c.1", 0755) < 0 ||
	    mkdir(USB_GADGET "/functions/ffs.camellia", 0755) < 0 ||
	    make_dir(USB_FFS) || mount("camellia", USB_FFS, "functionfs", 0, NULL) < 0)
		return -1;
	ep0 = open(USB_FFS "/ep0", O_RDWR | O_CLOEXEC);
	if (ep0 < 0)
		return -1;
	if (usb_write_once(ep0, &descriptors, sizeof(descriptors)) ||
	    usb_write_once(ep0, &strings, sizeof(strings)) ||
	    symlink(USB_GADGET "/functions/ffs.camellia", USB_GADGET "/configs/c.1/ffs.camellia") < 0 ||
	    usb_attr_write(USB_GADGET "/UDC", udc)) {
		close(ep0);
		return -1;
	}
	/* PID 1 holds this fd across finit_module; close would unbind FFS. */
	return ep0;
}

static int usb_speed_matches(const char *udc, int want_online)
{
	char path[384], speed[32], suspended[8], bound[256];
	snprintf(path, sizeof(path), "/sys/class/udc/%s/current_speed", udc);
	if (usb_attr_read(path, speed, sizeof(speed)))
		return 0;
	if (!want_online)
		return !strcmp(speed, "UNKNOWN");
	if (strcmp(speed, "high-speed") && strcmp(speed, "full-speed"))
		return 0;
	if (usb_attr_read(USB_GADGET "/UDC", bound, sizeof(bound)) || strcmp(bound, udc))
		return 0;
	/* Configfs calls composite_dev_prepare, which installs this file on
	 * gadget->dev. This device and the class UDC share the MUSB parent.
	 * The vendor driver does not maintain the class "state" on suspend.
	 * Composite tracks suspend even before SET_CONFIGURATION, when FFS
	 * alone would not receive suspend/resume events. Missing means skip.
	 */
	snprintf(path, sizeof(path), "/sys/class/udc/%s/device/gadget/suspended", udc);
	return !usb_attr_read(path, suspended, sizeof(suspended)) && !strcmp(suspended, "0");
}

#include <sys/mman.h>
#include "../Include/LoanPages.h"

static unsigned char owned[LOAN_END-LOAN_MIN];
static void select_runs(LoanTable *t)
{
    unsigned i=0;
    while (i<sizeof(owned)) {
        if (!owned[i]) { ++i; continue; }
        unsigned start=i;
        while (i<sizeof(owned) && owned[i]) ++i;
        start=(start+511U)&~511U;
        unsigned end=i&~511U;
        if (end<=start) continue;
        LoanRun r={LOAN_MIN+start,end-start};
        for (unsigned j=0;j<LOAN_RUNS;j++) {
            if (r.Count>t->Runs[j].Count) {
                LoanRun tmp=t->Runs[j]; t->Runs[j]=r; r=tmp;
            }
        }
    }
    for (unsigned j=0;j<LOAN_RUNS && t->Runs[j].Count;j++) {
        t->Count++; t->Pages+=t->Runs[j].Count;
    }
    t->Magic=LOAN_MAGIC;
    t->Check=LoanHash(t);
}

// PID 1 keeps these private pages locked through the non-returning jump.
static int prepare_loan(LoanTable *t)
{
    const size_t bytes=(size_t)LOAN_PAGE_LIMIT*4096;
    if (sysconf(_SC_PAGESIZE)!=4096) return 1;
    FILE *mem=fopen("/proc/meminfo","r");
    char line[160];
    unsigned long available=0;
    if (!mem) return 9;
    while (fgets(line,sizeof(line),mem))
        if (sscanf(line,"MemAvailable: %lu",&available)==1) break;
    fclose(mem);
    if (available < bytes/1024+1048576UL) return 9;
    int fd=open("/proc/self/pagemap",O_RDONLY|O_CLOEXEC);
    if (fd<0) return 2;
    unsigned char *base=mmap(NULL,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if (base==MAP_FAILED) { close(fd); return 3; }
    int result=4;
    if (mlock(base,bytes)) goto done;
    for (unsigned i=0;i<LOAN_PAGE_LIMIT;i++) base[(size_t)i*4096]=1;
    for (unsigned pass=0;pass<2;pass++) {
        uint64_t entries[512];
        for (unsigned i=0;i<LOAN_PAGE_LIMIT;i+=512) {
            result=5;
            if (pread(fd,entries,sizeof(entries),((uintptr_t)base/4096+i)*8)!=sizeof(entries)) goto done;
            for (unsigned j=0;j<512;j++) {
                uint64_t e=entries[j], pfn=e&((1ULL<<55)-1);
                result=6;
                if ((e>>62)!=2 || !pfn) goto done;
                if (pfn<LOAN_MIN || pfn>=LOAN_END) continue;
                volatile LoanWord *ptr=(volatile LoanWord *)(base+(size_t)(i+j)*4096);
                LoanWord tag=LOAN_MAGIC^pfn;
                result=7;
                if (owned[pfn-LOAN_MIN]!=pass) goto done;
                if (!pass) { ptr[0]=tag; ptr[511]=~tag; }
                else if (ptr[0]!=tag || ptr[511]!=~tag) goto done;
                owned[pfn-LOAN_MIN]++;
            }
        }
    }
    for (unsigned i=0;i<sizeof(owned);i++) if (owned[i]==1) goto done;
    select_runs(t);
    result=LoanValid(t)?0:8;
done:
    close(fd);
    if (result) { memset(t,0,sizeof(*t)); munmap(base,bytes); }
    return result;
}
#define FB_DT "/sys/firmware/devicetree/base/reserved-memory/camellia-fb@9c000000/"
static int linear_status;
static int fb_reservation(void)
{
    unsigned char reg[17], expected[16]={ [4]=0x9c, [12]=1 };
    char line[512], label[128];
    unsigned long long start,end;
    int left=0,right=0;
    int fd=open(FB_DT "reg",O_RDONLY|O_CLOEXEC);
    if(fd<0) return 1;
    ssize_t n=read(fd,reg,sizeof(reg));
    close(fd);
    if(n!=16 || memcmp(reg,expected,16) || access(FB_DT "no-map",F_OK)) return 2;
    FILE *fp=fopen("/proc/iomem","r");
    if(!fp) return 3;
    while(fgets(line,sizeof(line),fp)) {
        if(sscanf(line,"%llx-%llx : %127[^\n]",&start,&end,label)!=3) continue;
        if(start<0x9d000000ULL && end>=0x9c000000ULL) { fclose(fp); return 4; }
        if(strcmp(label,"System RAM")) continue;
        if(end==0x9bffffffULL) left=1;
        if(start==0x9d000000ULL) right=1;
    }
    int bad=ferror(fp);
    fclose(fp);
    return (!bad && left && right) ? 0 : 5;
}

static int snapshot_layout(int out)
{
    LoanTable t={0};
    char msg[512]={0};
    int status=prepare_loan(&t);
    linear_status=fb_reservation();
    int n=snprintf(msg,sizeof(msg),"MAP512\nFB RESERVE STATUS %d\nLOAN STATUS %d RUNS %u PAGES %u\n",linear_status,status,t.Count,t.Pages);
    for (unsigned i=0;i<t.Count;i++)
        n+=snprintf(msg+n,sizeof(msg)-n,"HIGH PFN %x %x\n",t.Runs[i].First,t.Runs[i].Count);
    return pwrite(out,msg,sizeof(msg),USB_MARKER_OFFSET+32)!=sizeof(msg) ||
           pwrite(out,&t,sizeof(t),USB_MARKER_OFFSET+LOAN_OFFSET)!=sizeof(t);
}

/* The module copies the entire FD immediately before jumping and checks
 * its CRC. The final DATA page is outside the FV; the pristine FD stays
 * the fallback even after a short write to the temporary copy.
 */
static int usb_make_ready_fd(const char *source, const char *dest)
{
	struct stat st;
	unsigned char buf[16384], marker[sizeof(marker_off) - 1];
	ssize_t n;
	size_t remaining = USB_FD_BYTES;
	int out = -1, ok = -1;
	int in = open(source, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (in < 0)
		return -1;
	if (fstat(in, &st) || !S_ISREG(st.st_mode) || st.st_size != USB_FD_BYTES ||
	    pread(in, marker, sizeof(marker), USB_MARKER_OFFSET) != (ssize_t)sizeof(marker) ||
	    memcmp(marker, marker_off, sizeof(marker)))
		goto done;
	out = open(dest, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (out < 0)
		goto done;
	while (remaining) {
		size_t want = remaining > sizeof(buf) ? sizeof(buf) : remaining;
		do {
			n = read(in, buf, want);
		} while (n < 0 && errno == EINTR);
		if (n <= 0 || usb_write_once(out, buf, (size_t)n))
			goto done;
		remaining -= (size_t)n;
	}
	if (snapshot_layout(out) || pwrite(out, marker_on + 16, 4, USB_MARKER_OFFSET + 16) != 4 ||
	    pread(out, marker, sizeof(marker), USB_MARKER_OFFSET) != (ssize_t)sizeof(marker) ||
	    memcmp(marker, marker_on, sizeof(marker)))
		goto done;
	ok = 0;
done:
	close(in);
	if (out >= 0) {
		if (close(out) < 0)
			ok = -1;
		if (ok)
			unlink(dest);
	}
	return ok;
}

static const char *usb_jump_args(void)
{
	char udc[256];
	int i, ep0;

	if (usb_find_udc(udc, sizeof(udc)) < 0 || !usb_speed_matches(udc, 0))
		goto fallback;
	ep0 = usb_bind_control_only(udc);
	if (ep0 < 0)
		goto fallback;
	/* In the matching MUSB driver a USB reset changes UNKNOWN to high- or
	 * full-speed. Windows need not load a driver for this control-only
	 * interface before the UEFI host tool can talk to the next gadget.
	 */
	for (i = 0; i < 50; i++) {
		if (usb_speed_matches(udc, 1)) {
			sleep_ms(40);
			if (usb_speed_matches(udc, 1))
				break;
		}
		sleep_ms(100);
	}
	if (i < 50 && !usb_make_ready_fd(FD_PATH, USB_READY_FD) &&
	    usb_speed_matches(udc, 1)) {
		log_text("preboot: EP0-only Linux MUSB bus reset observed, handing off\n");
		if (!linear_status)
            return "fd_path=" USB_READY_FD " payload_path=" PAYLOAD_NODE
                   " payload_bytes=67108864 jump=1 contig_fb=1 hb=0";
        return USB_JUMP_ARGS;
	}
	usb_attr_write(USB_GADGET "/UDC", "\n");
	close(ep0);
fallback:
	log_text("preboot: USB handoff unavailable, continuing with default FD\n");
	return JUMP_ARGS;
}

int main(void)
{
	int console;

	if (mount_early_filesystems() < 0) {
		halt_forever();
	}

	if (setsid() < 0 && errno != EPERM)
		return 1;

	console = open("/dev/console", O_RDWR | O_CLOEXEC);
	if (console >= 0) {
		dup2(console, STDIN_FILENO);
		dup2(console, STDOUT_FILENO);
		dup2(console, STDERR_FILENO);
	}

	log_fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	log_text("preboot: camellia PID 1 started\n");

	if (access(FD_PATH, R_OK) < 0) {
		log_value("preboot: UEFI FD missing errno=", errno);
		halt_forever();
	}
	if (access(MODULE_PATH, R_OK) < 0) {
		log_value("preboot: uefi_jump.ko missing errno=", errno);
		halt_forever();
	}

	if (wait_for_drm(30000U) < 0)
		halt_forever();
	if (wait_for_payload_block(30000U) < 0)
		halt_forever();
	if (start_linear_framebuffer() < 0)
		halt_forever();

	sleep_ms(1200);
	if (set_status_color(SIGUSR1) < 0) {
		log_text("preboot: cannot paint green status\n");
		halt_forever();
	}
	if (load_uefi_jump(MAPDUMP_ARGS, 1) < 0) {
		if (module_errno >= 1000 && module_errno <= 4094)
			set_status_code(100000 + (module_errno - 1000));
		else if (module_errno >= 201 && module_errno <= 208)
			set_status_code(module_errno);
		else
			set_status_code(100000 + (module_errno > 0 && module_errno <= 4095 ? module_errno : 940));
		halt_forever();
	}
	if (set_status_color(SIGALRM) < 0) {
		log_text("preboot: cannot paint cyan status\n");
		halt_forever();
	}
	sleep_ms(1200);
	if (unload_uefi_jump() < 0) {
		set_status_code(100941);
		halt_forever();
	}

	if (keep_ufs_awake() < 0) {
        log_value("preboot: UFS failure step=", ufs_failure_code);
        log_value("preboot: UFS failure errno=", ufs_failure_errno);
        set_status_code(100000 + ufs_failure_code);
        halt_forever();
    }

	const char *jump_args = usb_jump_args();
    cpu_set_t boot_cpu;
    CPU_ZERO(&boot_cpu);
    CPU_SET(0, &boot_cpu);
    if (sched_setaffinity(0, sizeof(boot_cpu), &boot_cpu) || sched_getcpu() != 0) {
        log_text("preboot: cannot bind to MADT CPU0\n");
        set_status_code(100943);
        halt_forever();
    }
    if (load_uefi_jump(jump_args, 0) < 0) {
		if (module_errno >= 1000 && module_errno <= 4094)
			set_status_code(100000 + (module_errno - 1000));
		else if (module_errno >= 201 && module_errno <= 208)
			set_status_code(module_errno);
		else
			set_status_code(100000 + (module_errno > 0 && module_errno <= 4095 ? module_errno : 942));
		halt_forever();
	}

	halt_forever();
}
