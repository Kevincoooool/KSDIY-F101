"""Exercise the actual idle setter, timeout lookup and timer with fake NVS and LVGL."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1] / "src/bambu_panel"
settings = (root / "Model/settings.c").read_text()
header = (root / "Model/app_settings.h").read_text()
app = (root / "App.c").read_text()
zh = r"从不\n30 秒\n1 分钟\n3 分钟\n5 分钟\n30 分钟\n1 小时"
en = r"Never\n30 seconds\n1 minute\n3 minutes\n5 minutes\n30 minutes\n1 hour"
assert zh in (root / "Pages/Settings/SettingsView.c").read_text()
assert f'"{zh}", "{en}"' in (root / "Model/app_i18n.c").read_text()
enum = header[header.rindex("enum {", 0, header.index("SCREEN_IDLE_OFF")):]
load = settings[settings.index("(void)nvs_get_u8(h, KEY_SCREEN_IDLE"):]
tick = app[app.index("uint32_t timeout = settings_screen_idle_timeout();"):]
assert "nvs_set_u8(h, KEY_SCREEN_IDLE, s_cfg.screen_idle)" in settings
code = """
#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
#define ESP_OK 0
#define nvs_get_u8(h,k,p) (*(p)=saved)
static struct config { uint8_t screen_idle; } s_cfg;
static uint8_t saved;
static bool failed, asleep, keyboard;
static uint32_t elapsed;
static int save_all(void) {
    if(failed) return -1;
    saved=s_cfg.screen_idle;
    return 0;
}
#define lv_display_get_inactive_time(d) elapsed
#define lv_display_trigger_activity(d) (elapsed=0)
#define ui_keyboard_active() keyboard
#define ksdiy_power_key_idle_screen(b) (asleep=(b))
"""
code += enum[:enum.index("};")+2]
code += settings[settings.index("void settings_set_screen_idle"):settings.index("void settings_set_rotation")]
code += "void reload(void){struct config *cfg=&s_cfg;" + load[:load.index("SCREEN_IDLE_3M;")+len("SCREEN_IDLE_3M;")] + "}"
code += "void tick(void){" + tick[:tick.index("\n}")+2]
code += """
int main(void) {
    const unsigned ms[]={0,30000,60000,180000,300000,1800000,3600000};
    assert(SCREEN_IDLE_COUNT==7);
    for(unsigned i=0;i<7;i++){
        settings_set_screen_idle(i);
        s_cfg.screen_idle=255;
        reload();
        assert(s_cfg.screen_idle==i && settings_screen_idle_timeout()==ms[i]);
        asleep=false; elapsed=i?ms[i]-1:UINT32_MAX;
        tick(); assert(!asleep);
        keyboard=true; elapsed=ms[i]; tick(); assert(!asleep && !elapsed);
        keyboard=false; elapsed=ms[i]; tick(); assert(asleep==(i!=0));
    }
    settings_set_screen_idle(7); assert(saved==6);
    failed=true; settings_set_screen_idle(1); assert(s_cfg.screen_idle==6);
    saved=255; reload(); assert(s_cfg.screen_idle==3);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "idle"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-x", "c", "-", "-o", exe],
                   input=code, text=True, check=True)
    subprocess.run([exe], check=True)
print("PASS: 7 idle choices, simulated reload, rollback, timing and keyboard")
