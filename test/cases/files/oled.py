from ssd1306 import SSD1306_I2C
import display, gpio
oled = SSD1306_I2C(128, 32)
oled.fill(0)
oled.text("py", 0, 0)
oled.fill_rect(20, 0, 8, 8, 1)
oled.show()
print(display.width(), display.height(), display.rgb(255, 0, 0))
gpio.stepper_init(1, [4, 5])
gpio.stepper_move(1, -3, 2000)
import time
while gpio.stepper_left(1):
    time.sleep_ms(5)
print("enc", gpio.encoder(12, 13), gpio.ir_recv(14))
try:
    gpio.touch(4)
except ValueError as e:
    print("touch:", e)
