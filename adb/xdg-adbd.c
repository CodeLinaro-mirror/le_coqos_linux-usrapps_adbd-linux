/*
 * Copyright (C) 2016 Red Hat Inc.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * Changes from Qualcomm Technologies, Inc. are provided under the following license:
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mount.h>

#define CONFIGFS "/sys/kernel/config"
#define GADGET   CONFIGFS "/usb_gadget"
#define GADGET1  GADGET "/g1"
#define VENDOR   "0x18d1"
#define PRODUCT  "0x4E26"

static unsigned int trim_zeros = 1;
static const char* ffs_path;
static const char* ffs_name;
static const char* usb_func_path;
static const char* usb_conf_link;

static int
error (const char *msg)
{
	g_printerr ("Could not start adb: %s\n", msg);
	return 1;
}

static int
write_content (const char *filename,
	       const char *content)
{
	int fd, ret;

	fd = open (filename, O_WRONLY);
	if (fd < 0)
		return fd;
	ret = write (fd, content, strlen (content));
	close (fd);
	return ret;
}

static int
shutdown_udc (void)
{
	char *tmp = NULL;
	int ret = 0;

	if (g_file_get_contents (GADGET1 "/UDC", &tmp, NULL, NULL) &&
	    (strlen (tmp) > 1)) {
		ret = write_content (GADGET1 "/UDC", "\n");
		ret = (ret == 1) ? 0 : -1;
	}

	g_free (tmp);
	return ret;
}

static gboolean
is_last_usb_function (void)
{
	GDir* func_dir;
	const char *entry;
	gboolean ret = TRUE;

	func_dir = g_dir_open (GADGET1 "/functions", 0, NULL);
	if (!func_dir)
		return ret;

	/* check if in USB gadget function directory exist any 'ffs.*'
	 * directory beside current one.
	 */
	do {
		entry = g_dir_read_name (func_dir);

		if (entry &&
		    (strlen (entry) > 4) &&
		    g_strcmp0 (&entry[4], ffs_name)) {
			ret = FALSE;
			break;
		}
	} while (entry);

	g_dir_close (func_dir);
	return ret;
}

/* Based upon
 * https://wiki.linaro.org/LMG/Kernel/AndroidConfigFSGadgets#ADB_gadget_configuration */
static int
start (void)
{
	char *serial;
	char *buf;

	/* Create gadget */
	if (!g_file_test (GADGET, G_FILE_TEST_IS_DIR)) /* no usb gadget framework */
                return 0;
	if (g_mkdir_with_parents (GADGET1, 0755) < 0)
		return error ("failed to create gadget directory");
	/* Set default Vendor and Product IDs */
	if (write_content (GADGET1 "/idVendor", VENDOR) < 0)
		return error ("failed to write vendor");
	if (write_content (GADGET1 "/idProduct", PRODUCT) < 0)
		return error ("failed to write product");
	/* Create English strings and add random deviceID */
	if (g_mkdir_with_parents (GADGET1 "/strings/0x409", 0755) < 0)
		return error ("failed to write English strings");
	if (!g_file_get_contents ("/etc/machine-id", &buf, NULL, NULL))
		return error ("failed to read machine ID");
	serial = buf;
	if (trim_zeros)
		while ((serial[0] == '0') && (serial[1] != '\0'))
			serial++;
	if (write_content (GADGET1 "/strings/0x409/serialnumber", serial) < 0)
		return error ("failed to write serial number");
	g_free (buf);
	/* Product info in English */
	if (write_content (GADGET1 "/strings/0x409/manufacturer", "Freedesktop.org") < 0)
		return error ("failed to write manufacturer");
	if (write_content (GADGET1 "/strings/0x409/product", "adbd gadget") < 0)
		return error ("failed to write product");
	/* Create gadget configuration */
	if (g_mkdir_with_parents (GADGET1 "/configs/c.1/strings/0x409", 0755) < 0)
		return error ("failed to create config1 dir");
	if (write_content (GADGET1 "/configs/c.1/strings/0x409/configuration", "adb") < 0)
		return error ("failed to name configuration");
	//FIXME MaxPower
	/* Create Adb FunctionFS function */
	if (g_mkdir_with_parents (usb_func_path, 0755) < 0)
		return error ("failed create functions dir");
	/* And link it to the gadget configuration */
	if (symlink (usb_func_path, usb_conf_link) < 0)
		return error ("failed to create configuration link");
	/* Start adbd application */
	if (g_mkdir_with_parents (ffs_path, 0755) < 0)
		return error ("failed to create usb-ffs dir");
	if (mount (ffs_name, ffs_path, "functionfs", 0, NULL) < 0)
		return error ("failed to mount functionfs");

	return 0;
}

static char *
find_udc ()
{
	const char *device;
	char *ret_device = NULL;

	device = g_getenv ("ADB_USB_UDC_NAME");
	if (device) {
		char *path = g_strdup_printf ("/sys/class/udc/%s", device);
		if (!g_file_test (path, G_FILE_TEST_IS_DIR)) {
			g_printerr ("User specified UDC '%s' does not exist\n", device);
			device = NULL;
		}
		g_free (path);
		if (device)
			ret_device = g_strdup (device);
	} else {
		/* Pick the first available USB controller,
		* usually this is the one which supports otg.
		* TODO:
		* Implement more accurate search.
		*/
		GDir *udc = g_dir_open ("/sys/class/udc", 0, NULL);
		if (!udc)
			g_printerr ("Failed to open /sys/class/udc");
		device = g_dir_read_name (udc);
		if (device)
			ret_device = g_strdup (device);
		else
			g_printerr ("cannot get udc device name");
		g_dir_close (udc);
	}

	return ret_device;
}

static int
enable (gboolean wait)
{
	char *device;
	char *buf;
	int err = 0;

	if (wait) {
		buf = g_strdup_printf ("%s/ep1", ffs_path);

		/* Wait until adbd service start and open endpoint */
		while (!g_file_test (buf, G_FILE_TEST_EXISTS))
			g_usleep (G_USEC_PER_SEC);

		g_free (buf);
	}
	device = find_udc ();
	if (!device)
		return error ("cannot get udc device name");

	/* if device already enabled - disable it first */
	if (shutdown_udc()) {
		err = error ("can't disable UDC");
		goto error;
	}

	if (write_content (GADGET1 "/UDC", device) < 0)
		err = error ("failed to enable UDC");

error:
	g_free (device);
	return err;
}

static int
stop (void)
{
	gboolean is_last = is_last_usb_function();

	if (!g_file_test (GADGET1, G_FILE_TEST_IS_DIR))
		return 0;

	if (shutdown_udc())
		return error ("failed to disable UDC");

	if (umount (ffs_path) < 0)
		return error ("failed to umount functionfs");
	if (g_rmdir (ffs_path) < 0)
		return error ("failed to remove usb-ffs dir");

	/* Remove the configurations */
	if (g_unlink (usb_conf_link))
		return error ("failed to unlink function");

	if (is_last) {
		if (g_rmdir (GADGET1 "/configs/c.1/strings/0x409") < 0)
			return error ("failed to remove config1 strings dir");
		if (g_rmdir (GADGET1 "/configs/c.1") < 0)
			return error ("failed to remove config1 dir");
	}

	/* Remove function */
	if (g_rmdir (usb_func_path) < 0)
		return error ("failed to remove functions");

	if (is_last) {
		/* Remove gadget strings */
		if (g_rmdir (GADGET1 "/strings/0x409") < 0)
			return error ("failed to remove gadget strings");

		/* Remove gadget */
		if (g_rmdir (GADGET1) < 0)
			return error ("failed to remove gadget");
	} else {
		/* If current USB function wasn't the last re-enable USB gadget
		 * before leave to let another functions continue to work
		 */
		enable (FALSE);
	}

	return 0;
}

int main (int argc, char **argv)
{
	const char *env;

	ffs_path = g_getenv ("ADB_USB_FFS_PATH");
	if (!ffs_path)
		ffs_path = "/dev/usb-ffs/adb";

	ffs_name = g_getenv ("ADB_USB_FFS_NAME");
	if (!ffs_name)
		ffs_name = "adb";

	usb_func_path = g_strdup_printf ("%s/functions/ffs.%s", GADGET1, ffs_name);
	usb_conf_link = g_strdup_printf ("%s/configs/c.1/ffs.%s", GADGET1, ffs_name);

	if (argc < 2)
		return error ("not enough arguments (needs start or stop)");
	if (g_strcmp0 (argv[1], "start") == 0) {
		if ((env = g_getenv ("ADB_RAW_SERIAL")) && !g_strcmp0 (env, "1"))
			trim_zeros = 0;
		return start ();
	}
	if (g_strcmp0 (argv[1], "enable") == 0)
		return enable (TRUE);
	if (g_strcmp0 (argv[1], "stop") == 0)
		return stop ();

	return error ("wrong arguments (needs start, enable or stop)");
}
