# The box image: stock redroid plus droidcrate's camera HAL (one back camera, test pattern).
# droidcrate builds this inside the VM; BASE is DROIDCRATE_IMAGE (stock redroid 15 by default).
ARG BASE=redroid/redroid:15.0.0_64only-latest
FROM ${BASE}
COPY droidcrate-camera /system/bin/droidcrate-camera
COPY droidcrate_camera.rc /vendor/etc/init/droidcrate_camera.rc
COPY droidcrate_camera.xml /vendor/etc/vintf/manifest/droidcrate_camera.xml
