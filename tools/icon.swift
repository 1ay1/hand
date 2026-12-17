// tools/icon.swift OUT.png [SIZE] -- hand's app icon: mayag's hand_mark
// (include/mayag/widget/marks.hpp, a hand, palm out, a cursor in the palm)
// on a tile, at SIZE px (1024), in the margins macOS icons sit in. The
// .icns, .ico and the Linux PNG are cut from it (tools/release_icons.sh).
import AppKit

let args = CommandLine.arguments
let out = args.count > 1 ? args[1] : "hand.png"
let S = CGFloat(args.count > 2 ? Double(args[2])! : 1024)
let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(S), pixelsHigh: Int(S), bitsPerSample: 8, samplesPerPixel: 4,
                           hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
NSGraphicsContext.saveGraphicsState()
let ctx = NSGraphicsContext(bitmapImageRep: rep)!
NSGraphicsContext.current = ctx
let g = ctx.cgContext
// the mark's own 52-unit square, top-left origin as mayag lays it out
let tile = S * 824.0 / 1024.0, o = (S - tile) / 2, k = tile / 52.0
func R(_ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ h: CGFloat) -> NSRect {
    NSRect(x: o + x * k, y: S - o - (y + h) * k, width: w * k, height: h * k)
}
let teal = NSColor(srgbRed: 0.18, green: 0.80, blue: 0.72, alpha: 1)
let blue = NSColor(srgbRed: 0.27, green: 0.47, blue: 0.96, alpha: 1)
let c2 = teal.blended(withFraction: 0.55, of: blue)!
let skin = NSColor.white.blended(withFraction: 0.04, of: teal)!
// the tile, its shadow, its gradient and the sheen over its top half
let tileR = R(0, 0, 52, 52), rad = 11.5 * k
g.saveGState()
g.setShadow(offset: CGSize(width: 0, height: -S * 0.012), blur: S * 0.03, color: NSColor(white: 0, alpha: 0.35).cgColor)
NSColor.black.setFill()
NSBezierPath(roundedRect: tileR, xRadius: rad, yRadius: rad).fill()
g.restoreGState()
let tp = NSBezierPath(roundedRect: tileR, xRadius: rad, yRadius: rad)
NSGradient(starting: teal.blended(withFraction: 0.08, of: .white)!, ending: c2)!.draw(in: tp, angle: -45)
g.saveGState()
tp.addClip()
NSGradient(starting: NSColor(white: 1, alpha: 0.0), ending: NSColor(white: 1, alpha: 0.18))!.draw(in: R(0, 0, 52, 26), angle: 90)
g.restoreGState()
// the hand
skin.setFill()
func cap(_ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ h: CGFloat) {
    NSBezierPath(roundedRect: R(x, y, w, h), xRadius: w * k / 2, yRadius: w * k / 2).fill()
}
cap(15.5, 10.0, 7.0, 22.0)   // index
cap(23.5, 7.5, 7.0, 24.0)    // middle
cap(31.5, 9.5, 7.0, 22.0)    // ring
cap(39.0, 14.5, 6.0, 17.0)   // little
NSBezierPath(roundedRect: R(15, 23, 30, 20), xRadius: 8.5 * k, yRadius: 8.5 * k).fill()   // palm
let thumb = NSBezierPath()   // a stroke angled out from the palm
thumb.move(to: NSPoint(x: o + 18 * k, y: S - o - 34 * k))
thumb.line(to: NSPoint(x: o + 8.5 * k, y: S - o - 22.5 * k))
thumb.lineWidth = 7.5 * k
thumb.lineCapStyle = .round
skin.setStroke()
thumb.stroke()
teal.blended(withFraction: 0.25, of: blue)!.setFill()
NSBezierPath(roundedRect: R(27.5, 29, 5, 9), xRadius: k, yRadius: k).fill()   // the cursor
NSGraphicsContext.restoreGraphicsState()
try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: out))
