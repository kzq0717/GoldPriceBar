#!/usr/bin/env python3
"""
GoldPriceBar 自动化 Agent 内容分发 RPA 脚本（支持今日头条 & 抖音图文）
通过持久化浏览器上下文复用本地登录态，将 AI 编排好的标题、描述、正文与 PNG 卡片填入创作者后台。
"""
import argparse
import json
import os
import sys
import time


def emit(ok: bool, status: str, message: str, code: str = "", external_id: str = ""):
    print(json.dumps({
        "ok": ok,
        "status": status,
        "message": message,
        "code": code,
        "external_id": external_id,
    }, ensure_ascii=False))


def wait_for_login_if_needed(page, login_markers, timeout_sec: int = 90) -> bool:
    deadline = time.time() + timeout_sec
    while time.time() < deadline:
        cur_url = (page.url or "").lower()
        if not any(m in cur_url for m in login_markers):
            return True
        time.sleep(1.5)
    return False


def publish_douyin(page, payload: dict) -> tuple[bool, str, str]:
    url = payload.get("creator_url") or "https://creator.douyin.com/creator-micro/content/upload?default-tab=3"
    page.goto(url, wait_until="domcontentloaded", timeout=30000)
    if not wait_for_login_if_needed(page, ["login", "passport", "auth"], timeout_sec=90):
        return False, "FAILED", "等待抖音创作者中心登录超时，请在弹出的浏览器扫码登录后重试。"

    images = [p for p in payload.get("images", []) if os.path.exists(p)]
    if not images:
        return False, "FAILED", "未找到待上传的图文卡片 PNG 文件。"

    # 定位文件上传框并传入所有卡片图
    file_input = page.locator('input[type="file"]').first
    file_input.wait_for(state="attached", timeout=20000)
    file_input.set_input_files(images)
    time.sleep(2.5)

    title = (payload.get("title") or "").strip()[:20]
    desc = (payload.get("desc") or "").strip()

    # 填写标题
    for sel in ['input[placeholder*="标题"]', 'input[placeholder*="作品标题"]']:
        loc = page.locator(sel)
        if loc.count() > 0:
            loc.first.fill(title)
            break

    # 填写描述与话题标签
    for sel in ['div[contenteditable="true"]', 'textarea[placeholder*="描述"]', '.zone-container']:
        loc = page.locator(sel)
        if loc.count() > 0:
            loc.first.click()
            loc.first.fill(desc)
            break

    time.sleep(1.0)
    mode = payload.get("mode", "draft")
    btn_texts = ["发布"] if mode == "publish" else ["存草稿", "保存草稿"]
    for txt in btn_texts:
        btn = page.locator(f'button:has-text("{txt}")')
        if btn.count() > 0:
            btn.first.click()
            time.sleep(2.0)
            status = "SUCCESS" if mode == "publish" else "DRAFT"
            return True, status, f"抖音图文已自动填入并触发「{txt}」"

    return True, "DRAFT", "已自动上传图片并填写抖音标题与描述，请在浏览器页面确认完成发布。"


def publish_toutiao(page, payload: dict) -> tuple[bool, str, str]:
    url = payload.get("creator_url") or "https://mp.toutiao.com/profile_v4/graphic/publish"
    page.goto(url, wait_until="domcontentloaded", timeout=30000)
    if not wait_for_login_if_needed(page, ["login", "auth/login"], timeout_sec=90):
        return False, "FAILED", "等待今日头条创作者平台登录超时，请在弹出的浏览器扫码登录后重试。"

    title = (payload.get("title") or "").strip()[:30]
    desc = (payload.get("desc") or "").strip()
    body = (payload.get("body") or "").strip()
    full_body = f"{desc}\n\n{body}".strip() if desc and desc not in body else body

    for sel in ['textarea[placeholder*="标题"]', 'input[placeholder*="标题"]']:
        loc = page.locator(sel)
        if loc.count() > 0:
            loc.first.fill(title)
            break

    for sel in ['.ProseMirror', 'div[contenteditable="true"]']:
        loc = page.locator(sel)
        if loc.count() > 0:
            loc.first.click()
            loc.first.fill(full_body)
            break

    time.sleep(1.0)
    mode = payload.get("mode", "draft")
    btn_texts = ["发布"] if mode == "publish" else ["存草稿", "保存草稿"]
    for txt in btn_texts:
        btn = page.locator(f'button:has-text("{txt}")')
        if btn.count() > 0:
            btn.first.click()
            time.sleep(2.0)
            status = "SUCCESS" if mode == "publish" else "DRAFT"
            return True, status, f"今日头条内容已自动填入并触发「{txt}」"

    return True, "DRAFT", "已自动填入今日头条标题与正文，请在浏览器页面核对后发布。"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--payload", required=True)
    args = parser.parse_args()

    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        emit(False, "FAILED",
             "未检测到 Python playwright 模块。请运行 `pip install playwright && playwright install chromium`，或将分发方式切换为「一键半自动」。",
             code="PLAYWRIGHT_MISSING")
        return 1

    with open(args.payload, "r", encoding="utf-8") as f:
        payload = json.load(f)

    platform = (payload.get("platform") or "").lower()
    profile_dir = payload.get("profile_dir") or os.path.join(os.getcwd(), "rpa_profile")
    headless = bool(payload.get("headless", False))
    os.makedirs(profile_dir, exist_ok=True)

    with sync_playwright() as p:
        context = None
        for channel in ("msedge", "chrome", None):
            try:
                kwargs = {"user_data_dir": profile_dir, "headless": headless}
                if channel:
                    kwargs["channel"] = channel
                context = p.chromium.launch_persistent_context(**kwargs)
                break
            except Exception:
                continue

        if context is None:
            emit(False, "FAILED", "无法启动 Edge / Chrome / Chromium 浏览器，请确认本机浏览器可用。")
            return 1

        try:
            page = context.pages[0] if context.pages else context.new_page()
            if platform == "douyin":
                ok, st, msg = publish_douyin(page, payload)
            elif platform == "toutiao":
                ok, st, msg = publish_toutiao(page, payload)
            else:
                ok, st, msg = False, "FAILED", f"不支持的 RPA 平台: {platform}"
            emit(ok, st, msg)
            return 0 if ok else 1
        except Exception as exc:
            emit(False, "FAILED", f"RPA 执行异常: {exc}")
            return 1
        finally:
            context.close()


if __name__ == "__main__":
    sys.exit(main())
