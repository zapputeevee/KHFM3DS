// title.swift OUTDIR: the title's lower screen, drawn for this port (nothing in it is taken from a picture of the game): F0.png .. F7.png, the emblem
// floating up and its glow growing, and ASK.png, F0 with its prompt.  Then: python3 pack.py ../../../host/n3ds/title_pics.h OUTDIR/ASK.png OUTDIR/F0.png .. OUTDIR/F7.png
// title.swift OUTDIR PICTURE.png: with that picture (its white left out) in place of the drawn heart and crown, for a title.bin on your own card (pack.py OUT.bin ..)
// title.swift OUTDIR crown: crown.rgba alone, 64 x 64, for the HOME Menu banner (banner.py); title.swift OUTDIR letters: letters.rgba, 256 x 128, for it too:
// the name in a plain typeface, not the game's logo
import AppKit
let out = CommandLine.arguments[1], W = 320, H = 240
func col(_ h: Int, _ al: CGFloat = 1) -> NSColor { NSColor(deviceRed: CGFloat(h >> 16) / 255, green: CGFloat(h >> 8 & 255) / 255, blue: CGFloat(h & 255) / 255, alpha: al) }
func sheet(_ w: Int, _ h: Int, _ f: () -> Void) -> NSBitmapImageRep { // y down
    let r = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: w, pixelsHigh: h, bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: w * 4, bitsPerPixel: 32)!
    NSGraphicsContext.saveGraphicsState(); NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: r)
    let t = NSAffineTransform(); t.translateX(by: 0, yBy: CGFloat(h)); t.scaleX(by: 1, yBy: -1); t.concat()
    f(); NSGraphicsContext.current!.flushGraphics(); NSGraphicsContext.restoreGraphicsState(); return r
}
func P(_ x: CGFloat, _ y: CGFloat) -> NSPoint { NSPoint(x: x, y: y) }
func heart(_ cx: CGFloat, _ cy: CGFloat, _ s: CGFloat) -> NSBezierPath { // s: half its width
    let p = NSBezierPath(); p.move(to: P(cx, cy + 1.08 * s))
    p.curve(to: P(cx - s, cy - 0.28 * s), controlPoint1: P(cx - 0.34 * s, cy + 0.66 * s), controlPoint2: P(cx - s, cy + 0.28 * s))
    p.curve(to: P(cx, cy - 0.42 * s), controlPoint1: P(cx - s, cy - 0.98 * s), controlPoint2: P(cx - 0.2 * s, cy - 1.02 * s))
    p.curve(to: P(cx + s, cy - 0.28 * s), controlPoint1: P(cx + 0.2 * s, cy - 1.02 * s), controlPoint2: P(cx + s, cy - 0.98 * s))
    p.curve(to: P(cx, cy + 1.08 * s), controlPoint1: P(cx + s, cy + 0.28 * s), controlPoint2: P(cx + 0.34 * s, cy + 0.66 * s))
    p.close(); return p
}
func crown(_ cx: CGFloat, _ base: CGFloat, _ w: CGFloat, _ h: CGFloat) { // five points with balls on a band
    let p = NSBezierPath(), l = cx - w / 2, n = 5; var tips: [NSPoint] = []
    p.move(to: P(l + w * 0.08, base))
    for i in 0..<n { let t = CGFloat(i) / CGFloat(n - 1), up = h * (0.66 + 0.3 * sin(.pi * t)), x = l + w * t
        tips.append(P(x, base - up)); p.line(to: P(x, base - up)); if i + 1 < n { p.line(to: P(l + w * (t + 0.125), base - h * 0.36)) } }
    p.line(to: P(l + w * 0.92, base)); p.close()
    p.lineJoinStyle = .round; p.lineWidth = w * 0.05; col(0x4A3000).setStroke(); p.stroke()
    NSGradient(colors: [col(0xFFF0A0), col(0xE8B020), col(0x9A6A08)])!.draw(in: p, angle: 90)
    let b = NSBezierPath(rect: NSRect(x: l + w * 0.1, y: base - h * 0.16, width: w * 0.8, height: h * 0.1)); col(0x7A5206, 0.8).setFill(); b.fill()
    for t in tips { let r = w * 0.055, o = NSBezierPath(ovalIn: NSRect(x: t.x - r, y: t.y - r, width: 2 * r, height: 2 * r)); col(0xFFE070).setFill(); o.fill(); o.lineWidth = w * 0.018; col(0x4A3000).setStroke(); o.stroke() }
}
func text(_ s: String, _ font: String, _ size: CGFloat, _ cx: CGFloat, _ y: CGFloat, _ c: NSColor, _ kern: CGFloat) {
    let f = NSFont(name: font, size: size) ?? NSFont.boldSystemFont(ofSize: size), a = NSAttributedString(string: s, attributes: [.font: f, .foregroundColor: c, .kern: kern]), w = a.size().width - kern
    NSGraphicsContext.saveGraphicsState(); let t = NSAffineTransform(); t.translateX(by: cx - w / 2, yBy: y + a.size().height); t.scaleX(by: 1, yBy: -1); t.concat(); a.draw(at: .zero); NSGraphicsContext.restoreGraphicsState()
}
let own = CommandLine.arguments.count > 2 && !["crown", "letters"].contains(CommandLine.arguments[2]) ? NSImage(contentsOfFile: CommandLine.arguments[2]) : nil
func line(_ s: String, _ size: CGFloat, _ y: CGFloat, _ kern: CGFloat, _ from: [Int], _ rim: Int) { // s as one shape, its middle at 128, its foot at y
    let f = CTFontCreateWithName("Optima-ExtraBlack" as CFString, size, nil), p = NSBezierPath(); var x: CGFloat = 0
    for u in s.utf16 { var c = u, g = CGGlyph(0), w = CGSize.zero; CTFontGetGlyphsForCharacters(f, &c, &g, 1); CTFontGetAdvancesForGlyphs(f, .horizontal, &g, &w, 1)
        if let q = CTFontCreatePathForGlyph(f, g, nil) { var t = CGAffineTransform(a: 1, b: 0, c: 0, d: -1, tx: x, ty: 0); if let z = q.copy(using: &t) { p.append(NSBezierPath(cgPath: z)) } }
        x += w.width + kern }
    let t = NSAffineTransform(); t.translateX(by: 128 - (x - kern) / 2, yBy: y); p.transform(using: t as AffineTransform)
    p.lineJoinStyle = .round; p.lineWidth = size * 0.2; col(0x020A1E).setStroke(); p.stroke(); p.lineWidth = size * 0.09; col(rim).setStroke(); p.stroke()
    NSGradient(colors: from.map { col($0) })!.draw(in: p, angle: 90)
}
if CommandLine.arguments.count > 2 && CommandLine.arguments[2] == "letters" {
    let r = sheet(256, 128) {
        line("KINGDOM", 43, 44, 2.5, [0xFFFFFF, 0xC4CEDF, 0x7E8CA8], 0x26334F)
        line("HEARTS", 43, 86, 3.5, [0xFFFFFF, 0xC4CEDF, 0x7E8CA8], 0x26334F)
        line("FINAL MIX 3D", 24, 116, 1.5, [0xFFF2B0, 0xE8B732, 0xA87310], 0x4A3000)
    }
    try! Data(bytes: r.bitmapData!, count: 256 * 128 * 4).write(to: URL(fileURLWithPath: out + "/letters.rgba")); try! r.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: out + "/letters.png")); exit(0)
}
if CommandLine.arguments.count > 2 && own == nil {
    let r = sheet(64, 64) { crown(32, 61, 54, 58) }
    try! Data(bytes: r.bitmapData!, count: 64 * 64 * 4).write(to: URL(fileURLWithPath: out + "/crown.rgba")); try! r.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: out + "/crown.png")); exit(0)
}
func frame(_ step: Int, _ ask: Bool) -> NSBitmapImageRep { sheet(W, H) {
    let k = CGFloat(step) / 7, up = 3 * k, cx: CGFloat = 160, cy = 96 - up
    NSGradient(colors: [col(0x02205C), col(0x000C2C), col(0x000310)], atLocations: [0, 0.55, 1], colorSpace: .deviceRGB)!.draw(fromCenter: P(cx, 104), radius: 0, toCenter: P(cx, 104), radius: 205, options: [.drawsAfterEndingLocation])
    for i in 0..<90 { // stars, always the same
        let m = (i &* 2654435761 ^ (i &* 40503) >> 3) & 0xFFFFFF, a = CGFloat((m >> 5) % 320), b = CGFloat((m >> 13) % 200), r = CGFloat(i % 3 + 1) * 0.32; if abs(a - cx) < 62 && b > 24 && b < 168 { continue }
        col(0xBFE4FF, 0.18 + 0.1 * CGFloat(i % 4)).setFill(); NSBezierPath(ovalIn: NSRect(x: a - r, y: b - r, width: 2 * r, height: 2 * r)).fill() }
    NSGradient(colors: [col(0x3FB8FF, 0.2 + 0.2 * k), col(0x3FB8FF, 0)])!.draw(fromCenter: P(cx, cy), radius: 0, toCenter: P(cx, cy), radius: 56, options: [])
    if let p = own {
        let t = NSAffineTransform(); NSGraphicsContext.saveGraphicsState(); t.translateX(by: 0, yBy: 2 * 84 - 2 * up); t.scaleX(by: 1, yBy: -1); t.concat()
        p.draw(in: NSRect(x: cx - 52.6, y: 84 - up - 65, width: 105.2, height: 130), from: .zero, operation: .sourceOver, fraction: 1); NSGraphicsContext.restoreGraphicsState()
    } else {
    let h = heart(cx, cy, 36); NSGradient(colors: [col(0x62C4FF), col(0x1668D8), col(0x04246E)])!.draw(in: h, angle: 90); h.lineWidth = 2.4; col(0xB8E4FF, 0.9).setStroke(); h.stroke()
    let i = heart(cx, cy, 27); i.lineWidth = 1.1; col(0x9AD6FF, 0.55).setStroke(); i.stroke()
    crown(cx, cy - 24, 34, 24)
    }
    text("KINGDOM HEARTS", "Optima-Bold", 17, cx, 152, col(0xD3DAE8), 3.2)
    text("FINAL MIX  3D", "Optima-Bold", 10, cx, 173, col(0xD8AE3E), 2.6)
    text("An unofficial fan port", "Optima-Regular", 8.5, cx, 190, col(0x7F93B4), 0.5)
    if ask { text("TOUCH SCREEN TO START", "Optima-Bold", 9.5, cx, 214, col(0x86C6D0), 1.6) }
} }
func save(_ r: NSBitmapImageRep, _ n: String) { try! r.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: out + "/" + n)) }
for s in 0..<8 { save(frame(s, false), "F\(s).png") }
save(frame(0, true), "ASK.png")
