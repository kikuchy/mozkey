import AVFoundation
import CoreMedia
import Foundation
import ScreenCaptureKit
import Speech

enum AudioSource: String, CaseIterable, Identifiable {
    case microphone = "マイク"
    case system = "システム音声"
    case application = "アプリの音声"

    var id: Self { self }
}

enum AudioContextError: LocalizedError {
    case microphoneDenied, noInput, unsupportedLanguage, noApplication

    var errorDescription: String? {
        switch self {
        case .microphoneDenied: "システム設定でマイクのアクセスを許可してください。"
        case .noInput: "この音声ソースを開始できませんでした。"
        case .unsupportedLanguage: "このMacでは日本語のオンデバイス音声認識を利用できません。"
        case .noApplication: "対象のアプリの音声を取得できません。アプリを開いて選び直してください。"
        }
    }
}

// Each capture source delivers its buffers on one serial callback queue.
final class AudioPipe: NSObject, SCStreamOutput, @unchecked Sendable {
    private let target: AVAudioFormat
    private let output: AsyncStream<AnalyzerInput>.Continuation
    private var converter: AVAudioConverter?

    init(target: AVAudioFormat, output: AsyncStream<AnalyzerInput>.Continuation) {
        self.target = target
        self.output = output
    }

    func submit(_ buffer: AVAudioPCMBuffer) {
        guard buffer.frameLength > 0 else { return }
        if converter?.inputFormat != buffer.format || converter?.outputFormat != target {
            converter = AVAudioConverter(from: buffer.format, to: target)
            converter?.primeMethod = .none
        }
        let frames = ceil(Double(buffer.frameLength) * target.sampleRate / buffer.format.sampleRate)
        guard let converter, frames.isFinite, frames > 0, frames < Double(UInt32.max),
              let converted = AVAudioPCMBuffer(pcmFormat: target, frameCapacity: UInt32(frames)) else { return }
        var sent = false
        var error: NSError?
        let result = converter.convert(to: converted, error: &error) { _, status in
            if sent {
                status.pointee = .noDataNow
                return nil
            }
            sent = true
            status.pointee = .haveData
            return buffer
        }
        if result != .error && converted.frameLength > 0 {
            output.yield(AnalyzerInput(buffer: converted))
        }
    }

    func stream(_ stream: SCStream, didOutputSampleBuffer sample: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .audio, sample.isValid,
              let description = sample.formatDescription,
              let basic = CMAudioFormatDescriptionGetStreamBasicDescription(description),
              let format = AVAudioFormat(streamDescription: basic),
              sample.numSamples > 0, sample.numSamples <= Int(Int32.max),
              let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: UInt32(sample.numSamples)) else { return }
        buffer.frameLength = UInt32(sample.numSamples)
        if CMSampleBufferCopyPCMDataIntoAudioBufferList(
            sample, at: 0, frameCount: Int32(sample.numSamples), into: buffer.mutableAudioBufferList
        ) == noErr {
            submit(buffer)
        }
    }
}

@MainActor
final class AudioCapture {
    private var engine: AVAudioEngine?
    private var stream: SCStream?
    private let queue = DispatchQueue(label: "jp.mozkey.audiocontext.capture")

    func start(source: AudioSource, bundleID: String, pipe: AudioPipe) async throws {
        if source == .microphone {
            guard await AVCaptureDevice.requestAccess(for: .audio) else { throw AudioContextError.microphoneDenied }
            try Task.checkCancellation()
            let inputEngine = AVAudioEngine()
            let node = inputEngine.inputNode
            let format = node.outputFormat(forBus: 0)
            guard format.sampleRate > 0, format.channelCount > 0 else { throw AudioContextError.noInput }
            node.installTap(onBus: 0, bufferSize: 1024, format: format) { buffer, _ in
                pipe.submit(buffer)
            }
            engine = inputEngine
            inputEngine.prepare()
            try inputEngine.start()
            return
        }

        let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
        try Task.checkCancellation()
        guard let display = content.displays.first else { throw AudioContextError.noInput }
        let filter: SCContentFilter
        if source == .application {
            let matching = content.applications.filter { $0.bundleIdentifier == bundleID }
            guard !matching.isEmpty else { throw AudioContextError.noApplication }
            filter = SCContentFilter(display: display, including: matching, exceptingWindows: [])
        } else {
            filter = SCContentFilter(display: display, excludingApplications: [], exceptingWindows: [])
        }
        let configuration = SCStreamConfiguration()
        configuration.capturesAudio = true
        configuration.excludesCurrentProcessAudio = true
        configuration.width = 2
        configuration.height = 2
        let audioStream = SCStream(filter: filter, configuration: configuration, delegate: nil)
        try audioStream.addStreamOutput(pipe, type: .audio, sampleHandlerQueue: queue)
        stream = audioStream
        try await audioStream.startCapture()
    }

    func stop() async {
        if let engine {
            engine.inputNode.removeTap(onBus: 0)
            engine.stop()
            self.engine = nil
        }
        if let stream {
            try? await stream.stopCapture()
            self.stream = nil
        }
    }
}
