# main.py - 800x480 dashboard for Elecrow CrowPanel 7.0" (MicroPython + LVGL 8)
# Pie chart (lv.meter arcs), bar chart and line chart, with simulated live data.
# Firmware: Elecrow firmware-7.0.bin (lvgl, lv_utils, tft_config, gt911 built in).

import lvgl as lv
import lv_utils
import tft_config
import gt911
import random
import time
from machine import Pin, I2C

WIDTH, HEIGHT = 800, 480

# ---------------------------------------------------------------- display + touch
lv.init()
if not lv_utils.event_loop.is_running():
    event_loop = lv_utils.event_loop()

tft = tft_config.config()
draw_buf = lv.disp_draw_buf_t()
buf1 = bytearray(WIDTH * 50 * 2)              # 50-line buffer, RGB565
draw_buf.init(buf1, None, WIDTH * 50)
disp_drv = lv.disp_drv_t()
disp_drv.init()
disp_drv.draw_buf = draw_buf
disp_drv.flush_cb = tft.flush
disp_drv.hor_res = WIDTH
disp_drv.ver_res = HEIGHT
disp_drv.register()

i2c = I2C(1, scl=Pin(20), sda=Pin(19), freq=400000)
tp = gt911.GT911(i2c, width=WIDTH, height=HEIGHT)
indev_drv = lv.indev_drv_t()
indev_drv.init()
indev_drv.type = lv.INDEV_TYPE.POINTER
indev_drv.read_cb = tp.lvgl_read
indev_drv.register()

# ---------------------------------------------------------------- theme
BG      = lv.color_hex(0x0F172A)
CARD    = lv.color_hex(0x1E293B)
GRID    = lv.color_hex(0x334155)
TEXT    = lv.color_hex(0xE2E8F0)
MUTED   = lv.color_hex(0x94A3B8)
PALETTE = [0x3B82F6, 0x22C55E, 0xF59E0B, 0xEF4444]   # blue, green, amber, red


def label(parent, text, color=TEXT):
    l = lv.label(parent)
    l.set_text(text)
    l.set_style_text_color(color, 0)
    return l


def card(parent, x, y, w, h, title):
    c = lv.obj(parent)
    c.set_pos(x, y)
    c.set_size(w, h)
    c.set_style_bg_color(CARD, 0)
    c.set_style_border_width(0, 0)
    c.set_style_radius(12, 0)
    c.set_style_pad_all(10, 0)
    c.clear_flag(lv.obj.FLAG.SCROLLABLE)
    t = label(c, title, MUTED)
    t.align(lv.ALIGN.TOP_LEFT, 0, 0)
    return c


def style_chart(ch):
    ch.set_style_bg_opa(lv.OPA.TRANSP, 0)
    ch.set_style_border_width(0, 0)
    ch.set_style_line_color(GRID, lv.PART.MAIN)       # grid lines
    ch.set_style_pad_all(4, 0)


scr = lv.scr_act()
scr.set_style_bg_color(BG, 0)
scr.clear_flag(lv.obj.FLAG.SCROLLABLE)

# ---------------------------------------------------------------- header
title = label(scr, "CrowPanel Dashboard")
title.align(lv.ALIGN.TOP_LEFT, 14, 12)
uptime_lbl = label(scr, "Uptime 0s", MUTED)
uptime_lbl.align(lv.ALIGN.TOP_RIGHT, -14, 12)

# ---------------------------------------------------------------- pie chart (left)
pie_card = card(scr, 10, 44, 300, 426, "Power share")

meter = lv.meter(pie_card)
meter.set_size(220, 220)
meter.align(lv.ALIGN.TOP_MID, 0, 26)
meter.set_style_bg_opa(lv.OPA.TRANSP, 0)
meter.set_style_border_width(0, 0)
meter.set_style_pad_all(0, 0)
meter.set_style_bg_opa(lv.OPA.TRANSP, lv.PART.INDICATOR)  # hide centre knob

scale = meter.add_scale()
meter.set_scale_ticks(scale, 2, 0, 0, CARD)               # no visible ticks
meter.set_scale_range(scale, 0, 100, 360, 270)            # full circle, start at top

pie_arcs = []
for hexcol in PALETTE:
    arc = meter.add_arc(scale, 45, lv.color_hex(hexcol), 0)
    pie_arcs.append(arc)

pie_center = label(pie_card, "100%")
pie_center.align_to(meter, lv.ALIGN.CENTER, 0, 0)

PIE_NAMES = ["Motors", "Lighting", "HVAC", "Other"]
legend_lbls = []
for i, name in enumerate(PIE_NAMES):
    sw = lv.obj(pie_card)
    sw.set_size(14, 14)
    sw.set_style_radius(3, 0)
    sw.set_style_border_width(0, 0)
    sw.set_style_bg_color(lv.color_hex(PALETTE[i]), 0)
    sw.align(lv.ALIGN.TOP_LEFT, 20, 270 + i * 30)
    lb = label(pie_card, name)
    lb.align_to(sw, lv.ALIGN.OUT_RIGHT_MID, 10, 0)
    legend_lbls.append(lb)


def set_pie(values):
    total = sum(values) or 1
    start = 0
    for i, v in enumerate(values):
        pct = v * 100 // total
        end = 100 if i == len(values) - 1 else start + pct   # last slice closes the circle
        meter.set_indicator_start_value(pie_arcs[i], start)
        meter.set_indicator_end_value(pie_arcs[i], end)
        legend_lbls[i].set_text("{}  {}%".format(PIE_NAMES[i], end - start))
        start = end


# ---------------------------------------------------------------- bar chart (top right)
BAR_DAYS = ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"]
bar_card = card(scr, 320, 44, 470, 210, "Units produced / day")

bar = lv.chart(bar_card)
bar.set_size(450, 140)
bar.align(lv.ALIGN.TOP_MID, 0, 18)
bar.set_type(lv.chart.TYPE.BAR)
bar.set_point_count(len(BAR_DAYS))
bar.set_range(lv.chart.AXIS.PRIMARY_Y, 0, 100)
bar.set_div_line_count(4, 0)
style_chart(bar)
bar_ser = bar.add_series(lv.color_hex(PALETTE[0]), lv.chart.AXIS.PRIMARY_Y)

# day names under the bars
day_row = lv.obj(bar_card)
day_row.set_size(450, 20)
day_row.align(lv.ALIGN.BOTTOM_MID, 0, 0)
day_row.set_style_bg_opa(lv.OPA.TRANSP, 0)
day_row.set_style_border_width(0, 0)
day_row.set_style_pad_all(0, 0)
day_row.set_flex_flow(lv.FLEX_FLOW.ROW)
day_row.set_flex_align(lv.FLEX_ALIGN.SPACE_EVENLY, lv.FLEX_ALIGN.CENTER, lv.FLEX_ALIGN.CENTER)
for d in BAR_DAYS:
    label(day_row, d, MUTED)


def set_bars(values):
    for i, v in enumerate(values):
        bar.set_value_by_id(bar_ser, i, v)
    bar.refresh()


# ---------------------------------------------------------------- line chart (bottom right)
LINE_POINTS = 40
line_card = card(scr, 320, 264, 470, 206, "Live sensors")

line = lv.chart(line_card)
line.set_size(450, 150)
line.align(lv.ALIGN.BOTTOM_MID, 0, 0)
line.set_type(lv.chart.TYPE.LINE)
line.set_point_count(LINE_POINTS)
line.set_update_mode(lv.chart.UPDATE_MODE.SHIFT)
line.set_range(lv.chart.AXIS.PRIMARY_Y, 0, 100)
line.set_div_line_count(4, 8)
line.set_style_size(0, lv.PART.INDICATOR)       # no dots, just lines
style_chart(line)
temp_ser = line.add_series(lv.color_hex(PALETTE[2]), lv.chart.AXIS.PRIMARY_Y)
hum_ser = line.add_series(lv.color_hex(PALETTE[1]), lv.chart.AXIS.PRIMARY_Y)

line_legend = label(line_card, "", MUTED)
line_legend.align(lv.ALIGN.TOP_RIGHT, 0, 0)

# ---------------------------------------------------------------- data sources
# Replace these with real readings (e.g. DHT20 on I2C, ADC, MQTT, HTTP).
temp, hum = 28.0, 55.0


def read_sensors():
    global temp, hum
    temp = min(max(temp + random.uniform(-1.5, 1.5), 15), 45)
    hum = min(max(hum + random.uniform(-3, 3), 20), 90)
    return temp, hum


def read_power_share():
    return [random.randint(20, 45), random.randint(10, 30),
            random.randint(15, 35), random.randint(5, 15)]


def read_daily_units():
    return [random.randint(30, 95) for _ in BAR_DAYS]


# ---------------------------------------------------------------- timers
t0 = time.ticks_ms()


def on_line_tick(timer):
    t, h = read_sensors()
    line.set_next_value(temp_ser, int(t * 2))     # 0-50 C scaled to 0-100
    line.set_next_value(hum_ser, int(h))
    line_legend.set_text("Temp {:.1f} C   Hum {:.0f}%".format(t, h))
    secs = time.ticks_diff(time.ticks_ms(), t0) // 1000
    uptime_lbl.set_text("Uptime {}m {:02d}s".format(secs // 60, secs % 60))


def on_slow_tick(timer):
    set_pie(read_power_share())
    set_bars(read_daily_units())


# initial fill so the screen isn't empty
for _ in range(LINE_POINTS):
    on_line_tick(None)
on_slow_tick(None)

lv.timer_create(on_line_tick, 1000, None)    # line chart every 1 s
lv.timer_create(on_slow_tick, 3000, None)    # pie + bars every 3 s
