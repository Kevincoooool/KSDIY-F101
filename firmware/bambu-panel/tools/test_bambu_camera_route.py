"""Distinguish dual-camera geometry from the R8 transport, including verified P3C."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1] / 'src/bambu_panel/bambu'
src = (root / 'src/bambu_camera.c').read_text()
start = src.index("bool birdseye =", src.index("static esp_err_t start_session_locked"))
route = src[start:src.index("if (r8 &&", start)]
assert "if (cfg->verify_printer || r8)" in src[start:]
assert "bb_rtsp_run(tls,sess->printer_ip,sess->access_code,publish_video,sess->birdseye)" in src
code = """
#include <assert.h>
#include "bambu_model.h"
static void check(bambu_model_t model, bool dual, bool use_r8) {
    struct config { bambu_model_t model; } printer={model}, *cfg=&printer;
""" + route + """
    assert(birdseye==dual && r8==use_r8);
}
int main(void) {
    check(BAMBU_MODEL_P3C,true,false);
    check(BAMBU_MODEL_H3C,true,true);
    check(BAMBU_MODEL_X2D,false,true);
    check(BAMBU_MODEL_P2S,false,false);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "route"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-I", root / "include",
                    "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
    subprocess.run([exe], check=True)
print("PASS P3C / H3C / X2D / P2S camera paths")
