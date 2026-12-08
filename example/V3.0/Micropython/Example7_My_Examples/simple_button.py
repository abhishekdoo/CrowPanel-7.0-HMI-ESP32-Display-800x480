import lvgl as lv
import lv_utils, tft_config, gt911
from machine import Pin, I2C

WIDTH, HEIGHT = 800, 480
lv.init()
if not lv_utils.event_loop.is_running():
    event_loop = lv_utils.event_loop()

# Display
tft = tft_config.config()
buf = lv.disp_draw_buf_t()
buf1 = bytearray(WIDTH * 50 * 2)            # 50-line buffer, 16-bit colour
buf.init(buf1, None, WIDTH * 50)
drv = lv.disp_drv_t(); drv.init()
drv.draw_buf = buf; drv.flush_cb = tft.flush
drv.hor_res = WIDTH; drv.ver_res = HEIGHT
drv.register()

# Touch (GT911 on SDA 19 / SCL 20)
i2c = I2C(1, scl=Pin(20), sda=Pin(19), freq=400000)
tp = gt911.GT911(i2c, width=WIDTH, height=HEIGHT)
indev = lv.indev_drv_t(); indev.init()
indev.type = lv.INDEV_TYPE.POINTER; indev.read_cb = tp.lvgl_read
indev.register()

# A button
btn = lv.btn(lv.scr_act()); btn.set_size(200, 70); btn.center()
lbl = lv.label(btn); lbl.set_text("Hello CrowPanel"); lbl.center()
