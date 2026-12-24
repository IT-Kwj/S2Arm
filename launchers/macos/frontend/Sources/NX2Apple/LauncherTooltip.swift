// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import NXLauncher
import AppKit
import SwiftUI
import ObjectiveC

enum LauncherTooltipPlacement { case automatic, above, below }

extension View {
    /// App-owned timing and appearance, without a second system help bubble.
    /// `shown`：鼠标之外的时候也显示（手柄焦点停在上面、点了一下）；`note`：整段是说明句（ⓘ），不是「名称 + 说明」
    func launcherTooltip(_ text: String, placement: LauncherTooltipPlacement = .automatic, shown: Bool = false, note: Bool = false) -> some View {
        background(LauncherTooltipTracking(text: text, placement: placement, shown: shown, note: note)).accessibilityHint(Text(text))
    }
}

/// 标题旁的 ⓘ（和标题的间距一律 Space.info，图标和小标题的字一样高）：补充说明平时收起来，鼠标指到、手柄焦点停上去或点一下才显示
struct LauncherInfoTip: View {
    let text: String
    let id: String
    @Environment(\.padControls) private var padControls
    @State private var hovered = false
    @State private var focused = false
    @State private var clicked = false

    var body: some View {
        Button { clicked.toggle() } label: {
            Image(systemName: "info.circle").font(.system(size: LauncherTheme.IconSize.small, weight: .semibold))
                .foregroundStyle(hovered || focused ? LauncherTheme.Colors.text : LauncherTheme.Colors.secondary)
                .frame(width: 24, height: 24).contentShape(Rectangle())
        }
        .controllerButtonStyle(.plain).controllerRingRadius(.infinity)
        .onHover { hovered = $0; if !$0 { clicked = false } }
        .launcherTooltip(text, shown: focused || clicked, note: true)
        .background { if let navigation = padControls as? LauncherPadNavigation { FocusWatch(navigation: navigation, id: id, focused: $focused) } }
        .accessibilityLabel(text).controllerID(id)
    }

    private struct FocusWatch: View {
        @ObservedObject var navigation: LauncherPadNavigation
        let id: String
        @Binding var focused: Bool
        var body: some View {
            let on = navigation.visible && navigation.focusedID == id
            Color.clear.onAppear { focused = on }.onChange(of: on) { focused = $0 }
        }
    }
}

private struct LauncherTooltipTracking: NSViewRepresentable {
    let text: String
    let placement: LauncherTooltipPlacement
    let shown: Bool
    let note: Bool
    func makeNSView(context: Context) -> LauncherTooltipAnchor { LauncherTooltipAnchor() }
    func updateNSView(_ view: LauncherTooltipAnchor, context: Context) {
        view.text = text; view.placement = placement; view.note = note
        view.presenter?.refresh(for: view)
        guard view.shown != shown else { return }
        view.shown = shown
        DispatchQueue.main.async { [weak view, shown] in   // 等这一轮排版完再按它的位置画
            guard let view, view.shown == shown else { return }
            if shown { view.presenter?.show(for: view) } else { view.presenter?.dismiss(for: view) }
        }
    }
    static func dismantleNSView(_ view: LauncherTooltipAnchor, coordinator: ()) { view.presenter?.dismiss(for: view) }
}

/// A noninteractive background tracks the same bounds as the original SwiftUI button.
final class LauncherTooltipAnchor: NSView {
    var text = ""
    var placement = LauncherTooltipPlacement.automatic
    var shown = false
    var note = false
    weak var presenter: LauncherTooltipPresenter?
    private var tracking: NSTrackingArea?
    override init(frame: NSRect) {
        super.init(frame: frame)
        identifier = NSUserInterfaceItemIdentifier("launcher.tooltip.anchor")
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    override func isAccessibilityElement() -> Bool { false }
    override func hitTest(_ point: NSPoint) -> NSView? { nil }
    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        if let tracking { removeTrackingArea(tracking) }
        let area = NSTrackingArea(rect: .zero, options: [.activeInKeyWindow, .mouseEnteredAndExited, .inVisibleRect], owner: self)
        addTrackingArea(area); tracking = area
    }
    override func viewWillMove(toWindow newWindow: NSWindow?) {
        presenter?.dismiss(for: self)
        super.viewWillMove(toWindow: newWindow)
    }
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        presenter = window.map(LauncherTooltipPresenter.forWindow)
    }
    override func mouseEntered(with event: NSEvent) { presenter?.show(for: self) }
    override func mouseExited(with event: NSEvent) { presenter?.dismiss(for: self) }
}

/// Each window owns one presenter: a late exit from the old icon cannot dismiss the new tip.
final class LauncherTooltipPresenter {
    private static var associationKey: UInt8 = 0
    static func forWindow(_ window: NSWindow) -> LauncherTooltipPresenter {
        if let presenter = objc_getAssociatedObject(window, &associationKey) as? LauncherTooltipPresenter { return presenter }
        let presenter = LauncherTooltipPresenter()
        objc_setAssociatedObject(window, &associationKey, presenter, .OBJC_ASSOCIATION_RETAIN_NONATOMIC)
        return presenter
    }
    private weak var source: LauncherTooltipAnchor?
    private var panel: NSPanel?
    private var observers: [NSObjectProtocol] = []
    private var clickMonitor: Any?

    func show(for anchor: LauncherTooltipAnchor) {
        dismiss()
        guard let window = anchor.window, LauncherWindowPresenter.current.isShown(window), !anchor.isHiddenOrHasHiddenAncestor,
              !anchor.visibleRect.isEmpty, !anchor.text.isEmpty else { return }
        source = anchor
        func observe(_ name: Notification.Name, object: AnyObject) {
            observers.append(NotificationCenter.default.addObserver(forName: name, object: object, queue: .main) { [weak self] _ in self?.dismiss() })
        }
        for name in [NSWindow.willCloseNotification, NSWindow.didResignKeyNotification,
                     NSWindow.didMoveNotification, NSWindow.didResizeNotification] { observe(name, object: window) }
        observe(NSApplication.didResignActiveNotification, object: NSApplication.shared)
        if let clip = anchor.enclosingScrollView?.contentView {
            clip.postsBoundsChangedNotifications = true
            observe(NSView.boundsDidChangeNotification, object: clip)
        }
        clickMonitor = NSEvent.addLocalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown, .otherMouseDown, .scrollWheel, .keyDown]) { [weak self] event in
            self?.dismiss(); return event
        }
        present(anchor, in: window)
    }

    func refresh(for anchor: LauncherTooltipAnchor) {
        guard source === anchor else { return }
        guard let window = anchor.window, !anchor.isHiddenOrHasHiddenAncestor, !anchor.text.isEmpty else { dismiss(); return }
        present(anchor, in: window)
    }

    func dismiss(for anchor: LauncherTooltipAnchor? = nil) {
        if let anchor, source !== anchor { return }
        for observer in observers { NotificationCenter.default.removeObserver(observer) }
        observers.removeAll()
        if let clickMonitor { NSEvent.removeMonitor(clickMonitor) }; clickMonitor = nil
        if let panel { if let parent = panel.parent { LauncherWindowPresenter.current.detach(panel, parent) }; LauncherWindowPresenter.current.orderOut(panel) }
        source = nil
    }

    private func present(_ anchor: LauncherTooltipAnchor, in owner: NSWindow) {
        let anchorFrame = owner.convertToScreen(anchor.convert(anchor.bounds, to: nil))
        let screen = owner.screen?.visibleFrame ?? owner.frame
        let available = owner.frame.intersection(screen).insetBy(dx: 8, dy: 8)
        guard available.width > 32, available.height > 32 else { dismiss(); return }
        let bubble = LauncherTooltipBubble(text: anchor.text, maxWidth: min(320, available.width), note: anchor.note)
        let layout = LauncherTooltipLayout(anchor: anchorFrame, size: bubble.frame.size, available: available, preferred: anchor.placement)
        bubble.above = layout.above; bubble.arrowX = layout.arrowX
        let tip: NSPanel
        if let panel { tip = panel }
        else {
            tip = NSPanel(contentRect: .zero, styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: false)
            tip.identifier = NSUserInterfaceItemIdentifier("launcher.tooltip")
            tip.isReleasedWhenClosed = false; tip.backgroundColor = .clear; tip.isOpaque = false
            tip.hasShadow = true; tip.ignoresMouseEvents = true; tip.hidesOnDeactivate = true
            tip.animationBehavior = .none; tip.collectionBehavior = [.transient, .ignoresCycle, .fullScreenAuxiliary]
            panel = tip
        }
        tip.contentView = bubble
        tip.setFrame(layout.frame, display: true)
        if tip.parent !== owner { LauncherWindowPresenter.current.attach(tip, owner) }
        LauncherWindowPresenter.current.orderFront(tip); tip.invalidateShadow()
    }

    deinit {
        for observer in observers { NotificationCenter.default.removeObserver(observer) }
        if let clickMonitor { NSEvent.removeMonitor(clickMonitor) }
        panel?.orderOut(nil)
    }
}

struct LauncherTooltipLayout {
    let frame: CGRect
    let above: Bool
    let arrowX: CGFloat
    init(anchor: CGRect, size: CGSize, available: CGRect, preferred: LauncherTooltipPlacement) {
        let prefersAbove = preferred == .above || (preferred == .automatic && anchor.midY < available.midY)
        let aboveY = anchor.maxY + 6, belowY = anchor.minY - size.height - 6
        let aboveFits = aboveY + size.height <= available.maxY, belowFits = belowY >= available.minY
        above = prefersAbove ? (aboveFits || !belowFits) : (!belowFits && aboveFits)
        let x = max(available.minX, min(anchor.midX - size.width / 2, available.maxX - size.width))
        let y = max(available.minY, min(above ? aboveY : belowY, available.maxY - size.height))
        frame = CGRect(origin: CGPoint(x: x, y: y), size: size)
        let arrowInset = min(size.width / 2, LauncherTheme.Radius.control + 10)
        arrowX = max(arrowInset, min(anchor.midX - x, size.width - arrowInset))
    }
}

/// One silhouette joins the capsule and its softly curved pointer. Same soft glow of the current game as the dialogs, with a thin rim.
final class LauncherTooltipBubble: NSView {
    var above = true { didSet { needsDisplay = true; layoutLabel() } }
    var arrowX: CGFloat = 0 { didSet { needsDisplay = true } }
    private let label: NSTextField
    init(text: String, maxWidth: CGFloat, note: Bool = false) {
        // 名称：第一行加重，换行后面的是说明，小一号、淡一些。说明句（ⓘ）：全部同一个样子，一句一段。只有一行才居中，折行就靠左
        let parts = note ? [text] : text.split(separator: "\n", maxSplits: 1).map(String.init)
        func style(_ size: CGFloat, _ weight: NSFont.Weight, _ color: Color, _ alignment: NSTextAlignment) -> [NSAttributedString.Key: Any] {
            let lines = NSMutableParagraphStyle(); lines.lineSpacing = 3; lines.paragraphSpacing = 4; lines.alignment = alignment
            return [.font: NSFont.systemFont(ofSize: size, weight: weight), .foregroundColor: NSColor(color), .paragraphStyle: lines]
        }
        func styled(_ alignment: NSTextAlignment) -> NSAttributedString {
            let whole = NSMutableAttributedString(string: parts.first ?? "", attributes: note ? style(12, .regular, LauncherTheme.Colors.text, alignment)
                                                  : style(13, parts.count > 1 ? .semibold : .medium, LauncherTheme.Colors.text, alignment))
            if parts.count > 1 { whole.append(NSAttributedString(string: "\n" + parts[1], attributes: style(12, .regular, LauncherTheme.Colors.secondary, alignment))) }
            return whole
        }
        let label = NSTextField(labelWithString: "")
        self.label = label
        label.textColor = .white; label.attributedStringValue = styled(.left)
        label.maximumNumberOfLines = 6
        label.lineBreakMode = .byWordWrapping
        // 直接问文字格子要多大：它自己带边距，按字形量会差一两点，短短两个字也折成两行
        func measure(_ width: CGFloat) -> CGSize { label.cell?.cellSize(forBounds: CGRect(x: 0, y: 0, width: width, height: 140)) ?? .zero }
        var room = maxWidth - 24
        var measured = measure(room)
        let single = measured.height < 24
        if single {
            label.attributedStringValue = styled(.center)
            measured = measure(room); measured.width += 4   // 居中的格子要多留一点，不然最后一个字会折到下一行去
        } else if !text.contains("\n") {   // 一句话折成几行：收窄到行数快要变多为止，各行差不多长，最后一行不剩一个字
            while room > 120, measure(room - 8).height <= measured.height { room -= 8 }
            measured = CGSize(width: room, height: measured.height)
        }
        let size = CGSize(width: min(maxWidth, max(56, ceil(measured.width) + 24)), height: max(30, ceil(measured.height) + (single ? 16 : 20)) + 7)
        super.init(frame: CGRect(origin: .zero, size: size))
        addSubview(label); layoutLabel()
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    override var isOpaque: Bool { false }
    override func hitTest(_ point: NSPoint) -> NSView? { nil }
    private func layoutLabel() {
        let body = bounds.height - 7, text = min(body, label.sizeThatFits(CGSize(width: bounds.width - 24, height: .greatestFiniteMagnitude)).height)
        label.frame = CGRect(x: 12, y: (above ? 7 : 0) + (body - text) / 2, width: bounds.width - 24, height: text)
    }
    override func draw(_ dirtyRect: NSRect) {
        let body = CGRect(x: 0, y: above ? 7 : 0, width: bounds.width, height: bounds.height - 7).insetBy(dx: 0.5, dy: 0.5)
        let shape = CGMutablePath()
        shape.addRoundedRect(in: body, cornerWidth: LauncherTheme.Radius.control, cornerHeight: LauncherTheme.Radius.control)
        func point(_ x: CGFloat, _ y: CGFloat) -> CGPoint { CGPoint(x: arrowX + x, y: above ? y : bounds.height - y) }
        let pointer = CGMutablePath()
        pointer.move(to: point(-10, 9))
        pointer.addCurve(to: point(-2, 1.5), control1: point(-6, 9), control2: point(-4, 3))
        pointer.addCurve(to: point(2, 1.5), control1: point(-0.7, 0.2), control2: point(0.7, 0.2))
        pointer.addCurve(to: point(10, 9), control1: point(4, 3), control2: point(6, 9))
        pointer.closeSubpath()
        guard let canvas = NSGraphicsContext.current?.cgContext else { return }
        let outline = shape.union(pointer)
        canvas.saveGState()
        canvas.addPath(outline); canvas.clip()
        NSColor(LauncherPalette.raised).setFill(); bounds.fill()
        if let glow = LauncherGlow.current.flatMap(LauncherGlow.image) {   // 按宽铺满、上下居中裁掉，和弹窗的柔光同一张
            let height = max(bounds.height, bounds.width * glow.size.height / max(glow.size.width, 1))
            glow.draw(in: CGRect(x: 0, y: bounds.midY - height / 2, width: bounds.width, height: height))
            NSColor(LauncherPalette.background).withAlphaComponent(0.35).setFill(); bounds.fill(using: .sourceOver)
        }
        canvas.restoreGState()
        canvas.setStrokeColor(NSColor(LauncherTheme.Colors.border).cgColor); canvas.setLineWidth(1)
        canvas.addPath(outline); canvas.strokePath()
    }
}
