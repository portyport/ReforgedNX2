# GL_BACKEND=vulkan (docs/nx/vulkan.md): the renderer's shaders are compiled to SPIR-V while building, by a tool that is
# the renderer itself with another main. Its sources are the renderer's own, less renderer/vk/, as one unit.
ifeq ($(GL_BACKEND),vulkan)
GLSLANG ?= glslangValidator
VKBAKE_DIR := $(OBJ_DIR)/vkbake
VKBAKE := $(VKBAKE_DIR)/vkbake
VK_SHADERS := $(OBJ_DIR)/vk/vk_shaders.inc
VKBAKE_SRCS := $(shell find renderer $(WC3_DIR)/renderer -name '*.c' ! -name r_hdr_wayland.c ! -path '*/vk/*' | sort)

$(VKBAKE_DIR)/vkbake_renderer.inc: $(VKBAKE_SRCS)
	@mkdir -p $(@D)
	@printf '#include "%s"\n' $(VKBAKE_SRCS) > $@

# Its own calls stand in for the ones that load a program; the rest are never reached, and are left out of the link.
$(VKBAKE): tools/nx/vkbake.c $(VKBAKE_DIR)/vkbake_renderer.inc $(SHARED_LIB) $(SHEET_LIB) $(FONT_HEADER)
	@echo "[vkbake]"
	@$(CC) $(WC3_CFLAGS) -O0 -w -I$(VKBAKE_DIR) -include port/web/src/web_renderer_namespace.h -MMD -MP -MF $@.d \
		-o $@ tools/nx/vkbake.c common/mpq.c $(RPATH) -Wl,-rpath,$(abspath $(LIB_DIR)) $(filter-out -Wl$(comma)-z$(comma)defs,$(LDFLAGS)) \
		-Wl,--unresolved-symbols=ignore-all -lsheet -lshared $(LIBS) -lz
-include $(wildcard $(VKBAKE).d)

$(VK_SHADERS): $(VKBAKE)
	@mkdir -p $(@D)
	@$(VKBAKE) $(GLSLANG) $(VKBAKE_DIR) $@
VK_CFLAGS := -I$(OBJ_DIR)/vk
endif
