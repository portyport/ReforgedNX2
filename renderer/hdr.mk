# Only the native Linux desktop GL renderer uses the compositor protocols. Generate both from pinned XML so
# building on an older distribution doesn't depend on its wayland-protocols snapshot.
ifeq ($(UNAME_S),Linux)
ifeq ($(GL_BACKEND),gl)
ifeq ($(shell pkg-config --exists wayland-client wayland-scanner && echo yes),yes)
HDR_CFLAGS := -DBZ_HDR_WAYLAND -I$(OBJ_DIR)/hdr $(shell pkg-config --cflags wayland-client)
HDR_LIBS := $(shell pkg-config --libs wayland-client)
HDR_BINDINGS := $(foreach protocol,color-management-v1 frog-color-management-v1,$(OBJ_DIR)/hdr/$(protocol).h $(OBJ_DIR)/hdr/$(protocol).inc)

$(OBJ_DIR)/hdr/%.h: vendor/wayland/%.xml
	@mkdir -p $(@D)
	@wayland-scanner client-header $< $@

$(OBJ_DIR)/hdr/%.inc: vendor/wayland/%.xml
	@mkdir -p $(@D)
	@wayland-scanner private-code $< $@
endif
endif
endif
