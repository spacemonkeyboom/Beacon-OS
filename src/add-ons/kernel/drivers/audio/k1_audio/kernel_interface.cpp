/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Device manager glue for the K1 audio driver: binds to the SSPA0 FDT node
 * at 0xd4026000 (vendor Linux "ky,ky-i2s0", mainline "spacemit,k1-i2s";
 * the vendor U-Boot DT that Beacon receives only has the same block as
 * spi0 "ky,x1-spi" / "spacemit,k1x-spi", usually disabled), publishes
 * audio/hmulti/k1_audio/<n> and forwards the device hooks to the
 * multi_audio layer. Adapted from Beacon's pwmdac_jh7110/kernel_interface.cpp
 * (MIT; FDT attach pattern of Beacon's dwmac/dw_mmc drivers, module split of
 * Haiku's virtio_sound, MIT). K1 only (riscv_soc_is_k1()).
 */


#include "K1Audio.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include <bus/FDT.h>
#include <driver_settings.h>

#include <arch/riscv64/arch_memory_attr.h>
#include <arch/riscv64/beacon_k1_board.h>


device_manager_info* gDeviceManager;


extern "C" bool
k1_audio_verbose(void)
{
	static int32 sVerbose = -1;
	if (sVerbose < 0) {
		void* handle = load_driver_settings(K1_AUDIO_SETTINGS);
		sVerbose = 0;
		if (handle != NULL) {
			sVerbose = get_driver_boolean_parameter(handle, "verbose", false,
				true) ? 1 : 0;
			unload_driver_settings(handle);
		}
	}
	return sVerbose == 1;
}


static const char* const kCompatibles[] = {
	"ky,ky-i2s0",			// Orange Pi RV2 vendor Linux DT
	"spacemit,k1-i2s",		// mainline Linux
	"spacemit,spacemit-i2s0",	// RT-Thread K1 BSP
	"ky,x1-spi",			// vendor U-Boot DT (same block, as spi0)
	"spacemit,k1x-spi",		// Milk-V Jupiter vendor U-Boot DT
	NULL
};


static bool
get_fdt(device_node* fdtNode, fdt_device_module_info*& module,
	fdt_device*& device)
{
	return gDeviceManager->get_driver(fdtNode, (driver_module_info**)&module,
		(void**)&device) == B_OK && device != NULL;
}


static bool
string_list_contains(const char* list, int length, const char* string)
{
	for (const char* it = list; it < list + length; it += strlen(it) + 1) {
		if (strcmp(it, string) == 0)
			return true;
	}
	return false;
}


static bool
matches(fdt_device_module_info* module, fdt_device* device)
{
	int length = 0;
	const char* list = (const char*)module->get_prop(device, "compatible",
		&length);
	if (list == NULL)
		return false;
	for (int i = 0; kCompatibles[i] != NULL; i++) {
		if (string_list_contains(list, length, kCompatibles[i]))
			return true;
	}
	return false;
}


static bool
is_disabled(fdt_device_module_info* module, fdt_device* device)
{
	int length = 0;
	const char* status = (const char*)module->get_prop(device, "status",
		&length);
	return status != NULL && strcmp(status, "okay") != 0
		&& strcmp(status, "ok") != 0;
}


//! Copies the DT root "model" (e.g. "ky x1 orangepi-rv2 board").
static void
root_model(device_node* node, char* model, size_t size)
{
	model[0] = '\0';
	device_node* root = NULL;
	device_node* current = gDeviceManager->get_parent_node(node);
	while (current != NULL) {
		const char* bus;
		if (gDeviceManager->get_attr_string(current, B_DEVICE_BUS, &bus,
				false) != B_OK || strcmp(bus, "fdt") != 0) {
			break;
		}
		if (root != NULL)
			gDeviceManager->put_node(root);
		root = current;
		current = gDeviceManager->get_parent_node(current);
	}
	if (current != NULL)
		gDeviceManager->put_node(current);
	if (root == NULL)
		return;

	fdt_device_module_info* module;
	fdt_device* device;
	if (get_fdt(root, module, device)) {
		int length = 0;
		const char* value = (const char*)module->get_prop(device, "model",
			&length);
		if (value != NULL && length > 0)
			strlcpy(model, value, min_c((size_t)length + 1, size));
	}
	gDeviceManager->put_node(root);
}


static bool
driver_disabled()
{
	void* handle = load_driver_settings(K1_AUDIO_SETTINGS);
	if (handle == NULL)
		return false;
	bool enabled = get_driver_boolean_parameter(handle, "k1_audio", true,
		true);
	unload_driver_settings(handle);
	return !enabled;
}


// #pragma mark - driver hooks


static float
k1audio_supports_device(device_node* parent)
{
	const char* bus;
	if (gDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0) {
		return 0.0f;
	}
	if (!riscv_soc_is_k1())
		return 0.0f;

	fdt_device_module_info* module;
	fdt_device* device;
	if (!get_fdt(parent, module, device) || !matches(module, device))
		return 0.0f;
	uint64 base = 0, size = 0;
	if (!module->get_reg(device, 0, &base, &size) || base != kK1Sspa0Base)
		return 0.0f;	// spi1 / i2s1 share the compatibles

	const char* name = module->get_name(device);
	if (driver_disabled()) {
		TRACE_K1("probe %s: 0.0 (disabled by the settings file: k1_audio "
			"off)\n", name != NULL ? name : "?");
		return 0.0f;
	}
	TRACE_K1("probe %s: 0.8 (SSPA0 at %#" B_PRIx64 "%s)\n",
		name != NULL ? name : "?", base, is_disabled(module, device)
			? ", DT status disabled: attaching anyway" : "");
	return 0.8f;
}


static status_t
k1audio_register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "K1 audio (HDMI; ES8323 headphone jack on the Orange "
				"Pi RV2)" }},
		{ B_DEVICE_FLAGS, B_UINT32_TYPE, { .ui32 = B_KEEP_DRIVER_LOADED }},
		{}
	};
	return gDeviceManager->register_node(parent, K1_AUDIO_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


struct k1audio_driver {
	device_node*	node;
	K1AudioDevice*	device;
};


static status_t
k1audio_init_driver(device_node* node, void** cookie)
{
	device_node* fdtNode = gDeviceManager->get_parent_node(node);
	fdt_device_module_info* module;
	fdt_device* fdt;
	K1AudioConfig config;
	memset(&config, 0, sizeof(config));
	bool ok = get_fdt(fdtNode, module, fdt);
	if (ok) {
		uint64 base = 0, size = 0;
		ok = module->get_reg(fdt, 0, &base, &size) && size != 0;
		config.sspaBase = base;
		config.dtDisabled = is_disabled(module, fdt);
	}
	root_model(fdtNode, config.model, sizeof(config.model));
	config.board = beacon_k1_board();
	gDeviceManager->put_node(fdtNode);
	if (!ok) {
		ERROR_K1("no usable reg property\n");
		return B_BAD_VALUE;
	}
	snprintf(config.name, sizeof(config.name), "i2s0@%" B_PRIxPHYSADDR,
		config.sspaBase);

	k1audio_driver* driver = new(std::nothrow) k1audio_driver;
	K1AudioDevice* device = new(std::nothrow) K1AudioDevice();
	if (driver == NULL || device == NULL) {
		delete driver;
		delete device;
		return B_NO_MEMORY;
	}
	status_t status = device->Init(config);
	if (status != B_OK) {
		ERROR_K1("%s: attach failed: %s\n", config.name, strerror(status));
		delete device;
		delete driver;
		return status;
	}
	driver->node = node;
	driver->device = device;
	*cookie = driver;
	return B_OK;
}


static void
k1audio_uninit_driver(void* cookie)
{
	k1audio_driver* driver = (k1audio_driver*)cookie;
	delete driver->device;
	delete driver;
}


static status_t
k1audio_register_child_devices(void* cookie)
{
	k1audio_driver* driver = (k1audio_driver*)cookie;
	int32 id = gDeviceManager->create_id(K1_AUDIO_DEVICE_ID_GENERATOR);
	if (id < 0)
		return id;

	// Haiku's multi_audio media add-on scans /dev/audio/hmulti/.
	char name[64];
	snprintf(name, sizeof(name), "audio/hmulti/k1_audio/%" B_PRId32, id + 1);
	status_t status = gDeviceManager->publish_device(driver->node, name,
		K1_AUDIO_DEVICE_MODULE_NAME);
	if (status != B_OK) {
		ERROR_K1("%s: cannot publish /dev/%s: %s\n", driver->device->Name(),
			name, strerror(status));
		gDeviceManager->free_id(K1_AUDIO_DEVICE_ID_GENERATOR, id);
	} else
		TRACE_K1("%s: multi_audio device published: /dev/%s\n",
			driver->device->Name(), name);
	return status;
}


// #pragma mark - device hooks


static status_t
k1audio_init_device(void* driverCookie, void** deviceCookie)
{
	*deviceCookie = ((k1audio_driver*)driverCookie)->device;
	return B_OK;
}


static void
k1audio_uninit_device(void* deviceCookie)
{
}


struct audio_open_cookie {
	K1AudioDevice*	device;
};


static status_t
k1audio_open(void* deviceCookie, const char* path, int openMode,
	void** _cookie)
{
	// Any number of openers; the first streaming ioctl claims the stream
	// (see multi.cpp), so control-only tools work beside the media server.
	audio_open_cookie* cookie = new(std::nothrow) audio_open_cookie;
	if (cookie == NULL)
		return B_NO_MEMORY;
	cookie->device = (K1AudioDevice*)deviceCookie;
	*_cookie = cookie;
	return B_OK;
}


static status_t
k1audio_close(void* _cookie)
{
	audio_open_cookie* cookie = (audio_open_cookie*)_cookie;
	cookie->device->ReleaseStream(cookie);
	return B_OK;
}


static status_t
k1audio_free(void* _cookie)
{
	audio_open_cookie* cookie = (audio_open_cookie*)_cookie;
	cookie->device->FreeStream(cookie);
	delete cookie;
	return B_OK;
}


static status_t
k1audio_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
k1audio_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
k1audio_control(void* _cookie, uint32 op, void* buffer, size_t length)
{
	audio_open_cookie* cookie = (audio_open_cookie*)_cookie;
	return k1_audio_multi_control(cookie->device, cookie, op, buffer,
		length);
}


// #pragma mark - modules


static driver_module_info sK1AudioDriver = {
	{
		K1_AUDIO_DRIVER_MODULE_NAME,
		0,
		NULL
	},

	k1audio_supports_device,
	k1audio_register_device,
	k1audio_init_driver,
	k1audio_uninit_driver,
	k1audio_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
};


static device_module_info sK1AudioDevice = {
	{
		K1_AUDIO_DEVICE_MODULE_NAME,
		0,
		NULL
	},

	k1audio_init_device,
	k1audio_uninit_device,
	NULL,	// remove

	k1audio_open,
	k1audio_close,
	k1audio_free,
	k1audio_read,
	k1audio_write,
	NULL,	// io
	k1audio_control,

	NULL,	// select
	NULL,	// deselect
};


_EXPORT module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&gDeviceManager },
	{}
};


_EXPORT module_info* modules[] = {
	(module_info*)&sK1AudioDriver,
	(module_info*)&sK1AudioDevice,
	NULL
};
