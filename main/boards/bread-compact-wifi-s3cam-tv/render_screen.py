"""Regenerate the offline LCD artwork with Pillow and a local Chinese font."""
import re
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).parent
# Title, instruction, accent RGB, expression. No camera preview or measurements.
BLUE, GOLD, GREEN, RED = 0x89C6FF, 0xFFD073, 0x65E8BF, 0xFF977A
SCREENS = {
    'Countdown': ('站到合适距离', '五秒后开始，请看镜头', BLUE, 'smile'),
    'Measuring': ('请正对镜头', '让整张脸出现在画面中', GOLD, 'look'),
    'OneFaceOnly': ('请单人标定', '其他人请先离开画面', GOLD, 'look'),
    'HoldStill': ('请保持不动', '正在记录观看距离', BLUE, 'smile'),
    'Retry': ('未能标定', '保留原设置，可重新尝试', GOLD, 'look'),
    'SaveFailed': ('无法保存', '请检查设备存储空间', RED, 'alert'),
    'Saved': ('标定成功', '已保存，断电后仍有效', GREEN, 'smile'),
    'NoFace': ('等待正脸', '长按 BOOT 切换手机调试', BLUE, 'look'),
    'Normal': ('距离合适', '长按 BOOT 切换手机调试', GREEN, 'smile'),
    'Approaching': ('有点近啦', '往后坐一点吧', GOLD, 'look'),
    'TooClose': ('请往后坐', '离电视有点近啦', RED, 'alert'),
    'CameraError': ('相机未就绪', '请检查镜头排线再重启', RED, 'alert'),
    'PairWifi': ('扫码连接热点', '', BLUE, 'wifi'),
    'OpenPage': ('扫码打开调试页', '', BLUE, 'web'),
    'WifiError': ('热点启动失败', '仍在提醒，长按可重试', GOLD, 'look'),
}

def draw(title, hint, accent, mood, font):
    base = Image.new('L', (240, 240))
    pen = ImageDraw.Draw(base)
    def label(y, text, size, color):
        face = ImageFont.truetype(font, size)
        x0, y0, x1, y1 = pen.textbbox((0, 0), text, font=face)
        assert x1 - x0 < 228, text
        pen.text((120 - (x0 + x1) / 2, y - (y0 + y1) / 2), text, fill=color, font=face)

    if mood in ('wifi', 'web'):
        label(16, title, 19, 255)
        if mood == 'wifi':
            for y, caption in ((195, '热点'), (220, '密码')):
                pen.text((15, y), caption, font=ImageFont.truetype(font, 16), anchor='lm', fill=86)
        else:
            label(195, 'http://192.168.4.1', 20, 255)
            label(220, '长按 BOOT 退出 · 限时 5 分钟', 15, 86)
    else:
        label(22, '电视距离提醒', 15, 86)
        pen.rounded_rectangle((68, 52, 172, 121), 23, fill=170)
        for x in [101, 139]:
            if mood == 'smile':
                pen.arc((x-7, 74, x+7, 88), 180, 360, fill=0, width=4)
            else:
                pen.rounded_rectangle((x-3, 71, x+3, 84), 3, fill=0)
        if mood == 'alert':
            pen.ellipse((114, 92, 126, 106), fill=0)
        elif mood == 'smile':
            pen.arc((108, 82, 132, 104), 15, 165, fill=0, width=4)
        else:
            pen.rounded_rectangle((112, 96, 128, 99), 2, fill=0)
        label(156, title, 31, 255)
        label(194, hint, 17, 86)
    palette = [0x0C1C2A, 0xB9CFDC, accent, 0xF6FAFF]
    data = bytearray()
    for rgb in palette:
        value = ((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x7e0) | ((rgb >> 3) & 31)
        data += value.to_bytes(2, 'big')
    codes = base.point(lambda c: round(c / 85)).tobytes()
    for a, b, c, d in zip(*[iter(codes)] * 4):
        data.append(a << 6 | b << 4 | c << 2 | d)
    return data

def wifi_font(font):
    # 12 x 20 monochrome glyphs for the temporary SSID and password.
    face = ImageFont.truetype(font, 16)
    data = bytearray()
    for c in range(ord('-'), ord('Z') + 1):
        im = Image.new('L', (16, 20))
        ImageDraw.Draw(im).text((6, 10), chr(c), font=face, anchor='mm', fill=255)
        data.extend(im.point(lambda p: 255 if p >= 96 else 0, mode='1').tobytes())
    return data


if __name__ == '__main__':
    header = (HERE / 'distance_guard.h').read_text(encoding='utf-8')
    states = re.search(r'enum class State\s*\{([^}]+)\}', header)[1]
    order = [s.strip() for s in states.split(',') if s.strip()]
    assert set(order) == SCREENS.keys()
    frames = b''.join(draw(*SCREENS[k], sys.argv[1]) for k in order)
    (HERE / 'states.lcd').write_bytes(frames + wifi_font(sys.argv[1]))
