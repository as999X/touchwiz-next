# LibreOffice: Skia (its GPU/raster canvas) took minutes to open and was unusable on the tablet (Dec 10 measurement:
# 1/5 with Skia, 4/5 without, same LibreOffice, same screen). Cairo drawing on the GPU-accelerated X/Wayland display is smooth.
export SAL_DISABLESKIA=1
