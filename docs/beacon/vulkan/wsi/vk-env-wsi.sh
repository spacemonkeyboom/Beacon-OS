# SPDX-License-Identifier: MIT
# Beacon Vulkan test tree with the Haiku WSI: ". ~/vk-test/wsi/env.sh" in a
# Terminal, then vkcube, vulkaninfo, and the samples (cd samples/bin first).
# Only this shell sees the libraries; nothing system-wide changes.
VK=$HOME/vk-test/wsi
export LIBRARY_PATH=$VK/lib:${LIBRARY_PATH:-%A/lib:/boot/home/config/non-packaged/lib:/boot/home/config/lib:/boot/system/non-packaged/lib:/boot/system/lib}
export PATH=$VK/bin:$VK/samples/bin:$PATH
export VK_DRIVER_FILES=$VK/add-ons/vulkan/icd.d/powervr_mesa_icd.riscv64.json
export __EGL_VENDOR_LIBRARY_FILENAMES=$VK/add-ons/opengl/egl_vendor.d/50_mesa.json
# Mesa does not call the pvr driver conformant yet: it loads only with this.
export PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1
# GL through Zink on the PowerVR Vulkan driver (unset for softpipe).
export GALLIUM_DRIVER=zink
# HAIKU_VK_FPS=1 prints the presented frame rate every 5 s (Mesa's Haiku WSI);
# HAIKU_VK_NO_IMPORT=1 presents by CPU copy instead of the imported bitmap.
