# Walks through every screen on the emulator, taking pictures and watching for crashes.
import subprocess, time, re, sys, os
import xml.etree.ElementTree as ET
PKG = 'com.gentlegiant2.textureextractor'
SCAN = f'/storage/emulated/0/Android/data/{PKG}/files/scans/20261222-181800'
os.makedirs('shots', exist_ok=True)
problems = []
def adb(*a, **k): return subprocess.run(['adb'] + list(a), capture_output=True, timeout=120, **k).stdout
def sh(c): return adb('shell', c).decode(errors='replace')
def nodes():
    for _ in range(4):
        sh('uiautomator dump /sdcard/ui.xml')
        try: return list(ET.fromstring(sh('cat /sdcard/ui.xml')).iter('node'))
        except ET.ParseError: time.sleep(2)
    return []
def center(n):
    a = [int(v) for v in re.findall(r'\d+', n.get('bounds'))]
    return (a[0] + a[2]) // 2, (a[1] + a[3]) // 2, a
def find(name, loose=False):
    all_ = nodes()
    for match in (str.__eq__, str.startswith) + ((str.__contains__,) if loose else ()):
        for n in all_:
            if match(n.get('text', ''), name) or match(n.get('content-desc', ''), name): return n
    problems.append('not on screen: ' + name); print('NOT FOUND', name, flush=True)
def tap(name, wait=2, hold=0):
    n = find(name)
    if n is None: return False
    x, y, _ = center(n)
    sh(f'input swipe {x} {y} {x} {y} {hold}' if hold else f'input tap {x} {y}'); time.sleep(wait); return True
def shot(name, wait=1):
    time.sleep(wait)
    open(f'shots/{name}.png', 'wb').write(adb('exec-out', 'screencap', '-p'))
    crash = adb('logcat', '-d', '-b', 'crash').decode(errors='replace')
    top = sh('dumpsys activity activities | grep -m1 ResumedActivity').strip()
    print(f'== {name}: {top.split()[-2] if top else "?"}', flush=True)
    if crash.strip():
        print(crash[:6000]); problems.append('crash at ' + name); adb('logcat', '-b', 'crash', '-c')
def start(activity, extra='', wait=4):
    print(sh(f'am start -W -n {PKG}/.{activity} {extra}').strip().split('\n')[0], flush=True); time.sleep(wait)
def home(): sh(f'am force-stop {PKG}'); time.sleep(1)
result = f"--es dir {SCAN} --es title 'Today'"

home(); start('MainActivity', wait=8); shot('01-library')
n = find('6:18', loose=True)
if n is not None:
    x, y, _ = center(n); sh(f'input swipe {x} {y - 120} {x} {y - 120} 900'); time.sleep(2); shot('02-long-press')
    sh('input keyevent BACK'); time.sleep(1)
    sh(f'input tap {x} {y - 120}'); time.sleep(6); shot('03-result')
else: start('ResultActivity', result, 8); shot('03-result')
tap('Normal'); shot('04-normal', 3)
tap('Height'); shot('05-height', 5)
tap('More'); shot('06-menu')
tap('Normal strength'); shot('07-strength'); tap('4×', 6); shot('08-strength-4')
tap('Color')
tap('Seamless', 25); shot('09-seamless', 3)
tap('Seamless', 4)
tap('Crop', 6); shot('10-crop')
n = find('Crop box')
if n is not None:
    _, _, a = center(n)
    w, h = a[2] - a[0], a[3] - a[1]
    s = min((w - 122) / 2048, (h - 122) / 1536)
    left, top = a[0] + (w - 2048 * s) / 2, a[1] + (h - 1536 * s) / 2
    x0, y0 = int(left + 64 * s), int(top + 64 * s)
    sh(f'input swipe {x0 + 5} {y0 + 5} {x0 + 300} {y0 + 200} 700'); time.sleep(1); shot('11-crop-dragged')
tap('Square'); shot('12-crop-square')
tap('Done', 5); shot('13-result-cropped')
tap('3D view', 20); shot('14-3d', 8)
n = find('Repeat')
if n is not None:
    x, y, a = center(n)
    W = int(re.findall(r'\d+', sh('wm size'))[-2])
    sh(f'input tap {W // 2} {a[3] + 45}'); shot('15-3d-repeat', 10)
tap('Lighting', 4); shot('16-3d-lighting', 4)
tap('Park', 8); shot('17-3d-park', 10)
tap('Plane', 10); shot('18-3d-plane', 10)
tap('Vase', 10); shot('19-3d-vase', 10)
home(); start('MainActivity', wait=8); shot('20-library-after', 3)
tap('More'); shot('21-library-menu')
tap('Camera check', 4); shot('22-camera-check')
home(); sh(f'pm grant {PKG} android.permission.CAMERA')
start('ScanActivity', '--es mode NORMAL', 10); shot('23-scan', 3)
tap('Auto', 2); shot('24-scan-auto-off')
tap('Close', 3); shot('25-closed')
print('PROBLEMS:', problems)
sys.exit(1 if any(p.startswith('crash') for p in problems) else 0)
