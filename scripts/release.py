#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
一键发版脚本：版本号更新 -> 干净编译 -> 魔数/版本字符串/SHA-256 校验
           -> 生成 dist/firmware-x.y.z.bin + .sha256 + latest.json
           -> commit/tag/push -> GitHub Release 发布 -> 刷新 jsDelivr 缓存

用法:
    python scripts/release.py 5.10.25                          # 干净编译 + 校验 + 发版
    python scripts/release.py 5.10.25 --notes "三档省电优化"     # 附带更新说明
    python scripts/release.py 5.10.25 --dry-run                # 仅编译校验生成 dist/，不 commit/push
    python scripts/release.py 5.10.25 --no-build               # 跳过编译，校验已有产物后发版

发版完成后，打开设备页面 -> 更多设置 -> 固件更新 -> 检查更新 / 一键升级 即可在线更新。
"""
import argparse
import hashlib
import json
import pathlib
import re
import subprocess
import sys
import urllib.error
import urllib.request

REPO = 'S0DX/esp8266-powerstrip'


def run(cmd, cwd=None, check=True):
    print('$', ' '.join(cmd))
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    if check and r.returncode != 0:
        if r.stdout:
            print(r.stdout)
        if r.stderr:
            print(r.stderr, file=sys.stderr)
        sys.exit(1)
    return r


def git_token():
    q = subprocess.run(['git', 'credential', 'fill'],
                       input='protocol=https\nhost=github.com\n\n',
                       capture_output=True, text=True)
    for line in q.stdout.splitlines():
        if line.startswith('password='):
            return line.split('=', 1)[1]
    return None


def gh_api(method, path, token, payload=None, raw=False, retries=3):
    url = 'https://api.github.com/' + path
    data = json.dumps(payload).encode('utf-8') if payload is not None else None
    last_err = None
    for attempt in range(retries):
        try:
            req = urllib.request.Request(url, method=method, data=data)
            req.add_header('Authorization', 'token ' + token)
            req.add_header('Accept', 'application/vnd.github+json')
            req.add_header('User-Agent', 'esp8266-powerstrip-release')
            if data is not None:
                req.add_header('Content-Type', 'application/json')
            with urllib.request.urlopen(req, timeout=60) as resp:
                body = resp.read()
                return resp.status, (body if raw else json.loads(body or b'{}'))
        except urllib.error.HTTPError as e:
            err_body = e.read().decode('utf-8', errors='replace')
            if e.code in (422, 404):
                return e.code, json.loads(err_body or '{}')
            last_err = e
            print(f'  API HTTP {e.code}（第 {attempt+1} 次）: {err_body[:160]}，重试…')
        except Exception as e:
            last_err = e
            print(f'  API 网络错误（第 {attempt+1} 次）: {e}，重试…')
    raise last_err


def purge_jsdelivr(ver):
    urls = [
        f'https://purge.jsdelivr.net/gh/{REPO}@main/dist/latest.json',
        f'https://purge.jsdelivr.net/gh/{REPO}@latest/dist/latest.json',
        f'https://purge.jsdelivr.net/gh/{REPO}@v{ver}/dist/firmware-{ver}.bin.sha256',
    ]
    for u in urls:
        try:
            req = urllib.request.Request(u, headers={'User-Agent': 'esp8266-powerstrip-release'})
            with urllib.request.urlopen(req, timeout=15) as resp:
                print(f'  jsDelivr purge {resp.status}: {u}')
        except Exception as e:
            print(f'  jsDelivr purge 跳过（不影响发布）: {u} ({e})')


def verify_firmware_bin(bin_bytes, ver):
    if len(bin_bytes) < 65536:
        print(f'错误：固件体积异常（仅 {len(bin_bytes)} bytes）', file=sys.stderr)
        sys.exit(1)
    if bin_bytes[0] != 0xE9:
        print(f'错误：固件魔数异常（首字节 0x{bin_bytes[0]:02X} != 0xE9，非合法 ESP8266 镜像）', file=sys.stderr)
        sys.exit(1)
    if ver.encode('ascii') not in bin_bytes:
        print(f'错误：编译产物中未检测到目标版本字符串 "{ver}"，疑似增量编译残留旧版本号！', file=sys.stderr)
        sys.exit(1)


def main():
    parser = argparse.ArgumentParser(description='ESP8266 智能插排一键构建与在线更新发版工具')
    parser.add_argument('version', help='发布版本号，格式 x.y.z（如 5.10.25）')
    parser.add_argument('--notes', default='', help='本次版本更新说明（写入 latest.json 与 GitHub Release）')
    parser.add_argument('--no-build', action='store_true', help='跳过 PlatformIO 编译，直接校验并打包现有产物')
    parser.add_argument('--dry-run', action='store_true', help='仅更新版本号、编译、校验并生成 dist/，不执行 git/push/Release')
    args = parser.parse_args()

    ver = args.version.lstrip('v').strip()
    if not re.match(r'^\d+\.\d+\.\d+$', ver):
        print('版本号格式应为 x.y.z（例如 5.10.25）', file=sys.stderr)
        sys.exit(1)

    tag = 'v' + ver
    root = pathlib.Path(__file__).resolve().parent.parent

    # 1. 更新 src/config.h 与 README.md 版本号
    cfg = root / 'src' / 'config.h'
    s = cfg.read_text(encoding='utf-8')
    new_cfg = re.sub(r'#define VERSION "[^"]+"', f'#define VERSION "{ver}"', s, count=1)
    if new_cfg != s:
        cfg.write_text(new_cfg, encoding='utf-8')
        print('src/config.h VERSION ->', ver)
    else:
        print('src/config.h 已是', ver)

    readme = root / 'README.md'
    if readme.exists():
        rs = readme.read_text(encoding='utf-8')
        rs2 = re.sub(r'(ESP8266 Smart Power Strip Firmware · v)\d+\.\d+\.\d+', r'\g<1>' + ver, rs, count=1)
        rs2 = re.sub(r'(badge/version-)\d+\.\d+\.\d+(-007aff)', r'\g<1>' + ver + r'\g<2>', rs2, count=1)
        if rs2 != rs:
            readme.write_text(rs2, encoding='utf-8')
            print('README.md version ->', ver)

    # 2. 干净编译（彻底避免增量构建遗漏 config.h 版本号更新）
    dist = root / 'dist'
    dist.mkdir(exist_ok=True)
    bin_name = f'firmware-{ver}.bin'
    bin_path = dist / bin_name
    if not args.no_build:
        run(['pio', 'run', '-e', 'esp12e', '-t', 'clean'], cwd=root)
        run(['pio', 'run', '-e', 'esp12e'], cwd=root)

    src_bin = root / '.pio' / 'build' / 'esp12e' / 'firmware.bin'
    if not src_bin.exists():
        print('未找到编译产物 .pio/build/esp12e/firmware.bin', file=sys.stderr)
        sys.exit(1)

    bin_bytes = src_bin.read_bytes()
    # 3. 强制产物校验（ESP8266 0xE9 魔数 + 大小 + 版本字符串必须匹配）
    verify_firmware_bin(bin_bytes, ver)

    bin_path.write_bytes(bin_bytes)
    sha = hashlib.sha256(bin_bytes).hexdigest()
    sha_path = dist / (bin_name + '.sha256')
    sha_path.write_text(f'{sha}  {bin_name}\n', encoding='utf-8')

    manifest = {'v': ver, 'sha256': sha, 'size': len(bin_bytes)}
    if args.notes.strip():
        manifest['notes'] = args.notes.strip()
    latest_json = dist / 'latest.json'
    latest_json.write_text(json.dumps(manifest, ensure_ascii=False), encoding='utf-8')
    print(f'[OK] dist/{bin_name}: {len(bin_bytes)} bytes | magic=0xE9 | embedded v{ver} | sha256={sha}')

    if args.dry_run:
        print('--dry-run 模式：已完成构建与校验，跳过 git commit / tag / push / GitHub Release。')
        return

    # 4. git commit & tag & push
    stage_files = [
        'src/config.h',
        'src/index_html_gz.h',
        f'dist/{bin_name}',
        f'dist/{bin_name}.sha256',
        'dist/latest.json',
    ]
    if readme.exists():
        stage_files.append('README.md')
    for f in stage_files:
        p = root / f
        if p.exists():
            run(['git', 'add', str(p)], cwd=root)

    diff_cached = run(['git', 'diff', '--cached', '--quiet'], cwd=root, check=False)
    if diff_cached.returncode != 0:
        run(['git', 'commit', '-m', f'release: {tag}'], cwd=root)
    else:
        print('无新的暂存变更，直接复用当前 HEAD 打 tag')

    run(['git', 'tag', '-f', tag], cwd=root)
    pushed = False
    for attempt in range(4):
        r = run(['git', '-c', 'http.version=HTTP/1.1', 'push', 'origin', 'main', tag], cwd=root, check=False)
        if r.returncode == 0:
            pushed = True
            break
        err_txt = (r.stderr or r.stdout or '').strip()
        if err_txt:
            print(err_txt, file=sys.stderr)
        if 'remote rejected' in err_txt or 'workflow' in err_txt:
            break
        print(f'push 网络抖动（第 {attempt+1} 次），重试…')
    if not pushed:
        print('git push 失败，请检查网络或凭据后手动推送', file=sys.stderr)
        sys.exit(1)

    # 5. GitHub Release & 附件上传
    token = git_token()
    if not token:
        print('未获取到 GitHub 凭据（git credential）——Release 将由 GitHub Actions 自动创建或可手动在网页发布')
        purge_jsdelivr(ver)
        return

    notes_md = args.notes.strip() or '- 在线固件发布（`scripts/release.py`）'
    body = (
        f'## {tag}\n\n'
        f'{notes_md}\n\n'
        f'## 校验\n| 文件 | 大小 | SHA-256 |\n|------|------|--------|\n'
        f'| `{bin_name}` | `{len(bin_bytes)}` bytes | `{sha}` |'
    )
    status, rel = gh_api('POST', f'repos/{REPO}/releases', token,
                         {'tag_name': tag, 'name': tag, 'body': body})
    rel_id = rel.get('id')
    if not rel_id:
        status, rel = gh_api('GET', f'repos/{REPO}/releases/tags/{tag}', token)
        rel_id = rel.get('id')
        print('Release 已存在（id', rel_id, '），将补传/覆盖附件')

    if rel_id:
        existing_assets = {a['name']: a['id'] for a in rel.get('assets', [])}
        for name, fpath in [(bin_name, bin_path), (bin_name + '.sha256', sha_path), ('latest.json', latest_json)]:
            if name in existing_assets:
                gh_api('DELETE', f'repos/{REPO}/releases/assets/{existing_assets[name]}', token)
            up = urllib.request.Request(
                f'https://uploads.github.com/repos/{REPO}/releases/{rel_id}/assets?name={name}',
                method='POST', data=fpath.read_bytes())
            up.add_header('Authorization', 'token ' + token)
            up.add_header('Content-Type', 'application/octet-stream')
            up.add_header('User-Agent', 'esp8266-powerstrip-release')
            with urllib.request.urlopen(up, timeout=300) as resp:
                print('asset:', name, '->', json.loads(resp.read()).get('state'))

    # 6. 主动刷新 jsDelivr CDN 缓存，缩短在线检测可见延迟
    purge_jsdelivr(ver)

    print()
    print(f'{tag} 发布完成: https://github.com/{REPO}/releases/tag/{tag}')
    print('现在打开设备页面 -> 更多设置 -> 固件更新 -> 检查更新 / 一键升级 即可在线更新。')


if __name__ == '__main__':
    main()
