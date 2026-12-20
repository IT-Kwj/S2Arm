#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""包身份从应用号换成程序本体号（#3306）后，按旧号存的每款设置跟着迁到新号：真 GameIdentityPrefs / GameRumble，Android 边界换成离线替身。
核：
- 社区补丁 / 满屏 / 帧率 / 游戏语言四个 SharedPreferences 与震动档位文件：旧号有、新号没有 → 迁到新号、旧号删掉；
- 新号上已有的不覆盖（旧号那份原样留着）；旧号上没有的不动；from == to / 空号什么都不做；
- 四个偏好文件名就是各设置类真在用的那几个（改名了这里跟着红）；
- 接线：GameInstall.migrateIdentity 记下迁移来源；GameLibrary 两处装好回调（导入 / 两件套）都调迁移。
存档根与事务目录的迁移见 GameInstallTest（PR #3327 作者用例）。没跑真机。
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ANDROID = Path(__file__).resolve().parents[1]
JAVA = ANDROID / 'app/src/main/java/org/s2arm/android'

STUBS = {
'android/content/SharedPreferences.java': '''package android.content; public class SharedPreferences { public java.util.Map<String,String> data=new java.util.HashMap<>();
 public String getString(String k,String d){return data.getOrDefault(k,d);} public SharedPreferences edit(){return this;}
 public SharedPreferences putString(String k,String v){data.put(k,v);return this;} public SharedPreferences remove(String k){data.remove(k);return this;} public void apply(){} }''',
'android/content/Context.java': '''package android.content; public class Context {public static final int MODE_PRIVATE=0; public java.io.File files;
 public java.util.Map<String,SharedPreferences> prefs=new java.util.HashMap<>();
 public SharedPreferences getSharedPreferences(String n,int m){return prefs.computeIfAbsent(n,k->new SharedPreferences());} public java.io.File getFilesDir(){return files;} }''',
'android/util/Log.java': '''package android.util; public class Log {public static int i(String a,String b){return 0;} }''',
# 设置类只取文件名常量：真值由 test_pref_names 对着源文件核
'org/s2arm/android/CommunityPatchSettings.java': '''package org.s2arm.android; final class CommunityPatchSettings {
 static final String PREFS = "cpatch"; static final String FULLSCREEN = "fullscreen"; static final String FPS = "fps60"; }''',
'org/s2arm/android/GameLanguageSettings.java': '''package org.s2arm.android; final class GameLanguageSettings { static final String PREFS = "game_language"; }''',
}

PROBE = r'''package org.s2arm.android;
import android.content.*; import java.nio.file.*; import java.util.*;
public class IdentityProbe {
 static int checks;
 static void ck(boolean ok,String why){checks++;if(!ok)throw new AssertionError(why);}
 static String get(Context c,String n,String k){return c.getSharedPreferences(n,0).data.get(k);}
 public static void main(String[] a) throws Exception {
  String OLD="0100FE701475A000", NEW="0100000000ABCDEF";
  String[] names={"cpatch","fullscreen","fps60","game_language"};
  // 旧号四项 + 震动 → 全迁
  Context c=new Context(); c.files=Files.createTempDirectory("s2a-identity").toFile();
  c.getSharedPreferences("cpatch",0).data.put(OLD,"patchA"); c.getSharedPreferences("fullscreen",0).data.put(OLD,"1");
  c.getSharedPreferences("fps60",0).data.put(OLD,"0"); c.getSharedPreferences("game_language",0).data.put(OLD,"Japanese");
  c.getSharedPreferences("cpatch",0).data.put("0100000000099999","other");
  GameRumble.write(c.files,OLD,3);
  int moved=GameIdentityPrefs.migrate(c,OLD,NEW);
  ck(moved==5,"all five settings moved (got "+moved+")");
  ck("patchA".equals(get(c,"cpatch",NEW))&&"1".equals(get(c,"fullscreen",NEW))&&"0".equals(get(c,"fps60",NEW))&&"Japanese".equals(get(c,"game_language",NEW)),"values land on the new id");
  for(String n:names) ck(get(c,n,OLD)==null,"old key removed: "+n);
  ck("other".equals(get(c,"cpatch","0100000000099999")),"other games untouched");
  ck(GameRumble.read(c.files,NEW)==3,"rumble level moved"); ck(GameRumble.read(c.files,OLD)==GameRumble.DEFAULT,"old rumble file gone");
  // 新号上已有的不覆盖，旧号那份留着
  Context d=new Context(); d.files=Files.createTempDirectory("s2a-identity").toFile();
  d.getSharedPreferences("fullscreen",0).data.put(OLD,"1"); d.getSharedPreferences("fullscreen",0).data.put(NEW,"0");
  d.getSharedPreferences("fps60",0).data.put(OLD,"1");
  GameRumble.write(d.files,OLD,3); GameRumble.write(d.files,NEW,1);
  moved=GameIdentityPrefs.migrate(d,OLD,NEW);
  ck("0".equals(get(d,"fullscreen",NEW)),"new id value is not overwritten"); ck("1".equals(get(d,"fullscreen",OLD)),"old value kept when the new id already has one");
  ck("1".equals(get(d,"fps60",NEW))&&get(d,"fps60",OLD)==null,"the other setting still moves");
  ck(GameRumble.read(d.files,NEW)==1&&GameRumble.read(d.files,OLD)==3,"existing rumble on the new id is not overwritten");
  ck(moved==1,"only the free slot counted (got "+moved+")");
  // 同号 / 空号：什么都不做
  Context e=new Context(); e.files=Files.createTempDirectory("s2a-identity").toFile();
  e.getSharedPreferences("cpatch",0).data.put(NEW,"x");
  ck(GameIdentityPrefs.migrate(e,NEW,NEW)==0&&"x".equals(get(e,"cpatch",NEW)),"same id: nothing");
  ck(GameIdentityPrefs.migrate(e,null,NEW)==0&&GameIdentityPrefs.migrate(e,"",NEW)==0&&GameIdentityPrefs.migrate(null,OLD,NEW)==0,"no source: nothing");
  System.out.println("game identity prefs: "+checks+" checks");
 }
}
'''


class GameIdentityPrefsTest(unittest.TestCase):
    def run_probe(self, mutation=None):
        source = (JAVA / 'GameIdentityPrefs.java').read_text(encoding='utf-8')
        if mutation:
            self.assertEqual(source.count(mutation[0]), 1, mutation[0])
            source = source.replace(*mutation)
        stubs = dict(STUBS)
        stubs['org/s2arm/android/GameIdentityPrefs.java'] = source
        stubs['org/s2arm/android/GameRumble.java'] = (JAVA / 'GameRumble.java').read_text(encoding='utf-8')
        stubs['org/s2arm/android/IdentityProbe.java'] = PROBE
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for rel, text in stubs.items():
                path = root / 'src' / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding='utf-8')
            sources = [str(p) for p in (root / 'src').rglob('*.java')]
            subprocess.run(['javac', '-encoding', 'UTF-8', '-d', str(root / 'out')] + sources, check=True)
            return subprocess.run(['java', '-cp', str(root / 'out'), 'org.s2arm.android.IdentityProbe'], text=True, capture_output=True)

    def test_probe(self):
        run = self.run_probe()
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        print(run.stdout.strip())

    def test_pref_names(self):
        # 替身里的四个文件名要和设置类真在用的一致：改了名这里红，免得迁移悄悄迁错文件
        patch = (JAVA / 'CommunityPatchSettings.java').read_text(encoding='utf-8')
        lang = (JAVA / 'GameLanguageSettings.java').read_text(encoding='utf-8')
        for want in ('static final String PREFS = "cpatch";', 'static final String FULLSCREEN = "fullscreen";', 'static final String FPS = "fps60";'):
            self.assertIn(want, patch)
        self.assertIn('static final String PREFS = "game_language";', lang)
        prefs = (JAVA / 'GameIdentityPrefs.java').read_text(encoding='utf-8')
        self.assertRegex(prefs, r'CommunityPatchSettings\.PREFS, CommunityPatchSettings\.FULLSCREEN, CommunityPatchSettings\.FPS, GameLanguageSettings\.PREFS')

    def test_wiring(self):
        install = (JAVA / 'GameInstall.java').read_text(encoding='utf-8')
        body = install[install.index('private static void migrateIdentity('):]
        body = body[:body.index('\n    }\n')]
        guard = body.index('if (oldTitle == null || oldTitle.isEmpty() || oldTitle.equals(newTitle)) return;')
        self.assertLess(guard, body.index('result.migratedFromTitleId = oldTitle;'), 'GameInstall: source recorded only when a migration really runs')
        library = (JAVA / 'GameLibrary.java').read_text(encoding='utf-8')
        self.assertEqual(library.count('GameIdentityPrefs.migrate(context, '), 2, 'GameLibrary: import and two-file import both migrate')
        report = library[library.index('private void reportInstalled('):]
        report = report[:report.index('\n    }\n')]
        self.assertIn('if (r.migratedFromTitleId != null) GameIdentityPrefs.migrate(context, r.migratedFromTitleId, r.titleId);', report)
        two = library[library.index('TwoFileImport.scan('):]
        two = two[:two.index('listener.onImportResult(result);')]
        self.assertIn('GameIdentityPrefs.migrate(context, installed.migratedFromTitleId, installed.titleId)', two)
        print('game identity prefs wiring: GameInstall.migrateIdentity records the source → GameLibrary reportInstalled / two-file import migrate')

    def test_save_root_same_path(self):
        # GameInstall 迁存档自带 saveRoot（宿主单测编不进 GameSession），路径要与 GameSession.saveRoot 一致：
        # GameSession = userRoot（privateRoot + "user/0"）+ "saves/" + 号；GameInstall = privateRoot + "user/0/saves/" + 号
        inst = (JAVA / 'GameInstall.java').read_text(encoding='utf-8')
        sess = (JAVA / 'GameSession.java').read_text(encoding='utf-8')
        self.assertIn('return new File(privateRoot, "user/0/saves/" + titleId);', inst)
        self.assertIn('static File userRoot(File privateRoot) { return new File(privateRoot, "user/0"); }', sess)
        self.assertIn('return new File(userRoot(privateRoot), "saves/" + titleId);', sess)
        self.assertNotIn('GameSession.saveRoot(', inst.replace('与 GameSession.saveRoot 同一路径', ''))

    def test_negative_controls(self):
        print('【负对照开始】', flush=True)   # 变异按设计红的输出不进门禁红步摘要（tools/test_wired_lint.py 负对照标记）
        self.addCleanup(lambda: print('【负对照结束】', flush=True))
        for old, new, want in [
            ('            if (p.getString(to, null) == null) { p.edit().putString(to, v).remove(from).apply(); moved++; }',
             '            { p.edit().putString(to, v).remove(from).apply(); moved++; }', 'new id value is not overwritten'),       # 覆盖新号
            ('p.edit().putString(to, v).remove(from).apply();', 'p.edit().putString(to, v).apply();', 'old key removed: cpatch'),   # 旧号不删
            ('            try { Files.move(oldRumble.toPath(), newRumble.toPath()); moved++; }', '            try { Files.size(oldRumble.toPath()); moved++; }',
             'rumble level moved'),                                                                                                # 震动不迁
            ('CommunityPatchSettings.FPS, ', '', 'all five settings moved'),                                                       # 漏一个文件
        ]:
            with self.subTest(mutant=new.strip() or old.strip()):
                run = self.run_probe((old, new))
                self.assertNotEqual(run.returncode, 0, old)
                self.assertIn('java.lang.AssertionError: ' + want, run.stderr, old)
                print('  %s → %s' % (old.strip().splitlines()[0][:60], want), flush=True)


if __name__ == '__main__':
    unittest.main()
