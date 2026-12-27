"""Exercise the phone UI with local responses, no camera or Wi-Fi required."""
import base64
import json
from pathlib import Path


def check(browser, width, height):
    from playwright.sync_api import expect

    page = browser.new_page(viewport={"width": width, "height": height}, is_mobile=True, has_touch=True)
    html = (Path(__file__).resolve().parents[1] / "panel.html").read_bytes()
    blank = page.evaluate("document.createElement('canvas').toDataURL('image/jpeg')")
    jpeg = base64.b64decode(blank.split(",")[1])
    state = dict(state="waiting", count=0, box=[0, 0, 0, 0], dm=20, trigger=18, progress=0, seconds=300)
    actions, errors = [], []
    page.on("pageerror", lambda error: errors.append(str(error)))

    def respond(route):
        req = route.request
        if req.url.startswith("blob:http://192.168.4.1/"):
            return route.continue_()
        key = req.headers.get("x-tv-guard")
        if req.url == "http://192.168.4.1/":
            return route.fulfill(body=html, content_type="text/html; charset=utf-8")
        if req.url == "http://192.168.4.1/api/frame" and key == "frame" and req.method == "GET":
            return route.fulfill(body=jpeg, content_type="image/jpeg",
                                 headers={"X-TV-State": json.dumps(state)})
        if req.url == "http://192.168.4.1/api/action" and req.method == "POST":
            actions.append(key)
            if key == "15":
                state.update(dm=15, trigger=24)
            elif key == "calibrate":
                state.update(state="countdown", progress=1)
            return route.fulfill(status=202, body="")
        errors.append(req.url)
        route.abort()

    page.route("**/*", respond)
    page.goto("http://192.168.4.1/")
    expect(page.locator("#choice")).to_have_text("约 2 米")
    expect(page.locator("#calibrate")).to_be_disabled()
    assert page.evaluate("document.body.scrollWidth <= innerWidth")
    page.locator('[data-action="15"]').click()
    expect(page.locator("#choice")).to_have_text("约 1.5 米")
    state.update(state="alert", count=2, box=[40, 20, 50, 55])
    expect(page.locator("#status")).to_have_text("请往后坐")
    expect(page.locator("#calibrate")).to_be_disabled()
    state.update(count=1)
    page.locator("#calibrate").click()
    expect(page.locator("#status")).to_contain_text("准备标定")
    state.update(state="saved", dm=0, progress=0)
    expect(page.locator("#choice")).to_have_text("自定义距离")
    page.evaluate("window.dispatchEvent(new Event('pagehide'))")
    expect(page.locator("#empty")).to_be_visible()
    assert page.evaluate("document.querySelector('canvas').getContext('2d').getImageData(0,0,1,1).data[3] === 0")
    page.evaluate("window.dispatchEvent(new Event('pageshow'))")
    expect(page.locator("#empty")).to_be_hidden()
    if width == 320:
        # Repeated frames with the same final second must not keep extending the session.
        state.update(seconds=1)
    else:
        page.locator("#close").click()
    expect(page.locator("#clock")).to_have_text("已结束")
    expect(page.locator("#empty")).to_be_visible()
    assert actions == (["15", "calibrate"] if width == 320 else ["15", "calibrate", "close"])
    assert not errors, errors
    page.close()


if __name__ == "__main__":
    from playwright.sync_api import sync_playwright

    with sync_playwright() as p:
        for engine in (p.chromium, p.webkit):
            browser = engine.launch()
            try:
                for size in ((320, 568), (390, 844)):
                    check(browser, *size)
                    print(engine.name, size, "passed")
            finally:
                browser.close()
