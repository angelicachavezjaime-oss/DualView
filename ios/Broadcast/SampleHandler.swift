import CoreAudio
import CoreMedia
import CoreVideo
import Foundation
import ImageIO
import ReplayKit
import os

/// Runs in the broadcast extension, separate from the app, with a ~50 MB limit.
/// Each screen image is copied into one reused buffer; nothing is queued.
final class SampleHandler: RPBroadcastSampleHandler {
    private var engine: Sender?
    private var flip = false
    private var microphone = false
    private var finished = false
    private var timer: DispatchSourceTimer?
    private let lock = NSLock()
    /// Callbacks arrive on several threads, so the reference itself is guarded.
    private var sender: Sender? {
        lock.lock()
        defer { lock.unlock() }
        return engine
    }
    private var status = SharingStatus()
    private var lastAcked: UInt32 = 0
    private var lastTick = Date()

    private var sawPicture = false

    override init() {
        super.init()
        Signal.launched.post()
    }

    override func broadcastStarted(withSetupInfo setupInfo: [String: NSObject]?) {
        Signal.started.post()
        guard let settings = Store.shared.settingsForBroadcast(), let viewer = settings.viewer else {
            return fail("Open DualView, pair with your 3DS, and keep DualView on screen until sharing starts.")
        }
        flip = settings.flipLandscape
        microphone = settings.sendMicrophone
        let handlers = Sender.Handlers(
            onEvent: { [weak self] event in self?.handle(event) },
            onPaired: { _, _ in })
        guard let started = Sender.stream(to: viewer, settings: settings, handlers: handlers) else {
            return fail("DualView could not start. Pair with your 3DS again.")
        }
        lock.lock()
        engine = started
        lock.unlock()
        let timer = DispatchSource.makeTimerSource(queue: .global(qos: .utility))
        timer.schedule(deadline: .now() + 1, repeating: 1)
        timer.setEventHandler { [weak self] in self?.tick() }
        timer.resume()
        self.timer = timer
    }

    override func broadcastPaused() { sender?.pause(true) }
    override func broadcastResumed() { sender?.pause(false) }
    override func broadcastFinished() { shutDown() }

    override func processSampleBuffer(_ sampleBuffer: CMSampleBuffer, with sampleBufferType: RPSampleBufferType) {
        if sampleBufferType == .audioMic, microphone { return sendSound(sampleBuffer) }
        guard sampleBufferType == .video, let sender, CMSampleBufferDataIsReady(sampleBuffer),
              let pixels = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }
        let format = CVPixelBufferGetPixelFormatType(pixels)
        let fullRange = format == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
        guard fullRange || format == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange else { return }
        if !sawPicture {
            sawPicture = true
            Signal.firstPicture.post()
        }
        CVPixelBufferLockBaseAddress(pixels, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(pixels, .readOnly) }
        guard let luma = CVPixelBufferGetBaseAddressOfPlane(pixels, 0),
              let chroma = CVPixelBufferGetBaseAddressOfPlane(pixels, 1) else { return }
        var image = dv_nv12()
        image.y = UnsafePointer(luma.assumingMemoryBound(to: UInt8.self))
        image.uv = UnsafePointer(chroma.assumingMemoryBound(to: UInt8.self))
        image.y_stride = Int32(CVPixelBufferGetBytesPerRowOfPlane(pixels, 0))
        image.uv_stride = Int32(CVPixelBufferGetBytesPerRowOfPlane(pixels, 1))
        image.w = Int32(CVPixelBufferGetWidth(pixels))
        image.h = Int32(CVPixelBufferGetHeight(pixels))
        image.orientation = orientation(of: sampleBuffer)
        image.full_range = fullRange
        image.bt709 = usesBT709(pixels)
        sender.submit(image)
    }

    private func sendSound(_ sample: CMSampleBuffer) {
        guard let sender, CMSampleBufferDataIsReady(sample), let block = CMSampleBufferGetDataBuffer(sample),
              let description = CMSampleBufferGetFormatDescription(sample),
              let format = CMAudioFormatDescriptionGetStreamBasicDescription(description)?.pointee,
              format.mFormatID == kAudioFormatLinearPCM else { return }
        var length = CMBlockBufferGetDataLength(block)
        guard length > 0, length <= 1 << 20 else { return }
        var bytes = [UInt8](repeating: 0, count: length)
        guard CMBlockBufferCopyDataBytes(block, atOffset: 0, dataLength: length, destination: &bytes) == noErr else { return }
        var channels = Int(format.mChannelsPerFrame)
        if format.mFormatFlags & kAudioFormatFlagIsNonInterleaved != 0, channels > 1 { // first channel only
            length /= channels
            channels = 1
        }
        bytes.withUnsafeBufferPointer { buffer in
            var sound = dv_pcm()
            sound.data = buffer.baseAddress
            sound.bytes = length
            sound.rate = Int32(format.mSampleRate)
            sound.channels = Int32(channels)
            sound.bits = Int32(format.mBitsPerChannel)
            sound.is_float = format.mFormatFlags & kAudioFormatFlagIsFloat != 0
            sound.big_endian = format.mFormatFlags & kAudioFormatFlagIsBigEndian != 0
            sender.submit(sound)
        }
    }

    private func orientation(of sample: CMSampleBuffer) -> Int32 {
        let key = RPVideoSampleOrientationKey as CFString
        let raw = CMGetAttachment(sample, key: key, attachmentModeOut: nil) as? NSNumber
        switch raw.flatMap({ CGImagePropertyOrientation(rawValue: $0.uint32Value) }) ?? .up {
        case .down, .downMirrored: return 3
        case .right, .rightMirrored: return flip ? 8 : 6
        case .left, .leftMirrored: return flip ? 6 : 8
        default: return 1
        }
    }

    private func usesBT709(_ pixels: CVPixelBuffer) -> Bool {
        guard let matrix = CVBufferCopyAttachment(pixels, kCVImageBufferYCbCrMatrixKey, nil) as? String else { return true }
        return matrix != (kCVImageBufferYCbCrMatrix_ITU_R_601_4 as String)
    }

    private func handle(_ event: Sender.Event) {
        signal(for: event.state).post()
        if event.ended { problem(for: event.status)?.post() }
        update { $0.state = Int(event.state.rawValue); $0.problem = Int(event.status.rawValue) }
        guard event.ended, event.status != DV_E_USER_STOPPED else { return }
        // Off the engine's thread: finishing leads to shutDown, which waits for that thread.
        DispatchQueue.main.async { [weak self] in self?.fail(Sender.describe(event.status)) }
    }

    private func signal(for state: dv_sender_state) -> Signal {
        switch state {
        case DV_S_CONNECTING: return .connecting
        case DV_S_APPROVAL: return .approval
        case DV_S_STREAMING: return .streaming
        case DV_S_PAUSED: return .paused
        case DV_S_RECONNECTING: return .reconnecting
        default: return .ended
        }
    }

    private func problem(for status: dv_status) -> Signal? {
        switch status {
        case DV_E_USER_STOPPED, DV_E_VIEWER_STOPPED: return nil
        case DV_E_UNREACHABLE: return .unreachable
        case DV_E_LOST: return .lost
        case DV_E_NOT_PAIRED: return .notPaired
        case DV_E_BUSY: return .busy
        case DV_E_DENIED: return .denied
        case DV_E_APPROVAL_TIMEOUT: return .timedOut
        default: return .otherProblem
        }
    }

    private func tick() {
        guard let sender else { return }
        // repeated every second so the app catches up after being in the background
        lock.lock()
        let state = dv_sender_state(rawValue: UInt32(status.state))
        lock.unlock()
        signal(for: state).post()
        let stats = sender.stats, now = Date()
        let rate = Double(stats.acked &- lastAcked) / max(0.1, now.timeIntervalSince(lastTick))
        lastAcked = stats.acked
        lastTick = now
        update {
            $0.framesPerSecond = rate
            $0.latency = Int(stats.latency_ms)
            $0.quality = Int(stats.quality)
            $0.freeMemoryMB = Int(os_proc_available_memory() / 1_048_576)
        }
    }

    private func update(_ change: (inout SharingStatus) -> Void) {
        lock.lock()
        change(&status)
        status.updated = Date()
        let copy = status
        lock.unlock()
        Store.shared.save(copy)
    }

    private func fail(_ message: String) {
        guard !finished else { return }
        finished = true
        finishBroadcastWithError(NSError(domain: "DualView", code: 1, userInfo: [NSLocalizedDescriptionKey: message]))
    }

    private func shutDown() {
        Signal.stopped.post()
        finished = true
        timer?.cancel()
        timer = nil
        lock.lock()
        let last = engine
        engine = nil
        lock.unlock()
        withExtendedLifetime(last) {} // released here, outside the lock: says goodbye to the 3DS
    }
}
