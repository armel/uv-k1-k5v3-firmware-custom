// Bad Apple frame extractor (macOS, AVFoundation: no ffmpeg needed).
//   swiftc -O extract_frames.swift -o /tmp/extract_frames
//   /tmp/extract_frames vid.mp4 /tmp/ba86x64.gray 86 64
// Writes every frame as W x H 8-bit grey, box-filtered, then encode.py takes it.
import AVFoundation
import Foundation

let a = CommandLine.arguments
let url = URL(fileURLWithPath: a[1])
let W = Int(a[3])!, H = Int(a[4])!
let asset = AVURLAsset(url: url)
let track = asset.tracks(withMediaType: .video)[0]
let sz = track.naturalSize
FileHandle.standardError.write("src \(sz.width)x\(sz.height) fps \(track.nominalFrameRate) dur \(CMTimeGetSeconds(asset.duration))\n".data(using: .utf8)!)
let reader = try! AVAssetReader(asset: asset)
let out = AVAssetReaderTrackOutput(track: track, outputSettings: [
    kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA])
reader.add(out)
reader.startReading()
FileManager.default.createFile(atPath: a[2], contents: nil)
let fh = FileHandle(forWritingAtPath: a[2])!
var n = 0
while let sb = out.copyNextSampleBuffer() {
    guard let pb = CMSampleBufferGetImageBuffer(sb) else { continue }
    CVPixelBufferLockBaseAddress(pb, .readOnly)
    let sw = CVPixelBufferGetWidth(pb), sh = CVPixelBufferGetHeight(pb)
    let bpr = CVPixelBufferGetBytesPerRow(pb)
    let base = CVPixelBufferGetBaseAddress(pb)!.assumingMemoryBound(to: UInt8.self)
    var frame = [UInt8](repeating: 0, count: W * H)
    for y in 0..<H {
        let y0 = y * sh / H, y1 = max(y0 + 1, (y + 1) * sh / H)
        for x in 0..<W {
            let x0 = x * sw / W, x1 = max(x0 + 1, (x + 1) * sw / W)
            var s = 0, c = 0
            var yy = y0
            while yy < y1 {
                let row = base + yy * bpr
                var xx = x0
                while xx < x1 { let p = row + xx * 4; s += Int(p[0]) + Int(p[1]) * 2 + Int(p[2]); c += 4; xx += 1 }
                yy += 1
            }
            frame[y * W + x] = UInt8(s / c)
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, .readOnly)
    fh.write(Data(frame))
    n += 1
}
fh.closeFile()
FileHandle.standardError.write("frames \(n)\n".data(using: .utf8)!)
