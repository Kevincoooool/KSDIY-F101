#include "bambu_scroll.h"
#include "page_manager.h"
#include "src/misc/lv_timer_private.h"

extern void ksdiy_bambu_settings_canvas(lv_display_t *display, bool enabled, bool redraw_screen);

enum { SCROLL_PERIOD_MS = 16 };

static lv_obj_t *s_root;
static lv_obj_t *s_scrolling;
static lv_timer_t *s_refresh, *s_anim, *s_input;
static uint32_t s_refresh_period, s_anim_period, s_input_period;
static bool s_reuse = true;
static bool s_tab_switch;

static bool belongs_to_page(const lv_obj_t *view)
{
    for (const lv_obj_t *obj = view; obj; obj = lv_obj_get_parent(obj)) {
        if (obj == s_root) return true;
    }
    return false;
}

static void restore_timers(void)
{
    if (s_refresh) lv_timer_set_period(s_refresh, s_refresh_period);
    if (s_anim) lv_timer_set_period(s_anim, s_anim_period);
    if (s_input) lv_timer_set_period(s_input, s_input_period);
    s_refresh = NULL;
    s_anim = NULL;
    s_input = NULL;
    s_scrolling = NULL;
}

static void scroll_event(lv_event_t *event)
{
    lv_obj_t *view = lv_event_get_current_target_obj(event);
    if (view != lv_event_get_target_obj(event)) return;
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_SCROLL_END || code == LV_EVENT_DELETE) {
        if (view == s_scrolling) restore_timers();
        return;
    }
    if (s_scrolling || !belongs_to_page(view) || pm_is_transitioning()) return;
    s_scrolling = view;
    s_refresh = lv_display_get_refr_timer(lv_obj_get_display(view));
    s_anim = lv_anim_get_timer();
    lv_indev_t *indev = lv_indev_active();
    if (indev && lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER)
        s_input = lv_indev_get_read_timer(indev);
    if (s_input) {
        s_input_period = s_input->period;
        lv_timer_set_period(s_input, SCROLL_PERIOD_MS);
    }
    if (s_anim) {
        s_anim_period = s_anim->period;
        lv_timer_set_period(s_anim, SCROLL_PERIOD_MS);
    }
    if (s_refresh) {
        s_refresh_period = s_refresh->period;
        lv_timer_set_period(s_refresh, SCROLL_PERIOD_MS);
        lv_timer_ready(s_refresh);
    }
}

void bambu_scroll_bind(lv_obj_t *view, lv_color_t background)
{
    lv_obj_set_style_bg_color(view, background, 0);
    lv_obj_set_style_bg_opa(view, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(view, 0, 0);
    lv_obj_set_scrollbar_mode(view, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_style(view, NULL, LV_PART_SCROLLBAR | LV_STATE_ANY);
    lv_obj_add_event_cb(view, scroll_event, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(view, scroll_event, LV_EVENT_SCROLL_END, NULL);
    lv_obj_add_event_cb(view, scroll_event, LV_EVENT_DELETE, NULL);
}

void bambu_scroll_resume(lv_obj_t *root)
{
    if (s_root == root) return;
    s_root = root;
    if (!s_tab_switch) ksdiy_bambu_settings_canvas(lv_obj_get_display(root), true, true);
}

void bambu_scroll_pause(lv_obj_t *root)
{
    if (!root || root != s_root) return;
    restore_timers();
    s_root = NULL;
    if (!s_tab_switch) ksdiy_bambu_settings_canvas(lv_obj_get_display(root), false, true);
}

/* Keep the logical canvas when both the old and new pages support it. */
void bambu_scroll_begin_tab_switch(void)
{
    s_tab_switch = true;
}

void bambu_scroll_end_tab_switch(lv_display_t *display)
{
    s_tab_switch = false;
    /* The new page and tab buttons are invalidated by the page manager.
     * Both draw modes still paint into the same logical surface. */
    ksdiy_bambu_settings_canvas(display, s_root != NULL, false);
}

bool bambu_scroll_is_active(void)
{
    return s_scrolling != NULL;
}

bool ksdiy_settings_scroll_active(void)
{
    return bambu_scroll_is_active();
}

void bambu_scroll_set_reuse(bool enabled)
{
    s_reuse = enabled;
}

static bool layer_overlaps(lv_obj_t *layer, const lv_area_t *view)
{
    for (uint32_t i = 0; i < lv_obj_get_child_count(layer); ++i) {
        lv_obj_t *child = lv_obj_get_child(layer, i);
        if (!lv_obj_is_visible(child)) continue;
        lv_area_t coords;
        lv_obj_get_coords(child, &coords);
        if (coords.x1 <= view->x2 && coords.x2 >= view->x1 &&
            coords.y1 <= view->y2 && coords.y2 >= view->y1) return true;
    }
    return false;
}

bool ksdiy_settings_can_reuse_scroll(const lv_obj_t *obj)
{
    if (!s_reuse || !belongs_to_page(obj) || pm_is_transitioning()) return false;

    lv_obj_t *view = (lv_obj_t *)obj;
    bool registered = false;
    for (uint32_t i = 0; i < lv_obj_get_event_count(view); ++i) {
        if (lv_event_dsc_get_cb(lv_obj_get_event_dsc(view, i)) == scroll_event) {
            registered = true;
            break;
        }
    }
    if (!registered) return false;

    /* Floating children and overlays would be copied along with the text. */
    for (uint32_t i = 0; i < lv_obj_get_child_count(view); ++i) {
        lv_obj_t *child = lv_obj_get_child(view, i);
        if (lv_obj_is_visible(child) && lv_obj_has_flag(child, LV_OBJ_FLAG_FLOATING)) return false;
    }
    lv_area_t area;
    lv_obj_get_coords(view, &area);
    lv_display_t *display = lv_obj_get_display(view);
    return display && !layer_overlaps(lv_display_get_layer_top(display), &area) &&
           !layer_overlaps(lv_display_get_layer_sys(display), &area);
}
