ARG BASE=redroid/redroid:15.0.0_64only-latest
FROM ${BASE}
COPY droidcrate-camera /system/bin/droidcrate-camera
COPY droidcrate_camera.rc /vendor/etc/init/droidcrate_camera.rc
COPY droidcrate_camera.xml /vendor/etc/vintf/manifest/droidcrate_camera.xml
COPY droidcrate_camera_features.xml /vendor/etc/permissions/droidcrate_camera_features.xml
# libhardware looks in /odm/lib64/hw (a link to /vendor/odm/lib64/hw) before /vendor/lib64/hw,
# so this wrapper loads instead of redroid's gralloc and forwards to it (YUV and JPEG buffers)
COPY droidcrate-gralloc.so /vendor/odm/lib64/hw/gralloc.redroid.so
