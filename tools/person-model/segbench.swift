// OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
// GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Person cutout bench: Apple Vision person segmentation and RobustVideoMatting
// (Core ML), same inputs, same timing.
//
//   segbench still <cand> <in.png> <out.png>          matte for one still (model input size)
//   segbench bench <cand> <seqdir> <outdir> [n]       sequential: latency + every mask
//   segbench live  <cand> <seqdir> <outdir> <delay>   30 fps playback, async worker
//
// cand: vision-fast | vision-balanced | vision-accurate (optionally @cpu, @gpu, @ane)
//       rvm:<path.mlmodel> (optionally @all, @gpu, @ane, @cpu)
// Sequences are folders of f000.png... at the model input size.
// Masks are kept at 640x360, one byte per pixel, in masks_640x360.u8.
// live also writes src.txt: for each displayed frame, which frame its mask came from.

import Accelerate
import CoreML
import CoreVideo
import Foundation
import ImageIO
import UniformTypeIdentifiers
import Vision

let MW = 640, MH = 360

func now() -> Double { Double(DispatchTime.now().uptimeNanoseconds) / 1e9 }

func loadPNG(_ path: String) -> CVPixelBuffer {
    let src = CGImageSourceCreateWithURL(URL(fileURLWithPath: path) as CFURL, nil)!
    let img = CGImageSourceCreateImageAtIndex(src, 0, nil)!
    var pb: CVPixelBuffer?
    let attrs: [String: Any] = [kCVPixelBufferIOSurfacePropertiesKey as String: [:],
                                kCVPixelBufferMetalCompatibilityKey as String: true]
    CVPixelBufferCreate(nil, img.width, img.height, kCVPixelFormatType_32BGRA, attrs as CFDictionary, &pb)
    let p = pb!
    CVPixelBufferLockBaseAddress(p, [])
    let ctx = CGContext(data: CVPixelBufferGetBaseAddress(p), width: img.width, height: img.height,
                        bitsPerComponent: 8, bytesPerRow: CVPixelBufferGetBytesPerRow(p),
                        space: CGColorSpaceCreateDeviceRGB(),
                        bitmapInfo: CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)!
    ctx.draw(img, in: CGRect(x: 0, y: 0, width: img.width, height: img.height))
    CVPixelBufferUnlockBaseAddress(p, [])
    return p
}

// One-channel 8 bit buffer scaled into dst (w x h).
func scale8(_ pb: CVPixelBuffer, _ dst: UnsafeMutablePointer<UInt8>, _ w: Int, _ h: Int) {
    CVPixelBufferLockBaseAddress(pb, .readOnly)
    var s = vImage_Buffer(data: CVPixelBufferGetBaseAddress(pb), height: vImagePixelCount(CVPixelBufferGetHeight(pb)),
                          width: vImagePixelCount(CVPixelBufferGetWidth(pb)), rowBytes: CVPixelBufferGetBytesPerRow(pb))
    var d = vImage_Buffer(data: dst, height: vImagePixelCount(h), width: vImagePixelCount(w), rowBytes: w)
    vImageScale_Planar8(&s, &d, nil, vImage_Flags(kvImageHighQualityResampling))
    CVPixelBufferUnlockBaseAddress(pb, .readOnly)
}

func savePNG8(_ data: [UInt8], _ w: Int, _ h: Int, _ path: String) {
    let cs = CGColorSpaceCreateDeviceGray()
    let prov = CGDataProvider(data: Data(data) as CFData)!
    let img = CGImage(width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 8, bytesPerRow: w, space: cs,
                      bitmapInfo: CGBitmapInfo(rawValue: 0), provider: prov, decode: nil, shouldInterpolate: false,
                      intent: .defaultIntent)!
    let dst = CGImageDestinationCreateWithURL(URL(fileURLWithPath: path) as CFURL, UTType.png.identifier as CFString, 1, nil)!
    CGImageDestinationAddImage(dst, img, nil)
    CGImageDestinationFinalize(dst)
}

protocol Segmenter {
    // Runs on one frame, returns the matte as one-channel 8 bit.
    func run(_ frame: CVPixelBuffer) -> CVPixelBuffer
    var info: String { get }
}

final class VisionSeg: Segmenter {
    let req = VNGeneratePersonSegmentationRequest()
    let handler = VNSequenceRequestHandler()
    var info = ""
    init(_ level: String, _ dev: String?) {
        req.qualityLevel = level == "fast" ? .fast : level == "balanced" ? .balanced : .accurate
        req.outputPixelFormat = kCVPixelFormatType_OneComponent8
        if let dev = dev, let all = try? req.supportedComputeStageDevices {
            for (stage, devs) in all {
                for d in devs {
                    var hit = false
                    switch d {
                    case .cpu: hit = dev == "cpu"
                    case .gpu: hit = dev == "gpu"
                    case .neuralEngine: hit = dev == "ane"
                    @unknown default: break
                    }
                    if hit { req.setComputeDevice(d, for: stage) }
                }
            }
        }
        if let all = try? req.supportedComputeStageDevices {
            info = all.map { "\($0.key.rawValue): \($0.value.map { "\($0)".prefix(12) })" }.joined(separator: "; ")
        }
    }
    func run(_ frame: CVPixelBuffer) -> CVPixelBuffer {
        try! handler.perform([req], on: frame)
        return req.results!.first!.pixelBuffer
    }
}

final class RVMSeg: Segmenter {
    let model: MLModel
    var state: [String: MLFeatureValue] = [:]
    var info = ""
    init(_ path: String, _ units: String?) {
        let t0 = now()
        let url = path.hasSuffix(".mlmodelc") ? URL(fileURLWithPath: path) : try! MLModel.compileModel(at: URL(fileURLWithPath: path))
        let t1 = now()
        let cfg = MLModelConfiguration()
        switch units ?? "all" {
        case "gpu": cfg.computeUnits = .cpuAndGPU
        case "ane": cfg.computeUnits = .cpuAndNeuralEngine
        case "cpu": cfg.computeUnits = .cpuOnly
        default: cfg.computeUnits = .all
        }
        model = try! MLModel(contentsOf: url, configuration: cfg)
        info = String(format: "compile %.0f ms, load %.0f ms", (t1 - t0) * 1000, (now() - t1) * 1000)
        let c = model.modelDescription.inputDescriptionsByName["src"]!.imageConstraint!
        inW = c.pixelsWide; inH = c.pixelsHigh
        var pb: CVPixelBuffer?
        let attrs: [String: Any] = [kCVPixelBufferIOSurfacePropertiesKey as String: [:]]
        CVPixelBufferCreate(nil, inW, inH, kCVPixelFormatType_32BGRA, attrs as CFDictionary, &pb)
        small = pb!
        for i in 1...4 {
            let d = model.modelDescription.inputDescriptionsByName["r\(i)i"]!
            if !d.isOptional, let c = d.multiArrayConstraint {
                let a = try! MLMultiArray(shape: c.shape, dataType: c.dataType)
                memset(a.dataPointer, 0, a.count * (c.dataType == .float16 ? 2 : 4))
                state["r\(i)i"] = MLFeatureValue(multiArray: a)
            }
        }
    }
    var inW = 0, inH = 0
    var small: CVPixelBuffer
    // Model input size differs from the frame: scale on the CPU (the plugin would do this on the GPU).
    func fit(_ f: CVPixelBuffer) -> CVPixelBuffer {
        if CVPixelBufferGetWidth(f) == inW && CVPixelBufferGetHeight(f) == inH { return f }
        CVPixelBufferLockBaseAddress(f, .readOnly); CVPixelBufferLockBaseAddress(small, [])
        var s = vImage_Buffer(data: CVPixelBufferGetBaseAddress(f), height: vImagePixelCount(CVPixelBufferGetHeight(f)),
                              width: vImagePixelCount(CVPixelBufferGetWidth(f)), rowBytes: CVPixelBufferGetBytesPerRow(f))
        var d = vImage_Buffer(data: CVPixelBufferGetBaseAddress(small), height: vImagePixelCount(inH),
                              width: vImagePixelCount(inW), rowBytes: CVPixelBufferGetBytesPerRow(small))
        vImageScale_ARGB8888(&s, &d, nil, vImage_Flags(kvImageNoFlags))
        CVPixelBufferUnlockBaseAddress(small, []); CVPixelBufferUnlockBaseAddress(f, .readOnly)
        return small
    }
    func run(_ frame: CVPixelBuffer) -> CVPixelBuffer {
        var feats: [String: MLFeatureValue] = ["src": MLFeatureValue(pixelBuffer: fit(frame))]
        for (k, v) in state { feats[k] = v }
        let out = try! model.prediction(from: try! MLDictionaryFeatureProvider(dictionary: feats))
        for i in 1...4 { state["r\(i)i"] = out.featureValue(for: "r\(i)o") }
        return out.featureValue(for: "pha")!.imageBufferValue!
    }
}

func makeSeg(_ cand: String) -> (Segmenter, Double) {
    let parts = cand.split(separator: "@", maxSplits: 1).map(String.init)
    let dev = parts.count > 1 ? parts[1] : nil
    let t0 = now()
    let s: Segmenter
    if parts[0].hasPrefix("vision-") {
        s = VisionSeg(String(parts[0].dropFirst(7)), dev)
    } else {
        s = RVMSeg(String(parts[0].dropFirst(4)), dev)
    }
    return (s, now() - t0)
}

func seqFiles(_ dir: String) -> [String] {
    var i = 0
    var out: [String] = []
    while FileManager.default.fileExists(atPath: String(format: "%@/f%03d.png", dir, i)) {
        out.append(String(format: "%@/f%03d.png", dir, i)); i += 1
    }
    return out
}

func stats(_ v: [Double]) -> String {
    let s = v.sorted()
    let mean = v.reduce(0, +) / Double(v.count)
    return String(format: "mean %.2f median %.2f p90 %.2f max %.2f ms (n=%d)", mean * 1000, s[s.count / 2] * 1000,
                  s[Int(Double(s.count) * 0.9)] * 1000, s.last! * 1000, v.count)
}

let args = CommandLine.arguments
let cmd = args[1], cand = args[2]

switch cmd {
case "still":
    let frame = loadPNG(args[3])
    let (seg, _) = makeSeg(cand)
    var m: CVPixelBuffer = seg.run(frame)
    for _ in 0..<15 { m = seg.run(frame) } // lets RVM's recurrent state settle
    let w = CVPixelBufferGetWidth(frame), h = CVPixelBufferGetHeight(frame)
    var buf = [UInt8](repeating: 0, count: w * h)
    buf.withUnsafeMutableBufferPointer { scale8(m, $0.baseAddress!, w, h) }
    savePNG8(buf, w, h, args[4])
    print("\(cand): native matte \(CVPixelBufferGetWidth(m))x\(CVPixelBufferGetHeight(m))")

case "bench":
    let files = seqFiles(args[3]), out = args[4]
    let n = args.count > 5 ? Int(args[5])! : files.count
    try? FileManager.default.createDirectory(atPath: out, withIntermediateDirectories: true)
    let frames = files.prefix(n).map(loadPNG)
    let (seg, load) = makeSeg(cand)
    let t0 = now()
    let m0 = seg.run(frames[0])
    let first = now() - t0
    var kept = [UInt8](repeating: 0, count: n * MW * MH)
    var times: [Double] = []
    for i in 0..<n {
        let t = now()
        let m = seg.run(frames[i])
        times.append(now() - t)
        kept.withUnsafeMutableBufferPointer { scale8(m, $0.baseAddress! + i * MW * MH, MW, MH) }
    }
    FileManager.default.createFile(atPath: out + "/masks_640x360.u8", contents: Data(kept))
    print(String(format: "%@: load %.0f ms, first frame %.0f ms, native %dx%d, %@", cand, load * 1000, first * 1000,
                 CVPixelBufferGetWidth(m0), CVPixelBufferGetHeight(m0), seg.info))
    print("  latency " + stats(times))

case "live":
    let files = seqFiles(args[3]), out = args[4]
    let delay = Int(args[5])!
    try? FileManager.default.createDirectory(atPath: out, withIntermediateDirectories: true)
    let frames = files.map(loadPNG)
    let n = frames.count
    let (seg, _) = makeSeg(cand)
    for _ in 0..<10 { _ = seg.run(frames[0]) }
    // Shared between the display tick and the worker.
    let lock = NSLock()
    var available = -1          // newest frame the worker may read (after readback delay)
    var maskSrc = -1            // frame the newest mask came from
    var mask = [UInt8](repeating: 0, count: MW * MH)
    var done = false
    var work: [Double] = []
    let cond = NSCondition()
    let worker = Thread {
        var last = -1
        while true {
            cond.lock()
            while available == last && !done { cond.wait() }
            let j = available
            let stop = done
            cond.unlock()
            if stop { break }
            let t = now()
            let m = seg.run(frames[j])
            var tmp = [UInt8](repeating: 0, count: MW * MH)
            tmp.withUnsafeMutableBufferPointer { scale8(m, $0.baseAddress!, MW, MH) }
            work.append(now() - t)
            lock.lock(); mask = tmp; maskSrc = j; lock.unlock()
            last = j
        }
    }
    worker.start()
    var kept = [UInt8](repeating: 0, count: n * MW * MH)
    var src = [Int](repeating: -1, count: n)
    let period = 1.0 / 30.0
    var next = now()
    for i in 0..<n {
        // Frame i arrives; the worker sees it only after the readback delay.
        cond.lock(); available = max(0, i - delay); cond.signal(); cond.unlock()
        lock.lock()
        kept.withUnsafeMutableBufferPointer { _ = memcpy($0.baseAddress! + i * MW * MH, mask, MW * MH) }
        src[i] = maskSrc
        lock.unlock()
        next += period
        let wait = next - now()
        if wait > 0 { usleep(UInt32(wait * 1e6)) }
    }
    cond.lock(); done = true; cond.signal(); cond.unlock()
    usleep(300000)
    FileManager.default.createFile(atPath: out + "/masks_640x360.u8", contents: Data(kept))
    try! src.map(String.init).joined(separator: "\n").write(toFile: out + "/src.txt", atomically: true, encoding: .utf8)
    let ages = (0..<n).filter { src[$0] >= 0 }.map { Double($0 - src[$0]) }
    print(String(format: "%@ live delay %d: worker %@; mean mask age %.2f frames", cand, delay, stats(work),
                 ages.reduce(0, +) / Double(ages.count)))

default:
    print("unknown command")
}
