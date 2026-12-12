# goya: every desktop session renders on the Vivante GC1000 (etnaviv)
if [ -e /dev/dri/goya-kms ]; then
	export KWIN_DRM_DEVICES=/dev/dri/goya-kms WLR_DRM_DEVICES=/dev/dri/goya-kms
	[ -r /run/goya/mesa-override ] && export MESA_LOADER_DRIVER_OVERRIDE="$(cat /run/goya/mesa-override)"
	unset LIBGL_ALWAYS_SOFTWARE
fi
