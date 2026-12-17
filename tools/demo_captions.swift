// tools/demo_captions.swift -- the demo film's captions as PNGs (CoreText):
// one translucent pill per line of the captions file ("start end text").
//
//   swift tools/demo_captions.swift captions.txt outdir [scale]
//
// Writes outdir/cap_N.png, N from 0, in the file's order.

import AppKit
import Foundation

let args = CommandLine.arguments
guard args.count >= 3 else { print("usage: demo_captions captions.txt outdir [scale]"); exit(2) }
let scale = args.count > 3 ? CGFloat(Double(args[3]) ?? 2) : 2
let lines = (try? String(contentsOfFile: args[1], encoding: .utf8))?.split(separator: "\n") ?? []
try? FileManager.default.createDirectory(atPath: args[2], withIntermediateDirectories: true)

for (i, line) in lines.enumerated() {
    let parts = line.split(separator: " ", maxSplits: 2)
    guard parts.count == 3 else { continue }
    let text = String(parts[2])
    let font = NSFont.systemFont(ofSize: 17 * scale, weight: .medium)
    let attrs: [NSAttributedString.Key: Any] = [.font: font, .foregroundColor: NSColor(white: 1, alpha: 0.96), .kern: 0.2 * scale]
    let s = NSAttributedString(string: text, attributes: attrs)
    let ts = s.size()
    let padX = 22 * scale, padY = 11 * scale
    let w = Int(ceil(ts.width + 2 * padX)), h = Int(ceil(ts.height + 2 * padY))
    guard let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: w, pixelsHigh: h, bitsPerSample: 8, samplesPerPixel: 4,
                                     hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0) else { continue }
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
    let r = NSRect(x: 0, y: 0, width: w, height: h)
    let pill = NSBezierPath(roundedRect: r.insetBy(dx: 1, dy: 1), xRadius: CGFloat(h) / 2 - 1, yRadius: CGFloat(h) / 2 - 1)
    NSColor(calibratedRed: 0.07, green: 0.07, blue: 0.09, alpha: 0.72).setFill()
    pill.fill()
    NSColor(white: 1, alpha: 0.16).setStroke()
    pill.lineWidth = 1 * scale
    pill.stroke()
    s.draw(at: NSPoint(x: padX, y: padY - font.descender * 0.15))
    NSGraphicsContext.restoreGraphicsState()
    if let png = rep.representation(using: .png, properties: [:]) {
        try? png.write(to: URL(fileURLWithPath: "\(args[2])/cap_\(i).png"))
    }
}
