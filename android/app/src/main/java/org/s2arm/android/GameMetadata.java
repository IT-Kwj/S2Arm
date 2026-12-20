package org.s2arm.android;

import java.io.File;
import java.io.IOException;

/**
 * A0 layout metadata: the display name/version live in the active revision
 * (ctl/control.nacp), not at the game root. Pure Java so the host test can
 * cover a layout whose root only has current.json and revisions/.
 */
final class GameMetadata {
    private GameMetadata() {
    }

    static GamePack.Info read(File gameRoot, BootContract.Game boot) throws IOException, GamePack.BadPack {
        GamePack.Info info = new GamePack.Info();
        File content = boot.contentDir(gameRoot);
        GamePack.describe(info, GamePack.read(new File(content, boot.control)),
            GamePack.read(new File(content, boot.npdm)));
        info.titleId = boot.titleId;   // 卡片按安装目录 / artifact 身份显示（旧包迁号前仍是旧号）
        return info;
    }
}
