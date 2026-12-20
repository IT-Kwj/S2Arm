import CoreGraphics

/// 按键编辑器的吸附对齐线（#3323，三平台统一规格）。纯逻辑，测试直接驱动。
///
/// 拖动一个控件时，拿它的中心点，在竖、横两个方向分别和参考位置比：编辑区的竖中线 / 横中线，以及其他每个控件中心的同轴坐标。
/// 某一方向离最近参考位 ≤ `snap` 界面单位，这一方向就吸到那条参考位上，并画一条贯穿编辑区的线；吸住后要离开 > `release`
/// 界面单位才松开（滞回，防边界抖动）。两个方向各判各的，可同时吸、同时出两条线。
///
/// iOS 的触控布局是「1/4 面键」的整步网格（`PadGeo.step = faceR/2`，真机约 13.5 pt），比吸附阈值粗。规格要「布局数据格式不变」，
/// 所以这里不放开整步：吸附是把该方向对齐到**最接近参考位的那一整步**（引擎接受才采纳，越界/重叠就不吸这一方向）。线画在参考位上。
extension TouchLayoutEditing {
    /// 一次拖动要画的对齐线。坐标在编辑区（`screen`）坐标系，nil = 这个方向没吸、不画。
    struct SnapGuides: Equatable {
        var lineX: CGFloat?
        var lineY: CGFloat?
        var isEmpty: Bool { lineX == nil && lineY == nil }
    }

    /// 吸附的参考位：编辑区竖/横中线，加其他每个已绘制控件中心的同轴坐标（拖动的控件自己、和它一起动的键除外）。
    func snapReferences(for c: Control) -> (x: [CGFloat], y: [CGFloat]) {
        let m = mover(c)
        var xs: [CGFloat] = [screen.size.width / 2]
        var ys: [CGFloat] = [screen.size.height / 2]
        let g = geo
        for other in g.drawnControls where mover(other) != m {
            let a = g.anchor(other)
            xs.append(a.x)
            ys.append(a.y)
        }
        return (xs, ys)
    }

    /// 拖动 `c` 到候选整步 `o`（`dragged(from:by:)` 已按整步算好）时的吸附。
    /// - holdX / holdY：上一帧已吸住的参考坐标，nil = 那个方向没吸（调用方存着、下一帧传回，实现滞回）。
    /// - snap / release：阈值，已按当前编辑区尺寸换算到 `screen` 坐标系（显示 8 / 12 pt → 8/k、12/k）。
    /// 返回吸附后的 offset、要画的线、新的 holdX / holdY，以及这一帧哪个方向是「刚吸上」（给一次轻震动）。
    func snapping(_ c: Control, to o: Offset, holdX: CGFloat?, holdY: CGFloat?, snap: CGFloat, release: CGFloat)
        -> (offset: Offset, guides: SnapGuides, holdX: CGFloat?, holdY: CGFloat?, snappedX: Bool, snappedY: Bool) {
        let m = mover(c)
        // 手指当前要去的中心（按未吸的候选 o 算），滞回用它判进入 / 离开。
        var cand = layout
        cand[kind, m] = o
        let center = geometry(cand).anchor(m)
        let refs = snapReferences(for: c)
        // 内建位（zero offset），把参考位的屏幕坐标换成整步。
        var zero = layout
        zero[kind, m] = .zero
        let base = geometry(zero).anchor(m)
        let step = geo.step

        let (hx, snX) = Self.snapAxis(cur: center.x, refs: refs.x, held: holdX, snap: snap, release: release)
        let (hy, snY) = Self.snapAxis(cur: center.y, refs: refs.y, held: holdY, snap: snap, release: release)

        var out = o
        if let hx { out.dx = Self.nearestStep(target: hx, base: base.x, step: step) }
        if let hy { out.dy = Self.nearestStep(target: hy, base: base.y, step: step) }

        // 吸附后的整步引擎不接受（越界 / 盖住别人）就整体放弃吸附，位置退回原候选、线清掉。
        guard out == o || trying(m, out) != nil else {
            return (o, SnapGuides(), nil, nil, false, false)
        }
        return (out, SnapGuides(lineX: hx, lineY: hy), hx, hy, snX, snY)
    }

    /// 一个方向的滞回（纯算术，测试直接驱动）：已吸（held≠nil）就看离开没有——离开 > release 才松（返回 nil）；没吸就看进没进
    /// 最近参考位的吸附圈——≤ snap 才吸（返回那条参考位，snappedNow=true，给一次震动）。
    static func snapAxis(cur: CGFloat, refs: [CGFloat], held: CGFloat?, snap: CGFloat, release: CGFloat) -> (hold: CGFloat?, snappedNow: Bool) {
        if let held {
            return abs(cur - held) > release ? (nil, false) : (held, false)
        }
        guard let near = refs.min(by: { abs($0 - cur) < abs($1 - cur) }), abs(near - cur) <= snap else { return (nil, false) }
        return (near, true)
    }

    /// 把一个方向对齐到最接近参考位 `target` 的整步（内建位 `base` + n×`step`），夹在引擎允许的步数内（纯算术）。
    static func nearestStep(target: CGFloat, base: CGFloat, step: CGFloat) -> Int {
        let n = Int(((target - base) / step).rounded())
        return min(TouchLayout.maxStep, max(-TouchLayout.maxStep, n))
    }
}
