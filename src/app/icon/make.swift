// Puts the artwork on a macOS icon background.
//
//   swift src/app/icon/make.swift [dark|light]
//
// Reads art.png beside this file (the artwork, on a transparent background)
// and writes icon.png there, which is what the app is built with. The
// background is dark unless "light" is asked for.
//
// The background follows Apple's grid for a Mac app icon: a 1024 canvas with
// an 824 rounded square in the middle, its corners curved the way the
// system's are, and a soft shadow underneath.

import AppKit

let folder = URL (fileURLWithPath: #filePath).deletingLastPathComponent()
let variant = CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : "dark"

func colour (_ hex: UInt32, _ alpha: CGFloat = 1) -> CGColor
{
    CGColor (srgbRed: CGFloat ((hex >> 16) & 0xff) / 255, green: CGFloat ((hex >> 8) & 0xff) / 255, blue: CGFloat (hex & 0xff) / 255, alpha: alpha)
}

let backgrounds: [String: (top: UInt32, bottom: UInt32)] = [
    "dark": (0x3d4060, 0x14151f),
    "light": (0xffffff, 0xdcdfea),
]

let canvas: CGFloat = 1024
let plate = CGRect (x: 100, y: 100, width: 824, height: 824)
let cornerRadius: CGFloat = 185.4
let artSize: CGFloat = 660  // the longer side of the artwork, once on the plate

//==============================================================================
/** A rounded rectangle whose corners ease in gradually, like the system's,
    not the plain quarter circles a rounded rectangle normally gets. */
func roundedSquare (_ rect: CGRect, radius r: CGFloat) -> CGPath
{
    // One corner, as distances from the corner point: back along the edge
    // coming in, then forward along the edge going out.
    let corner: [(CGFloat, CGFloat)] = [
        (1.52866483, 0),
        (1.08849323, 0), (0.86840689, 0), (0.63149399, 0.07491100),
        (0.37282392, 0.16905899), (0.16905899, 0.37282392), (0.07491100, 0.63149399),
        (0, 0.86840689), (0, 1.08849323), (0, 1.52866483),
    ]

    let corners: [(point: CGPoint, back: CGVector, forward: CGVector)] = [
        (CGPoint (x: rect.maxX, y: rect.minY), CGVector (dx: -1, dy: 0), CGVector (dx: 0, dy: 1)),
        (CGPoint (x: rect.maxX, y: rect.maxY), CGVector (dx: 0, dy: -1), CGVector (dx: -1, dy: 0)),
        (CGPoint (x: rect.minX, y: rect.maxY), CGVector (dx: 1, dy: 0), CGVector (dx: 0, dy: -1)),
        (CGPoint (x: rect.minX, y: rect.minY), CGVector (dx: 0, dy: 1), CGVector (dx: 1, dy: 0)),
    ]

    let path = CGMutablePath()

    for (index, each) in corners.enumerated()
    {
        let at = corner.map { CGPoint (x: each.point.x + r * ($0.0 * each.back.dx + $0.1 * each.forward.dx),
                                       y: each.point.y + r * ($0.0 * each.back.dy + $0.1 * each.forward.dy)) }

        if index == 0 { path.move (to: at[0]) } else { path.addLine (to: at[0]) }

        path.addCurve (to: at[3], control1: at[1], control2: at[2])
        path.addCurve (to: at[6], control1: at[4], control2: at[5])
        path.addCurve (to: at[9], control1: at[7], control2: at[8])
    }

    path.closeSubpath()
    return path
}

/** The part of an image that isn't transparent. */
func visiblePart (of image: CGImage) -> CGRect
{
    let width = image.width, height = image.height
    var pixels = [UInt8] (repeating: 0, count: width * height * 4)

    let context = CGContext (data: &pixels, width: width, height: height, bitsPerComponent: 8, bytesPerRow: width * 4,
                             space: CGColorSpace (name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
    context.draw (image, in: CGRect (x: 0, y: 0, width: width, height: height))

    var minX = width, minY = height, maxX = 0, maxY = 0

    for y in 0..<height
    {
        for x in 0..<width where pixels[(y * width + x) * 4 + 3] > 8
        {
            minX = min (minX, x); maxX = max (maxX, x)
            minY = min (minY, y); maxY = max (maxY, y)
        }
    }

    // Rows in the buffer run from the top; CGImage cropping does too.
    return CGRect (x: minX, y: minY, width: maxX - minX + 1, height: maxY - minY + 1)
}

//==============================================================================
guard let source = NSImage (contentsOf: folder.appendingPathComponent ("art.png")),
      let whole = source.cgImage (forProposedRect: nil, context: nil, hints: nil),
      let background = backgrounds[variant]
else
{
    FileHandle.standardError.write ("make.swift: art.png is missing beside this file, or the background named isn't one of: dark, light\n".data (using: .utf8)!)
    exit (1)
}

let art = whole.cropping (to: visiblePart (of: whole))!

let context = CGContext (data: nil, width: Int (canvas), height: Int (canvas), bitsPerComponent: 8, bytesPerRow: 0,
                         space: CGColorSpace (name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
context.interpolationQuality = .high

let shape = roundedSquare (plate, radius: cornerRadius)

// The plate's shadow. This canvas counts upwards, so down is negative.
context.saveGState()
context.setShadow (offset: CGSize (width: 0, height: -12), blur: 28, color: colour (0x000000, 0.4))
context.addPath (shape)
context.setFillColor (colour (background.bottom))
context.fillPath()
context.restoreGState()

// The plate.
context.saveGState()
context.addPath (shape)
context.clip()
context.drawLinearGradient (CGGradient (colorsSpace: nil, colors: [colour (background.top), colour (background.bottom)] as CFArray, locations: [0, 1])!,
                            start: CGPoint (x: 0, y: plate.maxY), end: CGPoint (x: 0, y: plate.minY), options: [])

// A little light behind the artwork, so it doesn't sit flat.
if variant == "dark"
{
    let glow = CGGradient (colorsSpace: nil, colors: [colour (0x8f7dff, 0.30), colour (0x8f7dff, 0)] as CFArray, locations: [0, 1])!
    context.drawRadialGradient (glow, startCenter: CGPoint (x: canvas / 2, y: canvas / 2 + 30), startRadius: 0,
                                endCenter: CGPoint (x: canvas / 2, y: canvas / 2 + 30), endRadius: 430, options: [])
}

context.restoreGState()

// The artwork, sitting on the plate with its own soft shadow.
let scale = artSize / CGFloat (max (art.width, art.height))
let artWidth = CGFloat (art.width) * scale, artHeight = CGFloat (art.height) * scale

context.saveGState()
context.setShadow (offset: CGSize (width: 0, height: -14), blur: 30, color: colour (0x000000, variant == "dark" ? 0.45 : 0.22))
context.draw (art, in: CGRect (x: (canvas - artWidth) / 2, y: (canvas - artHeight) / 2, width: artWidth, height: artHeight))
context.restoreGState()

let output = folder.appendingPathComponent ("icon.png")
let png = NSBitmapImageRep (cgImage: context.makeImage()!).representation (using: .png, properties: [:])!
try! png.write (to: output)
print ("wrote \(output.path)")
