# SPDX-License-Identifier: MIT
# Beacon Vulkan test tree: ". ~/vk-test/env.sh" in a Terminal, then run
# vulkaninfo, vkcube_beacon, GLTeapot (Zink) from ~/vk-test/bin.
# Only this shell sees the libraries; nothing system-wide changes.
VK=$HOME/vk-test
export LIBRARY_PATH=$VK/lib:${LIBRARY_PATH:-%A/lib:/boot/home/config/non-packaged/lib:/boot/home/config/lib:/boot/system/non-packaged/lib:/boot/system/lib}
export PATH=$VK/bin:$PATH
export VK_DRIVER_FILES=$VK/add-ons/vulkan/icd.d/powervr_mesa_icd.riscv64.json
export __EGL_VENDOR_LIBRARY_FILENAMES=$VK/add-ons/opengl/egl_vendor.d/50_mesa.json
# Mesa does not call the pvr driver conformant yet: it loads only with this.
export PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1
# GL through Zink on the PowerVR Vulkan driver (unset for softpipe).
export GALLIUM_DRIVER=zink
