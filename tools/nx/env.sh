# Source this before building on a host without the -dev packages installed. tools/nx/fetch-deps.sh unpacks them into
# NX_DEPS without root; this points the compiler, linker, pkg-config and loader at that tree.
export NX_DEPS="${NX_DEPS:-$HOME/reforged-nx-deps/root}"
_t=x86_64-linux-gnu
export PATH="$NX_DEPS/usr/bin:$PATH"
export CPATH="$NX_DEPS/usr/include:$NX_DEPS/usr/include/$_t:$NX_DEPS/usr/include/SDL2${CPATH:+:$CPATH}"
export LIBRARY_PATH="$NX_DEPS/usr/lib/$_t${LIBRARY_PATH:+:$LIBRARY_PATH}"
export LD_LIBRARY_PATH="$NX_DEPS/usr/lib/$_t:$NX_DEPS/usr/lib/$_t/pulseaudio${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export PKG_CONFIG_SYSROOT_DIR="$NX_DEPS"
export PKG_CONFIG_LIBDIR="$NX_DEPS/usr/lib/$_t/pkgconfig:$NX_DEPS/usr/share/pkgconfig"
export PYTHONPATH="$NX_DEPS/usr/lib/python3/dist-packages${PYTHONPATH:+:$PYTHONPATH}"
unset _t
