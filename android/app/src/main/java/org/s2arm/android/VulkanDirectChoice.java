package org.s2arm.android;

/**
 * Vulkan 款直连的冷启动选择（#274 零配置就绪判定）。取值与 native direct_choice.h 的 S2A_VK_CHOICE_* 同值，
 * 经 NativeBridge.configureVulkanDirect 交给 s2a_android_vk_select；只在冷启动设一次，局内冻结。
 * 冷启动 intent 的 s2arm.experimental_vulkan_direct：true = 手动直连，false = 通用，"auto" = AUTO
 * （只按包内 direct-vulkan.txt 判：有就直连、没有走通用，打一行原因）。没给就用 DEFAULT；intent 只给维护方排查用。
 */
final class VulkanDirectChoice {
    static final int GENERIC = 0;
    static final int DIRECT = 1;
    static final int AUTO = 2;
    /** 缺省 AUTO（#3283）：包里有 direct-vulkan.txt 就直连，没有（NVN / GL 款）走通用；不看上局、不回通用，不给玩家选项。 */
    static final int DEFAULT = AUTO;

    private VulkanDirectChoice() {}

    /** intent extra 的值 → 选择。类型或取值不对直接拒绝，不按通用兜底。 */
    static int parse(Object value) {
        if (value instanceof Boolean) return (Boolean)value ? DIRECT : GENERIC;
        if ("auto".equals(value)) return AUTO;
        throw new IllegalArgumentException("Vulkan direct choice must be true, false or \"auto\"");
    }

    static String name(int choice) {
        switch (choice) {
            case GENERIC: return "generic";
            case DIRECT: return "direct";
            case AUTO: return "auto";
            default: throw new IllegalArgumentException("unknown Vulkan direct choice " + choice);
        }
    }
}
