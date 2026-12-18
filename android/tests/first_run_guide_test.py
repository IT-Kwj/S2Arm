#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""首次进入游戏库的引导（FirstRunGuide，照 iOS shell/Sources/S2ArmShellHost/S2ArmGuideView.swift；读源码与资源核，不跑真机、不渲染）：
- 三页：页眉 / 标题 / 说明的键按页排好，六种语言（values / zh / es / fr / ja / zh-Hant）都有、不空；
  页眉、标题、底栏按钮、示意图短码提示照 iOS 字符串表的译文逐字搬（期望值从 iOS Localizable.xcstrings 手抄，不从被测资源推）；
  改成安卓说法的说明里，提到的按钮名就是安卓界面上那颗按钮的字（游戏设置 / 金手指 / 导入 txt）。
- 看过就不再弹：SharedPreferences guide / guide_seen_v1，showIfFirst 先查看过没有。
- 跳过（第一页左钮）、开始玩（最后一页右钮）都走 close() → 记看过；库页销毁只收窗口、不算看过。
- 首次进库页会弹：LibraryActivity.onCreate 在 setContentView 之后调 showIfFirst。
- 返回键关闭：Dialog 可取消，取消也记看过；手柄左右翻页、A 下一页 / 完成、B 关（同 iOS guideInput）。
- 手机横屏高度不到 520 dp 左图右文（同 iOS compact）；示意图现画、不带图片资源；界面文字全走资源。
负对照：每条各改坏一次，必须红在对应那一条。
"""
from pathlib import Path
import re
import sys
import unittest
import xml.etree.ElementTree as ET

sys.path.insert(0, str(Path(__file__).resolve().parent))
from app_ui_wiring_test import body, code  # noqa: E402  同一套源码切片工具

ANDROID = Path(__file__).resolve().parents[1]
JAVA = ANDROID / 'app/src/main/java/org/s2arm/android'
RES = ANDROID / 'app/src/main/res'
LANGS = ('values', 'values-zh', 'values-es', 'values-fr', 'values-ja', 'values-b+zh+Hant')
FILES = {'guide': JAVA / 'FirstRunGuide.java', 'library': JAVA / 'LibraryActivity.java'}
FILES.update({lang: RES / lang / 'strings.xml' for lang in LANGS})

# 三页的键（页眉、标题、说明）：iOS 三页 ① 设置 ② 金手指 ③ 故障报修；金手指页 iOS 第 3 条「选中游戏 → 调节图标 → 金手指」
#   安卓没有（金手指只在游戏内菜单，游戏库不加入口，见 CheatsPanel 文件头），所以两条
KICKERS = ['guide_kicker_settings', 'guide_kicker_cheats', 'guide_kicker_report']
TITLES = ['guide_title_settings', 'guide_title_cheats', 'guide_title_report']
LINES = [['guide_settings_app', 'guide_settings_game', 'guide_settings_ingame'],
         ['guide_cheats_import', 'guide_cheats_ingame'],
         ['guide_report_where', 'guide_report_code', 'guide_report_ingame']]
SEEN_KEY = 'guide_seen_v1'
COMPACT_DP = 520

# iOS Localizable.xcstrings 的译文（en / zh-Hans / es / fr / ja / zh-Hant），手抄
IOS = {
    'guide_kicker_settings': ('Settings', '设置', 'Ajustes', 'Réglages', '設定', '設定'),
    'guide_kicker_cheats': ('Cheats', '金手指', 'Trucos', 'Codes de triche', 'チート', '金手指'),
    'guide_kicker_report': ('Report a problem', '故障报修', 'Informar de un problema', 'Signaler un problème', '問題を報告', '故障報修'),
    'guide_title_settings': ('Where to find the settings', '设置在哪', 'Dónde encontrar los ajustes', 'Où trouver les réglages', '設定の場所', '設定在哪'),
    'guide_title_cheats': ('Turn cheats on one by one', '金手指，进游戏逐条打开', 'Activa los trucos uno por uno',
                           'Activer les codes de triche un par un', 'チートは 1 つずつオンにする', '金手指，進遊戲逐條開啟'),
    'guide_title_report': ('Stuck? Send us a report', '遇到问题，一键报修', '¿Problemas? Envíanos un informe',
                           'Bloqué ? Envoyez-nous un rapport', '困ったら問題を報告', '遇到問題，一鍵報修'),
    'guide_report_where': ('**Gear at the top right → Report a problem** at the bottom.', '**右上角齿轮 → 最下面的「故障报修」**。',
                           '**Engranaje arriba a la derecha → Informar de un problema** al final.',
                           '**Roue dentée en haut à droite → Signaler un problème** en bas.',
                           '**右上の歯車 → 一番下の「問題を報告」**。', '**右上角齒輪 → 最下面的「故障報修」**。'),
    'guide_skip': ('Skip', '跳过', 'Omitir', 'Passer', 'スキップ', '跳過'),
    'guide_back': ('Back', '返回', 'Atrás', 'Retour', '戻る', '返回'),
    'guide_next': ('Next', '下一步', 'Siguiente', 'Suivant', '次へ', '下一步'),
    'guide_start': ('Start playing', '开始玩', 'Empezar a jugar', 'Commencer à jouer', 'プレイを開始', '開始玩'),
    'guide_art_code_hint': ('Paste this code in the group chat or a GitHub issue', '把这个码贴到群里或 GitHub 帖子',
                            'Pega este código en el chat del grupo o en un issue de GitHub', 'Collez ce code dans le groupe de discussion ou une issue GitHub',
                            'このコードをグループチャットまたは GitHub の Issue に貼り付けてください', '把這個碼貼到群裡或 GitHub 帖子'),
}
# 改成安卓说法的说明：里面要出现安卓界面上那颗按钮的字（同一语言的资源）
NAMES_BUTTON = {'guide_settings_game': 'settings_game_section', 'guide_cheats_ingame': 'cheats_title', 'guide_cheats_import': 'cheats_import_any'}
# 安卓上没有的 iOS 说法（中文）：不许留在说明里
NOT_ON_ANDROID = {'guide_cheats_ingame': 'S 级优化', 'guide_settings_app': '声音', 'guide_report_code': '可以不写'}
# FirstRunGuide 里允许的字面量（偏好名、日志、加粗记号、示意图里的短码与手柄数字、页码分隔）
LITERALS = {'guide', SEEN_KEY, 'S2Arm', 'Library: first-run guide seen (closed on page ', ')', '**', 'D-96EB', '1', ' / '}


def strings(xml):
    return {n.attrib['name']: (n.text or '').replace("\\'", "'").replace('\\"', '"') for n in ET.fromstring(xml).findall('string')}


def int_array(src, name):
    m = re.search(r'static final int\[\] %s = \{([^}]*)\};' % name, src)
    return None if m is None else re.findall(r'R\.string\.(\w+)', m.group(1))


def problems(src):
    bad = []

    def need(ok, what):
        if not ok:
            bad.append(what)

    g, lib = src['guide'], src['library']
    tables = {lang: strings(src[lang]) for lang in LANGS}

    # —— 1. 三页、键、六语 ——
    need(re.search(r'static final int PAGES = 3;', g) is not None, 'pages: three pages')
    need(int_array(g, 'KICKERS') == KICKERS and int_array(g, 'TITLES') == TITLES, 'pages: kicker / title keys in page order')
    m = re.search(r'static final int\[\]\[\] LINES = \{(.*?)\};', g, re.S)
    rows = [] if m is None else [re.findall(r'R\.string\.(\w+)', r) for r in re.findall(r'\{([^{}]*)\}', m.group(1))]
    need(rows == LINES, 'pages: line keys in page order: %s' % rows)
    used = KICKERS + TITLES + [k for row in LINES for k in row] + ['guide_skip', 'guide_back', 'guide_next', 'guide_start', 'guide_art_code_hint']
    missing = ['%s:%s' % (lang, k) for lang in LANGS for k in used if not tables[lang].get(k, '').strip()]
    need(not missing, 'strings: every key in all six languages: %s' % missing[:6])
    need(all('R.string.%s' % k in g for k in ['guide_skip', 'guide_back', 'guide_next', 'guide_start', 'guide_art_code_hint']),
         'strings: footer and art keys used by the guide')
    off = ['%s:%s' % (lang, k) for k, want in IOS.items() for lang, text in zip(LANGS, want) if tables[lang].get(k) != text]
    need(not off, 'strings: kicker / title / footer / unchanged line verbatim from iOS: %s' % off[:6])
    unnamed = ['%s:%s' % (lang, k) for k, label in NAMES_BUTTON.items() for lang in LANGS
               if tables[lang].get(label, '\0').rstrip('…') not in tables[lang].get(k, '')]
    need(not unnamed, 'strings: adapted lines name the real Android buttons: %s' % unnamed[:6])
    stale = [k for k, ios in NOT_ON_ANDROID.items() if ios in tables['values-zh'].get(k, '')]
    need(not stale, 'strings: no iOS-only wording left: %s' % stale)

    # —— 2. 看过就不再弹 ——
    need(re.search(r'static final String PREFS = "guide", SEEN = "%s";' % SEEN_KEY, g) is not None, 'seen: stored as guide / guide_seen_v1')
    need('return context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getBoolean(SEEN, false);' in body(g, 'static boolean seen('),
         'seen: read from the same preference, default not seen')
    first = body(g, 'static FirstRunGuide showIfFirst(')
    need(re.search(r'\{\s*if \(seen\(activity\)\) return null;', first) is not None and first.find('return null;') < first.find('.show()'),
         'seen: showIfFirst returns before showing once seen')

    # —— 3. 跳过 / 开始玩记看过；库页销毁不算 ——
    need('back.setOnClickListener(v -> { if (page == 0) close(); else go(page - 1); });' in g, 'close: Skip on the first page closes')
    need('next.setOnClickListener(v -> { if (page >= PAGES - 1) close(); else go(page + 1); });' in g, 'close: Start playing on the last page closes')
    go = body(g, 'private void go(int target)')
    need('back.setText(page == 0 ? R.string.guide_skip : R.string.guide_back);' in go
         and 'next.setText(page >= PAGES - 1 ? R.string.guide_start : R.string.guide_next);' in go, 'close: Skip / Back and Next / Start playing labels')
    close = body(g, 'void close()')
    need('markSeen();' in close and 'dialog.dismiss();' in close, 'close: close() marks seen')
    need('.edit().putBoolean(SEEN, true).apply();' in body(g, 'private void markSeen()'), 'close: markSeen writes guide_seen_v1 = true')
    need('markSeen' not in body(g, 'void dismiss()'), 'close: dismiss on destroy does not mark seen')

    # —— 4. 首次进库页会弹 ——
    create = body(lib, 'public void onCreate(Bundle state)')
    shown_at, view_at = create.find('guide = FirstRunGuide.showIfFirst(this);'), create.find('setContentView(root);')
    need(-1 < view_at < shown_at and lib.count('FirstRunGuide.showIfFirst(') == 1, 'library: onCreate shows the guide once the library view is set')
    need('if (guide != null) guide.dismiss();' in body(lib, 'protected void onDestroy()'), 'library: onDestroy only dismisses the window')

    # —— 5. 返回键 / 手柄 ——
    need('dialog.setCancelable(true);' in g and 'dialog.setOnCancelListener(d -> markSeen());' in g, 'back: the back key closes and marks seen')
    need('dialog.setOnKeyListener((d, keyCode, event) -> key(keyCode, event));' in g, 'pad: keys go to the guide while it is open')
    key = body(g, 'private boolean key(int keyCode, KeyEvent event)')
    need('KEYCODE_BACK' not in key, 'back: the back key is not swallowed')
    need('case KeyEvent.KEYCODE_DPAD_RIGHT: if (down) go(Math.min(page + 1, PAGES - 1)); return true;' in key
         and 'case KeyEvent.KEYCODE_DPAD_LEFT: if (down) go(Math.max(page - 1, 0)); return true;' in key, 'pad: left / right turn pages')
    need('case KeyEvent.KEYCODE_BUTTON_A: if (down) { if (page >= PAGES - 1) close(); else go(page + 1); } return true;' in key, 'pad: A is next / done')
    need('case KeyEvent.KEYCODE_BUTTON_B: if (down) close(); return true;' in key, 'pad: B closes')

    # —— 6. 版式与资源 ——
    need(re.search(r'static final float COMPACT_BELOW_DP = %d;' % COMPACT_DP, g) is not None and 'boolean compact = heightDp < COMPACT_BELOW_DP;' in g,
         'layout: compact (art left, text right) below 520 dp high')
    need(not re.search(r'R\.drawable|R\.mipmap|BitmapFactory|ImageView', code(g)), 'layout: art drawn in code, no image resources')
    lits = set(re.findall(r'"((?:[^"\\]|\\.)*)"', code(g)))
    need(lits <= LITERALS, 'strings: no hard-coded text in FirstRunGuide: %s' % sorted(lits - LITERALS))
    return bad


class FirstRunGuideTest(unittest.TestCase):
    def sources(self):
        return {k: p.read_text(encoding='utf-8') for k, p in FILES.items()}

    def test_wiring(self):
        self.assertEqual(problems(self.sources()), [])
        print('first-run guide: 3 pages (%s lines) in 6 languages, iOS wording verbatim where unchanged; seen once (%s); '
              'Skip / Start playing / back key / B mark seen; shown from LibraryActivity.onCreate; pad left/right/A/B; compact < %d dp'
              % ('/'.join(str(len(r)) for r in LINES), SEEN_KEY, COMPACT_DP))

    def test_negative_controls(self):
        print('【负对照开始】', flush=True)   # 变异按设计红的输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
        self.addCleanup(lambda: print('【负对照结束】', flush=True))
        for key, old, new, want in [
            # 1. 三页、键、六语
            ('guide', 'static final int PAGES = 3;', 'static final int PAGES = 2;', 'pages: three pages'),
            ('guide', '{R.string.guide_cheats_import, R.string.guide_cheats_ingame},', '{R.string.guide_cheats_import},', 'pages: line keys in page order'),
            ('values-ja', '    <string name="guide_title_cheats">チートは 1 つずつオンにする</string>\n', '', 'strings: every key in all six languages'),
            ('values-b+zh+Hant', '<string name="guide_skip">跳過</string>', '<string name="guide_skip">略過</string>',
             'strings: kicker / title / footer / unchanged line verbatim from iOS'),
            ('values-zh', '<string name="guide_next">下一步</string>', '<string name="guide_next">下一页</string>',
             'strings: kicker / title / footer / unchanged line verbatim from iOS'),
            ('values-fr', '**roue dentée en haut à gauche → Codes de triche**', '**roue dentée en haut à gauche → Triche**',
             'strings: adapted lines name the real Android buttons'),
            ('values-zh', '游戏里：**左上角齿轮 → 金手指**', '游戏里：**左上角齿轮 → S 级优化 → 金手指**', 'strings: no iOS-only wording left'),
            ('guide', 'back.setText(page == 0 ? R.string.guide_skip : R.string.guide_back);', 'back.setText(page == 0 ? "Skip" : "Back");',
             'strings: no hard-coded text in FirstRunGuide'),
            # 2. 看过就不再弹
            ('guide', 'SEEN = "guide_seen_v1"', 'SEEN = "seen"', 'seen: stored as guide / guide_seen_v1'),
            ('guide', '        if (seen(activity)) return null;\n', '', 'seen: showIfFirst returns before showing once seen'),
            ('guide', '.getBoolean(SEEN, false);', '.getBoolean(SEEN, true);', 'seen: read from the same preference'),
            # 3. 跳过 / 开始玩
            ('guide', 'back.setOnClickListener(v -> { if (page == 0) close(); else go(page - 1); });',
             'back.setOnClickListener(v -> { if (page == 0) dialog.dismiss(); else go(page - 1); });', 'close: Skip on the first page closes'),
            ('guide', 'next.setOnClickListener(v -> { if (page >= PAGES - 1) close(); else go(page + 1); });',
             'next.setOnClickListener(v -> { if (page >= PAGES - 1) dismiss(); else go(page + 1); });', 'close: Start playing on the last page closes'),
            ('guide', '    void close() {\n        markSeen();\n', '    void close() {\n', 'close: close() marks seen'),
            ('guide', '.edit().putBoolean(SEEN, true).apply();', '.edit().putBoolean(SEEN, false).apply();', 'close: markSeen writes guide_seen_v1 = true'),
            ('guide', '        if (dialog.isShowing()) dialog.dismiss();\n', '        if (dialog.isShowing()) close();\n        markSeen();\n',
             'close: dismiss on destroy does not mark seen'),
            # 4. 首次进库页会弹
            ('library', '        guide = FirstRunGuide.showIfFirst(this);', '', 'library: onCreate shows the guide'),
            ('library', '        if (guide != null) guide.dismiss();', '        if (guide != null) guide.close();', 'library: onDestroy only dismisses'),
            # 5. 返回键 / 手柄
            ('guide', 'dialog.setCancelable(true);', 'dialog.setCancelable(false);', 'back: the back key closes and marks seen'),
            ('guide', 'dialog.setOnCancelListener(d -> markSeen());', 'dialog.setOnCancelListener(d -> { });', 'back: the back key closes and marks seen'),
            ('guide', '            default: return false;', '            case KeyEvent.KEYCODE_BACK: return true;\n            default: return false;',
             'back: the back key is not swallowed'),
            ('guide', 'case KeyEvent.KEYCODE_DPAD_LEFT: if (down) go(Math.max(page - 1, 0)); return true;',
             'case KeyEvent.KEYCODE_DPAD_LEFT: return true;', 'pad: left / right turn pages'),
            ('guide', 'case KeyEvent.KEYCODE_BUTTON_A: if (down) { if (page >= PAGES - 1) close(); else go(page + 1); } return true;',
             'case KeyEvent.KEYCODE_BUTTON_A: if (down) go(Math.min(page + 1, PAGES - 1)); return true;', 'pad: A is next / done'),
            ('guide', 'case KeyEvent.KEYCODE_BUTTON_B: if (down) close(); return true;', 'case KeyEvent.KEYCODE_BUTTON_B: if (down) dismiss(); return true;',
             'pad: B closes'),
            # 6. 版式
            ('guide', 'COMPACT_BELOW_DP = 520;', 'COMPACT_BELOW_DP = 480;', 'layout: compact'),
        ]:
            with self.subTest(mutant=key + ': ' + (new or old).strip()[:60]):
                src = self.sources()
                self.assertEqual(src[key].count(old), 1, old)
                src[key] = src[key].replace(old, new)
                bad = problems(src)
                hit = [b for b in bad if b.startswith(want)]
                self.assertTrue(hit, '%s: not red at %r; got %s' % ((new or old).strip(), want, bad))
                print('  %s → %s' % ((new or old).strip()[:60], hit[0][:70]), flush=True)


if __name__ == '__main__':
    unittest.main()
