package org.s2arm.android;

import android.content.Context;

import java.io.FileNotFoundException;

/**
 * 玩家看到的失败文案：做什么没成功 + 真原因（玩家能懂的一句）+ 下一步。原始异常串不上屏（同 iOS：技术细节不给玩家），
 * 只进日志：调用方在报给玩家的同时把原始串记进日志，工具和诊断照旧按它认。跟随界面语言（values / values-zh）。
 */
final class PlayerError {
    enum Reason { NO_SPACE, APK_MISMATCH, NO_ALL_FILES, IN_PLACE, NO_ACCESS, BAD_PACK, OTHER }

    private PlayerError() { }

    /** 只看异常本身归类：认不出的归 OTHER（下一步是导出诊断包），不猜。 */
    static Reason reason(Throwable error) {
        String m = String.valueOf(error == null ? null : error.getMessage());
        if (m.contains("No space left") || m.contains("ENOSPC")) return Reason.NO_SPACE;
        if (m.contains("APK identity") || m.contains("installed APK") || m.contains("the artifact is for")
                || m.contains("signing certificate")) return Reason.APK_MISMATCH;
        // 原地来源：没开「所有文件访问」（GameLibrary 真失败后核过权限才加这句）/ 原地文件夹或文件被挪走、删掉、改动
        if (m.contains("All files access is off")) return Reason.NO_ALL_FILES;
        if (m.contains("in-place")) return Reason.IN_PLACE;
        // FileNotFoundException 既可能是没权限也可能是文件缺：只按权限字样归「读不到」，缺文件归「包不完整」。
        if (error instanceof SecurityException || m.contains("Permission denied") || m.contains("EACCES")) return Reason.NO_ACCESS;
        if (error instanceof GamePack.BadPack || error instanceof BootContract.BadGame
                || error instanceof FileNotFoundException || m.contains("ENOENT")) return Reason.BAD_PACK;
        return Reason.OTHER;
    }

    /** what：R.string.player_err_import / player_err_start。返回的文案以 getString(what) 开头。 */
    static String text(Context context, int what, Throwable error) {
        int cause, next;
        switch (reason(error)) {
            case NO_SPACE: cause = R.string.player_err_no_space; next = R.string.player_err_no_space_next; break;
            case APK_MISMATCH: cause = R.string.player_err_apk; next = R.string.player_err_apk_next; break;
            case NO_ALL_FILES: cause = R.string.player_err_all_files; next = R.string.player_err_all_files_next; break;
            case IN_PLACE: cause = R.string.player_err_in_place; next = R.string.player_err_in_place_next; break;
            case NO_ACCESS: cause = R.string.player_err_access; next = R.string.player_err_access_next; break;
            case BAD_PACK: cause = R.string.player_err_pack; next = R.string.player_err_pack_next; break;
            default: cause = R.string.player_err_other; next = R.string.player_err_other_next; break;
        }
        return context.getString(R.string.player_err_fmt, context.getString(what), context.getString(cause), context.getString(next));
    }

    /** 原生原因串的开头（android/native/direct/vk_device.c 的 fail 文本；android/tests/vk_api_floor_test.sh 核两边一致）。 */
    static final String VK_GPU_10 = "GPU supports only Vulkan 1.0", VK_LOADER_BELOW_11 = "Vulkan loader below 1.1";

    /** 起局自检按 NPDM 停的 32 位款（android/native/runtime/platform/selfcheck_android.inc 的 S2A_NPDM_*_WHY；
     *  android/tests/npdm_selfcheck_test.sh 核两边一致）：AArch32 程序、32 位地址空间（类型 0 / 2）都按「32 位游戏」一句告诉玩家。 */
    static final String NPDM_AARCH32 = "unsupported game: 32-bit (AArch32) program", NPDM_AS32 = "unsupported game: 32-bit address space";

    /** 运行时停局（HostApi stop 的细节串）里认得出的原因换成玩家看得懂的话；认不出返回 null，调用方照旧显示原始串。
     *  只解释已经发生的失败，不在启动前拦；细节串由调用方记日志。 */
    static String stopText(Context context, String detail) {
        if (detail == null) return null;
        int cause, next;
        if (detail.contains(VK_GPU_10) || detail.contains(VK_LOADER_BELOW_11)) { cause = R.string.player_err_vulkan10; next = R.string.player_err_vulkan10_next; }
        else if (detail.contains(NPDM_AARCH32) || detail.contains(NPDM_AS32)) { cause = R.string.player_err_32bit; next = R.string.player_err_32bit_next; }
        else return null;
        return context.getString(R.string.player_err_fmt, context.getString(R.string.player_err_start),
            context.getString(cause), context.getString(next));
    }
}
