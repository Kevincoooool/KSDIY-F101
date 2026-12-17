"""Stage the Git AB1 app with SDK v1.2 resources and R8 camera support."""
from pathlib import Path
import shutil
import subprocess
import sys

here = Path(__file__).resolve().parent
sdk_src, stage = map(Path, sys.argv[1:])
stage.mkdir(parents=True, exist_ok=False)
app = stage / "bambu_panel"
shutil.copytree(here.parent / "src/bambu_panel", app,
                ignore=shutil.ignore_patterns("bambu_h264.c", "bambu_rtsp.c", "bambu_jpeg_fallback.c"))

# SDK v1.2 has no shared NOR font scratch space for the newer camera decoder.
for name in (
    "Pages/History", "Pages/Settings/bambu_settings_font_20.c", "Pages/Home/bambu_photo_png.h",
    "Boot/app_jpeg_dec.h", "port/app_jpeg_f101.c", "port/camera_intermediates.h",
    "Common/bambu_preview.h", "Common/bambu_preview.c", "bambu/include/bambu_camera.h",
    "bambu/include/panel_rtsp.h", "bambu/include/bambuddy.h", "bambu/src/bambu_camera.c",
    "bambu/src/bambuddy.c", "bambu/src/worker.inc", "bambu/src/panel_rtsp.c",
    "bambu/src/panel_video.c", "Pages/Job/Job.c", "port/bambu_https.h",
):
    source = sdk_src / "bambu_panel" / name
    if source.is_dir():
        shutil.copytree(source, app / name)
    else:
        shutil.copyfile(source, app / name)

for name in ("ksdiy_bambu_ctl.c", "mihome_panel/port/mi_http_f101.c"):
    (stage / name).parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(sdk_src / name, stage / name)

with (here / "r9.patch").open("rb") as patch:
    subprocess.run(["patch", "--fuzz=0", "-p1"], cwd=stage, stdin=patch, check=True)
